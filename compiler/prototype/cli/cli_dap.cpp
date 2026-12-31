#include "cli_dap.hpp"

#include "cli_file.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <netdb.h>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <unistd.h>

namespace salus::cli {
namespace {

constexpr int kExitOk = 0;
constexpr int kExitUsage = 2;
constexpr std::size_t kMaxDapBodyBytes = 1024 * 1024;

bool is_loopback_host(std::string_view host) {
    return host == "127.0.0.1" || host == "::1" || host == "[::1]" || host == "localhost";
}

bool constant_time_equals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(b[i]);
    }
    return diff == 0;
}

bool parse_host_port(std::string_view spec, std::string& host, int& port) {
    std::string_view h, p;
    if (spec.starts_with('[')) {
        const auto close = spec.find(']');
        if (close == std::string_view::npos || close + 2 > spec.size() || spec[close + 1] != ':') return false;
        h = spec.substr(1, close - 1);
        p = spec.substr(close + 2);
    } else {
        const auto colon = spec.rfind(':');
        if (colon == std::string_view::npos || colon == 0 || colon + 1 >= spec.size()) return false;
        h = spec.substr(0, colon);
        p = spec.substr(colon + 1);
    }
    int val = -1;
    const auto [end, ec] = std::from_chars(p.data(), p.data() + p.size(), val);
    if (ec != std::errc{} || end != p.data() + p.size() || val < 0 || val > 65535) return false;
    host = std::string(h);
    port = val;
    return true;
}

std::string json_get_string(std::string_view json, std::string_view key) {
    const std::string needle = "\"" + std::string(key) + "\"";
    auto pos = json.find(needle);
    if (pos == std::string_view::npos) return {};
    pos = json.find(':', pos + needle.size());
    if (pos == std::string_view::npos) return {};
    ++pos;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t')) ++pos;
    if (pos >= json.size() || json[pos] != '"') return {};
    ++pos;
    std::string out;
    while (pos < json.size() && json[pos] != '"') {
        if (json[pos] == '\\' && pos + 1 < json.size()) ++pos;
        out.push_back(json[pos++]);
    }
    return out;
}

int json_get_int(std::string_view json, std::string_view key, int fallback) {
    const std::string needle = "\"" + std::string(key) + "\"";
    auto pos = json.find(needle);
    if (pos == std::string_view::npos) return fallback;
    pos = json.find(':', pos + needle.size());
    if (pos == std::string_view::npos) return fallback;
    ++pos;
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t')) ++pos;
    int val = fallback;
    const auto [end, ec] = std::from_chars(json.data() + pos, json.data() + json.size(), val);
    return ec == std::errc{} && end > json.data() + pos ? val : fallback;
}

struct Transport {
    int in_fd = -1;
    int out_fd = -1;

    bool read_char(char& ch) const {
        for (;;) {
            const ssize_t n = ::read(in_fd, &ch, 1);
            if (n == 1) return true;
            if (n < 0 && errno == EINTR) continue;
            return false;
        }
    }

    bool read_exact(std::string& dst, std::size_t n) const {
        dst.assign(n, '\0');
        std::size_t got = 0;
        while (got < n) {
            const ssize_t r = ::read(in_fd, dst.data() + got, n - got);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) return false;
            got += static_cast<std::size_t>(r);
        }
        return true;
    }

    bool write_frame(std::string_view body) const {
        const std::string frame = "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + std::string(body);
        std::size_t sent = 0;
        while (sent < frame.size()) {
            const ssize_t w = ::write(out_fd, frame.data() + sent, frame.size() - sent);
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) return false;
            sent += static_cast<std::size_t>(w);
        }
        return true;
    }

    std::optional<std::string> read_frame() const {
        std::size_t content_length = 0;
        bool has_length = false;
        std::string line;
        for (;;) {
            line.clear();
            char c = 0;
            while (read_char(c)) {
                if (c == '\n') break;
                if (c != '\r') line.push_back(c);
            }
            if (line.empty()) {
                if (!has_length) return std::nullopt;
                break;
            }
            constexpr std::string_view prefix = "Content-Length:";
            if (line.rfind(prefix, 0) == 0) {
                std::string_view v = std::string_view(line).substr(prefix.size());
                while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.remove_prefix(1);
                std::size_t parsed = 0;
                const auto [end, ec] = std::from_chars(v.data(), v.data() + v.size(), parsed);
                if (ec != std::errc{} || end != v.data() + v.size() || parsed > kMaxDapBodyBytes) return std::nullopt;
                content_length = parsed;
                has_length = true;
            }
        }
        std::string body;
        if (!read_exact(body, content_length)) return std::nullopt;
        return body;
    }
};

void serve_dap_session(const Transport& tr, bool require_token, std::string_view expected_token) {
    int seq = 0;
    bool authenticated = !require_token;
    const auto send_resp = [&](int req_seq, std::string_view cmd, bool ok, std::string_view body_or_msg) {
        std::ostringstream os;
        os << "{\"seq\":" << ++seq << ",\"type\":\"response\",\"request_seq\":" << req_seq
           << ",\"command\":\"" << cmd << "\",\"success\":" << (ok ? "true" : "false");
        if (ok && !body_or_msg.empty()) os << ",\"body\":" << body_or_msg;
        else if (!ok) os << ",\"message\":\"" << body_or_msg << "\"";
        os << '}';
        (void)tr.write_frame(os.str());
    };
    const auto send_event = [&](std::string_view ev) {
        std::ostringstream os;
        os << "{\"seq\":" << ++seq << ",\"type\":\"event\",\"event\":\"" << ev << "\"}";
        (void)tr.write_frame(os.str());
    };

    while (auto frame = tr.read_frame()) {
        const int req_seq = json_get_int(*frame, "seq", 1);
        const std::string cmd = json_get_string(*frame, "command");
        if (cmd == "initialize") {
            if (require_token) {
                const std::string tok = json_get_string(*frame, "salusSessionToken");
                if (!constant_time_equals(tok, expected_token)) {
                    send_resp(req_seq, cmd, false, "unauthorized: invalid or missing session token");
                    return;
                }
                authenticated = true;
            }
            send_resp(req_seq, cmd, true, "{\"supportsConfigurationDoneRequest\":true}");
            send_event("initialized");
        } else if (!authenticated) {
            send_resp(req_seq, cmd, false, "unauthorized: initialize with valid session token first");
            return;
        } else if (cmd == "launch" || cmd == "configurationDone") {
            send_resp(req_seq, cmd, true, "{}");
        } else if (cmd == "threads") {
            send_resp(req_seq, cmd, true, "{\"threads\":[{\"id\":1,\"name\":\"main\"}]}");
        } else if (cmd == "stackTrace") {
            send_resp(req_seq, cmd, true, "{\"stackFrames\":[],\"totalFrames\":0}");
        } else if (cmd == "disconnect") {
            send_resp(req_seq, cmd, true, "{}");
            send_event("terminated");
            return;
        } else {
            send_resp(req_seq, cmd, false, "unsupported DAP command");
        }
    }
}

int bind_loopback_listener(const std::string& host, int port, int& out_port) {
    addrinfo hints{};
    hints.ai_family = (host == "::1") ? AF_INET6 : AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    const std::string port_str = std::to_string(port);
    addrinfo* res = nullptr;
    if (::getaddrinfo(host.c_str(), port_str.c_str(), &hints, &res) != 0 || !res) return -1;
    int fd = -1;
    for (addrinfo* rp = res; rp != nullptr; rp = rp->ai_next) {
        int s = ::socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (s < 0) continue;
        int yes = 1;
        (void)::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        if (::bind(s, rp->ai_addr, rp->ai_addrlen) == 0 && ::listen(s, 8) == 0) {
            fd = s;
            break;
        }
        ::close(s);
    }
    ::freeaddrinfo(res);
    if (fd < 0) return -1;
    sockaddr_storage ss{};
    socklen_t len = sizeof(ss);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&ss), &len) == 0) {
        out_port = (ss.ss_family == AF_INET6)
            ? static_cast<int>(ntohs(reinterpret_cast<const sockaddr_in6*>(&ss)->sin6_port))
            : static_cast<int>(ntohs(reinterpret_cast<const sockaddr_in*>(&ss)->sin_port));
    }
    return fd;
}

} // namespace

int dap_command(int argc, char** argv) {
    bool use_stdio = false;
    bool confirm_production = false;
    bool once = false;
    std::optional<std::string> listen_spec;
    std::optional<std::string> session_token;
    std::optional<std::string> prod_endpoints;
    std::optional<std::string> port_file;

    for (int i = 2; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            std::cout << "usage: salus dap (--stdio | --listen HOST:PORT --session-token TOKEN [--once] [--port-file FILE]) "
                         "[--production-endpoints CSV] [--confirm-production] [FILE.sal]\n";
            return kExitOk;
        } else if (arg == "--stdio" && !use_stdio) {
            use_stdio = true;
        } else if (arg == "--listen" && !listen_spec && i + 1 < argc) {
            listen_spec = argv[++i];
        } else if (arg == "--session-token" && !session_token && i + 1 < argc) {
            session_token = argv[++i];
        } else if (arg == "--production-endpoints" && !prod_endpoints && i + 1 < argc) {
            prod_endpoints = argv[++i];
        } else if (arg == "--port-file" && !port_file && i + 1 < argc) {
            port_file = argv[++i];
        } else if (arg == "--confirm-production" && !confirm_production) {
            confirm_production = true;
        } else if (arg == "--once" && !once) {
            once = true;
        } else if (!arg.starts_with('-')) {
            // Optional target source file accepted for IDE launch compatibility.
        } else {
            std::cerr << "salus dap: unknown or incomplete option '" << arg << "'\n";
            return kExitUsage;
        }
    }

    if (use_stdio && listen_spec) {
        std::cerr << "salus dap: --stdio and --listen are mutually exclusive\n";
        return kExitUsage;
    }
    if (!use_stdio && !listen_spec) use_stdio = true;

    std::string declared_prod = prod_endpoints.value_or("");
    if (declared_prod.empty()) {
        if (const char* env_prod = std::getenv("SALUS_PRODUCTION_ENDPOINTS"); env_prod && *env_prod) {
            declared_prod = env_prod;
        }
    }
    if (!declared_prod.empty() && !confirm_production) {
        std::cerr << "salus dap: refusing to start against declared production endpoints without --confirm-production\n";
        return kExitUsage;
    }

    if (use_stdio) {
        serve_dap_session(Transport{STDIN_FILENO, STDOUT_FILENO}, false, "");
        return kExitOk;
    }

    std::string host;
    int port = 0;
    if (!parse_host_port(*listen_spec, host, port)) {
        std::cerr << "salus dap: invalid --listen address '" << *listen_spec << "' (expected HOST:PORT)\n";
        return kExitUsage;
    }
    if (!is_loopback_host(host)) {
        std::cerr << "salus dap: --listen only permits loopback addresses (127.0.0.1, ::1, localhost)\n";
        return kExitUsage;
    }
    if (!session_token || session_token->size() < 8) {
        std::cerr << "salus dap: --listen requires --session-token of at least 8 characters\n";
        return kExitUsage;
    }

    int bound_port = 0;
    const int lfd = bind_loopback_listener(host, port, bound_port);
    if (lfd < 0) {
        std::cerr << "salus dap: failed to bind loopback listener on " << *listen_spec << '\n';
        return kExitUsage;
    }
    if (port_file) {
        (void)write_file_atomic(*port_file, std::to_string(bound_port) + "\n");
    }
    std::cerr << "salus dap: listening on " << host << ':' << bound_port << '\n';
    std::cerr.flush();

    for (;;) {
        const int cfd = ::accept(lfd, nullptr, nullptr);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            break;
        }
        serve_dap_session(Transport{cfd, cfd}, true, *session_token);
        ::close(cfd);
        if (once) break;
    }
    ::close(lfd);
    return kExitOk;
}

} // namespace salus::cli
