#ifndef SALUS_KCENON_BOUNDED_HTTP_HPP
#define SALUS_KCENON_BOUNDED_HTTP_HPP

#include "../abi/salus_rt_net.h"

#include <openssl/crypto.h>
#include <openssl/ssl.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace salus::kcenon_net_http {

inline void cleanse_string(std::string& s) noexcept {
    if (!s.empty()) {
        OPENSSL_cleanse(s.data(), s.size());
    }
    std::string{}.swap(s);
}

inline void cleanse_bytes(std::vector<uint8_t>& v) noexcept {
    if (!v.empty()) {
        OPENSSL_cleanse(v.data(), v.size());
    }
    std::vector<uint8_t>{}.swap(v);
}

inline void cleanse_chars(std::vector<char>& v) noexcept {
    if (!v.empty()) {
        OPENSSL_cleanse(v.data(), v.size());
    }
    std::vector<char>{}.swap(v);
}

struct ScopedCleanseCharBuf {
    std::vector<char> buf;
    explicit ScopedCleanseCharBuf(std::size_t size) : buf(size, '\0') {}
    ~ScopedCleanseCharBuf() { cleanse_chars(buf); }
};

inline void cleanse_headers(std::vector<std::pair<std::string, std::string>>& hdrs) noexcept {
    for (auto& kv : hdrs) {
        cleanse_string(kv.first);
        cleanse_string(kv.second);
    }
    hdrs.clear();
}

inline bool is_tchar(unsigned char c) noexcept {
    if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) return true;
    switch (c) {
        case '!': case '#': case '$': case '%': case '&': case '\'': case '*':
        case '+': case '-': case '.': case '^': case '_': case '`': case '|': case '~':
            return true;
        default:
            return false;
    }
}

inline bool iequals_ascii(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        unsigned char ca = static_cast<unsigned char>(a[i]);
        unsigned char cb = static_cast<unsigned char>(b[i]);
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<unsigned char>(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<unsigned char>(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return true;
}

inline bool is_method_head(const char* method) noexcept {
    return method != nullptr && iequals_ascii(method, "HEAD");
}

inline bool parse_http_status_line(std::string_view line, int32_t& out_status) noexcept {
    if (line.size() < 12u) return false;
    if (line.substr(0, 7) != "HTTP/1.") return false;
    if (line[7] != '0' && line[7] != '1') return false;
    if (line[8] != ' ') return false;
    if (line[9] < '1' || line[9] > '5' ||
        line[10] < '0' || line[10] > '9' ||
        line[11] < '0' || line[11] > '9') {
        return false;
    }
    if (line.size() > 12u && line[12] != ' ') return false;
    for (unsigned char c : line) {
        if (c < 0x20u || c == 0x7Fu) return false;
    }
    out_status = (line[9] - '0') * 100 + (line[10] - '0') * 10 + (line[11] - '0');
    return true;
}

inline bool validate_and_parse_response_headers_bounded(
    std::string_view headers,
    std::size_t max_body_bytes,
    bool& out_body_too_large,
    bool& has_cl,
    std::size_t& out_cl,
    bool& is_chunked,
    std::vector<std::pair<std::string, std::string>>& out_hdrs) {
    out_body_too_large = false;
    has_cl = false;
    out_cl = 0u;
    is_chunked = false;
    out_hdrs.clear();
    if (headers.find('\0') != std::string_view::npos) return false;

    bool seen_te = false;
    std::size_t pos = 0u;
    int line_idx = 0;
    while (pos <= headers.size()) {
        std::size_t crlf = std::string_view::npos;
        for (std::size_t q = pos; q < headers.size(); ++q) {
            if (headers[q] == '\r') {
                if (q + 1u < headers.size() && headers[q + 1u] == '\n') {
                    crlf = q;
                    break;
                }
                cleanse_headers(out_hdrs);
                return false;
            }
            if (headers[q] == '\n') {
                cleanse_headers(out_hdrs);
                return false;
            }
        }
        const std::size_t line_end = (crlf != std::string_view::npos) ? crlf : headers.size();
        const std::string_view line = headers.substr(pos, line_end - pos);
        if (line_idx > 0 && !line.empty()) {
            if (line.front() == ' ' || line.front() == '\t') {
                cleanse_headers(out_hdrs);
                return false;
            }
            const std::size_t colon = line.find(':');
            if (colon == std::string_view::npos || colon == 0u) {
                cleanse_headers(out_hdrs);
                return false;
            }
            const std::string_view name = line.substr(0, colon);
            for (unsigned char c : name) {
                if (!is_tchar(c)) {
                    cleanse_headers(out_hdrs);
                    return false;
                }
            }
            std::string_view val = line.substr(colon + 1u);
            for (unsigned char c : val) {
                if (c != '\t' && (c < 0x20u || c == 0x7Fu)) {
                    cleanse_headers(out_hdrs);
                    return false;
                }
            }
            while (!val.empty() && (val.front() == ' ' || val.front() == '\t')) val.remove_prefix(1);
            while (!val.empty() && (val.back() == ' ' || val.back() == '\t')) val.remove_suffix(1);

            if (iequals_ascii(name, "content-length")) {
                if (val.empty()) {
                    cleanse_headers(out_hdrs);
                    return false;
                }
                std::size_t parsed_cl = 0u;
                for (char ch : val) {
                    if (ch < '0' || ch > '9') {
                        cleanse_headers(out_hdrs);
                        return false;
                    }
                    const std::size_t digit = static_cast<std::size_t>(ch - '0');
                    if (parsed_cl > (std::numeric_limits<std::size_t>::max() - digit) / 10u ||
                        parsed_cl * 10u + digit > max_body_bytes) {
                        out_body_too_large = true;
                        cleanse_headers(out_hdrs);
                        return false;
                    }
                    parsed_cl = parsed_cl * 10u + digit;
                }
                if (has_cl && out_cl != parsed_cl) {
                    cleanse_headers(out_hdrs);
                    return false;
                }
                has_cl = true;
                out_cl = parsed_cl;
            } else if (iequals_ascii(name, "transfer-encoding")) {
                if (!iequals_ascii(val, "chunked") || seen_te) {
                    cleanse_headers(out_hdrs);
                    return false;
                }
                seen_te = true;
                is_chunked = true;
            }
            out_hdrs.emplace_back(std::string(name), std::string(val));
        }
        ++line_idx;
        if (crlf == std::string_view::npos) break;
        pos = crlf + 2u;
    }
    if (has_cl && is_chunked) {
        cleanse_headers(out_hdrs);
        return false;
    }
    return true;
}

inline int32_t reserve_body_bounded(
    std::vector<uint8_t>& body,
    std::size_t need,
    std::size_t max_body) {
    if (need > max_body) return SALUS_NET_ERR_BODY_TOO_LARGE;
    if (need <= body.capacity()) return SALUS_NET_OK;
    std::size_t ncap = body.capacity() == 0u ? std::min<std::size_t>(max_body, 16384u) : body.capacity();
    if (ncap == 0u) ncap = need;
    while (ncap < need) {
        if (ncap > max_body / 2u) {
            ncap = max_body;
            break;
        }
        ncap *= 2u;
    }
    if (ncap > max_body) ncap = max_body;
    body.reserve(ncap);
    return SALUS_NET_OK;
}

enum class ChunkState {
    SizeLine = 0,
    Data = 1,
    DataCrlf = 2,
    TrailerLine = 3,
    Done = 4,
};

struct BoundedChunkCtx {
    ChunkState state = ChunkState::SizeLine;
    std::size_t chunk_rem = 0u;
    int crlf_step = 0;
    bool saw_cr = false;
    std::string line;
    std::size_t trailer_bytes = 0u;

    ~BoundedChunkCtx() {
        cleanse_string(line);
    }
};

inline int32_t validate_chunk_trailer_line(std::string_view line) noexcept {
    const std::size_t colon = line.find(':');
    if (colon == std::string_view::npos || colon == 0u) return SALUS_NET_ERR_HTTP_PARSE;
    const std::string_view name = line.substr(0, colon);
    for (unsigned char c : name) {
        if (!is_tchar(c)) return SALUS_NET_ERR_HTTP_PARSE;
    }
    for (unsigned char c : line.substr(colon + 1u)) {
        if (c != '\t' && (c < 0x20u || c == 0x7Fu)) return SALUS_NET_ERR_HTTP_PARSE;
    }
    if (iequals_ascii(name, "content-length") || iequals_ascii(name, "transfer-encoding")) {
        return SALUS_NET_ERR_HTTP_PARSE;
    }
    return SALUS_NET_OK;
}

inline int32_t feed_bounded_chunk_bytes(
    BoundedChunkCtx& ctx,
    const char* src,
    std::size_t len,
    std::vector<uint8_t>& body,
    std::size_t max_header_bytes,
    std::size_t max_body_bytes) {
    std::size_t pos = 0u;
    while (pos < len) {
        if (ctx.state == ChunkState::Done) return SALUS_NET_ERR_HTTP_PARSE;
        if (ctx.state == ChunkState::Data) {
            const std::size_t avail = len - pos;
            const std::size_t take = std::min(avail, ctx.chunk_rem);
            const int32_t rrc = reserve_body_bounded(body, body.size() + take, max_body_bytes);
            if (rrc != SALUS_NET_OK) return rrc;
            if (take > 0u) {
                const auto* bytes = reinterpret_cast<const uint8_t*>(src + pos);
                body.insert(body.end(), bytes, bytes + take);
            }
            pos += take;
            ctx.chunk_rem -= take;
            if (ctx.chunk_rem == 0u) {
                ctx.state = ChunkState::DataCrlf;
                ctx.crlf_step = 0;
            }
            continue;
        }

        const unsigned char ch = static_cast<unsigned char>(src[pos++]);
        if (ctx.state == ChunkState::DataCrlf) {
            if (ctx.crlf_step == 0) {
                if (ch != '\r') return SALUS_NET_ERR_HTTP_PARSE;
                ctx.crlf_step = 1;
            } else {
                if (ch != '\n') return SALUS_NET_ERR_HTTP_PARSE;
                ctx.state = ChunkState::SizeLine;
                ctx.line.clear();
                ctx.saw_cr = false;
            }
            continue;
        }
        if (ctx.saw_cr) {
            if (ch != '\n') return SALUS_NET_ERR_HTTP_PARSE;
            ctx.saw_cr = false;
            if (ctx.state == ChunkState::SizeLine) {
                std::size_t lpos = 0u;
                std::size_t chunk_size = 0u;
                const std::size_t budget = max_body_bytes - body.size();
                bool digits = false;
                bool over_limit = false;
                while (lpos < ctx.line.size()) {
                    const unsigned char hc = static_cast<unsigned char>(ctx.line[lpos]);
                    std::size_t d = 0u;
                    if (hc >= '0' && hc <= '9') d = static_cast<std::size_t>(hc - '0');
                    else if (hc >= 'a' && hc <= 'f') d = static_cast<std::size_t>(hc - 'a' + 10);
                    else if (hc >= 'A' && hc <= 'F') d = static_cast<std::size_t>(hc - 'A' + 10);
                    else break;
                    digits = true;
                    if (d > budget || chunk_size > (budget - d) / 16u) {
                        over_limit = true;
                    } else {
                        chunk_size = chunk_size * 16u + d;
                    }
                    ++lpos;
                }
                if (!digits) return SALUS_NET_ERR_HTTP_PARSE;
                if (lpos < ctx.line.size()) {
                    if (ctx.line[lpos] != ';') return SALUS_NET_ERR_HTTP_PARSE;
                    for (std::size_t k = lpos; k < ctx.line.size(); ++k) {
                        const unsigned char ec = static_cast<unsigned char>(ctx.line[k]);
                        if (ec != '\t' && (ec < 0x20u || ec == 0x7Fu)) return SALUS_NET_ERR_HTTP_PARSE;
                    }
                }
                ctx.line.clear();
                if (over_limit || chunk_size > budget) return SALUS_NET_ERR_BODY_TOO_LARGE;
                if (chunk_size == 0u) {
                    ctx.state = ChunkState::TrailerLine;
                } else {
                    ctx.chunk_rem = chunk_size;
                    const int32_t rrc = reserve_body_bounded(body, body.size() + chunk_size, max_body_bytes);
                    if (rrc != SALUS_NET_OK) return rrc;
                    ctx.state = ChunkState::Data;
                }
            } else {
                if (ctx.line.empty()) {
                    ctx.state = ChunkState::Done;
                } else {
                    const int32_t trc = validate_chunk_trailer_line(ctx.line);
                    ctx.line.clear();
                    if (trc != SALUS_NET_OK) return trc;
                }
            }
            continue;
        }
        if (ch == '\r') {
            ctx.saw_cr = true;
            continue;
        }
        if (ch == '\n') return SALUS_NET_ERR_HTTP_PARSE;
        if (ctx.line.size() >= max_header_bytes) return SALUS_NET_ERR_HEADER_TOO_LARGE;
        if (ctx.state == ChunkState::TrailerLine) {
            if (ctx.trailer_bytes >= max_header_bytes) return SALUS_NET_ERR_HEADER_TOO_LARGE;
            ctx.trailer_bytes++;
        }
        ctx.line.push_back(static_cast<char>(ch));
    }
    return SALUS_NET_OK;
}

template <typename ReadOnceFn, typename Utf8CheckFn, typename AllocRespFn>
int32_t read_bounded_https_response(
    SSL* ssl,
    int sfd,
    bool is_head_req,
    bool allow_binary,
    std::size_t max_header_bytes,
    std::size_t max_body_bytes,
    std::chrono::steady_clock::time_point deadline,
    ReadOnceFn&& read_once,
    Utf8CheckFn&& is_valid_utf8,
    AllocRespFn&& alloc_resp) {
    const std::size_t hdr_max_cap = max_header_bytes + 4u + 4096u;
    std::string hdr_buf;
    hdr_buf.reserve(std::min<std::size_t>(hdr_max_cap, 4096u));
    ScopedCleanseCharBuf chunk(4096u);

    std::size_t hdr_end_pos = std::string::npos;
    int32_t status = 0;
    for (int interim = 0; ; ) {
        hdr_end_pos = hdr_buf.find("\r\n\r\n");
        if (hdr_end_pos == std::string::npos) {
            if (hdr_buf.size() >= max_header_bytes + 4u) {
                cleanse_string(hdr_buf);
                return SALUS_NET_ERR_HEADER_TOO_LARGE;
            }
            const std::size_t remain_cap = hdr_max_cap - hdr_buf.size();
            const int want = static_cast<int>(std::min<std::size_t>(chunk.buf.size(), remain_cap));
            bool step_to = false;
            bool step_eof = false;
            const int n = read_once(ssl, sfd, chunk.buf.data(), want, deadline, step_to, step_eof);
            if (n > 0) {
                hdr_buf.append(chunk.buf.data(), static_cast<std::size_t>(n));
                OPENSSL_cleanse(chunk.buf.data(), static_cast<std::size_t>(n));
                continue;
            }
            cleanse_string(hdr_buf);
            if (n == 0) return step_eof ? SALUS_NET_ERR_HTTP_PARSE : SALUS_NET_ERR_IO;
            return step_to ? SALUS_NET_ERR_TIMEOUT : SALUS_NET_ERR_IO;
        }
        if (hdr_end_pos > max_header_bytes) {
            cleanse_string(hdr_buf);
            return SALUS_NET_ERR_HEADER_TOO_LARGE;
        }
        std::size_t first_crlf = std::string::npos;
        for (std::size_t p = 0u; p + 1u < hdr_end_pos + 2u; ++p) {
            if (hdr_buf[p] == '\r' && hdr_buf[p + 1u] == '\n') {
                first_crlf = p;
                break;
            }
            if (hdr_buf[p] == '\r' || hdr_buf[p] == '\n') {
                cleanse_string(hdr_buf);
                return SALUS_NET_ERR_HTTP_PARSE;
            }
        }
        if (first_crlf == std::string::npos) first_crlf = hdr_end_pos;
        if (!parse_http_status_line(std::string_view(hdr_buf.data(), first_crlf), status)) {
            cleanse_string(hdr_buf);
            return SALUS_NET_ERR_HTTP_PARSE;
        }
        if (status >= 100 && status <= 199 && status != 101) {
            if (interim >= 7) {
                cleanse_string(hdr_buf);
                return SALUS_NET_ERR_HTTP_PARSE;
            }
            const std::size_t consumed = hdr_end_pos + 4u;
            hdr_buf.erase(0u, consumed);
            interim++;
            continue;
        }
        break;
    }

    bool has_cl = false;
    bool is_chunked = false;
    bool cl_too_large = false;
    std::size_t expected_cl = 0u;
    std::vector<std::pair<std::string, std::string>> hdrs;
    if (!validate_and_parse_response_headers_bounded(
            std::string_view(hdr_buf.data(), hdr_end_pos),
            max_body_bytes, cl_too_large, has_cl, expected_cl, is_chunked, hdrs)) {
        cleanse_string(hdr_buf);
        return cl_too_large ? SALUS_NET_ERR_BODY_TOO_LARGE : SALUS_NET_ERR_HTTP_PARSE;
    }

    const std::size_t rem_offset = hdr_end_pos + 4u;
    const std::size_t rem_len = hdr_buf.size() - rem_offset;

    if (is_head_req || status == 204 || status == 304) {
        cleanse_string(hdr_buf);
        std::vector<uint8_t> empty_body;
        return alloc_resp(status, std::move(empty_body), true, std::move(hdrs));
    }

    std::vector<uint8_t> body;
    int32_t err = SALUS_NET_OK;
    ScopedCleanseCharBuf wire(8192u);

    if (is_chunked) {
        BoundedChunkCtx cctx;
        if (rem_len > 0u) {
            err = feed_bounded_chunk_bytes(
                cctx, hdr_buf.data() + rem_offset, rem_len, body, max_header_bytes, max_body_bytes);
        }
        cleanse_string(hdr_buf);
        while (err == SALUS_NET_OK && cctx.state != ChunkState::Done) {
            bool step_to = false;
            bool step_eof = false;
            const int n = read_once(ssl, sfd, wire.buf.data(), static_cast<int>(wire.buf.size()), deadline, step_to, step_eof);
            if (n > 0) {
                err = feed_bounded_chunk_bytes(
                    cctx, wire.buf.data(), static_cast<std::size_t>(n), body, max_header_bytes, max_body_bytes);
            } else if (n == 0) {
                err = step_eof ? SALUS_NET_ERR_HTTP_PARSE : SALUS_NET_ERR_IO;
                break;
            } else {
                err = step_to ? SALUS_NET_ERR_TIMEOUT : SALUS_NET_ERR_IO;
                break;
            }
        }
        if (err == SALUS_NET_OK && cctx.state != ChunkState::Done) err = SALUS_NET_ERR_HTTP_PARSE;
    } else if (has_cl) {
        if (rem_len > expected_cl) {
            err = SALUS_NET_ERR_HTTP_PARSE;
        } else {
            err = reserve_body_bounded(body, expected_cl, max_body_bytes);
            if (err == SALUS_NET_OK && rem_len > 0u) {
                const auto* rem_bytes = reinterpret_cast<const uint8_t*>(hdr_buf.data() + rem_offset);
                body.insert(body.end(), rem_bytes, rem_bytes + rem_len);
            }
        }
        cleanse_string(hdr_buf);
        while (err == SALUS_NET_OK && body.size() < expected_cl) {
            bool step_to = false;
            bool step_eof = false;
            const int n = read_once(ssl, sfd, wire.buf.data(), static_cast<int>(wire.buf.size()), deadline, step_to, step_eof);
            if (n > 0) {
                if (static_cast<std::size_t>(n) > expected_cl - body.size()) {
                    err = SALUS_NET_ERR_HTTP_PARSE;
                    break;
                }
                const auto* wbytes = reinterpret_cast<const uint8_t*>(wire.buf.data());
                body.insert(body.end(), wbytes, wbytes + n);
            } else if (n == 0) {
                err = step_eof ? SALUS_NET_ERR_HTTP_PARSE : SALUS_NET_ERR_IO;
                break;
            } else {
                err = step_to ? SALUS_NET_ERR_TIMEOUT : SALUS_NET_ERR_IO;
                break;
            }
        }
        if (err == SALUS_NET_OK && body.size() == expected_cl && SSL_pending(ssl) > 0) {
            char extra_probe = 0;
            bool step_to = false;
            bool step_eof = false;
            const int pn = read_once(ssl, sfd, &extra_probe, 1, deadline, step_to, step_eof);
            if (pn > 0) err = SALUS_NET_ERR_HTTP_PARSE;
        }
    } else {
        if (rem_len > max_body_bytes) {
            err = SALUS_NET_ERR_BODY_TOO_LARGE;
        } else {
            err = reserve_body_bounded(body, rem_len, max_body_bytes);
            if (err == SALUS_NET_OK && rem_len > 0u) {
                const auto* rem_bytes = reinterpret_cast<const uint8_t*>(hdr_buf.data() + rem_offset);
                body.insert(body.end(), rem_bytes, rem_bytes + rem_len);
            }
        }
        cleanse_string(hdr_buf);
        while (err == SALUS_NET_OK) {
            const std::size_t avail_budget = max_body_bytes - body.size();
            const std::size_t want = avail_budget > 0u ? std::min(avail_budget, wire.buf.size()) : 1u;
            bool step_to = false;
            bool step_eof = false;
            const int n = read_once(ssl, sfd, wire.buf.data(), static_cast<int>(want), deadline, step_to, step_eof);
            if (n > 0) {
                if (avail_budget == 0u || static_cast<std::size_t>(n) > avail_budget) {
                    err = SALUS_NET_ERR_BODY_TOO_LARGE;
                    break;
                }
                err = reserve_body_bounded(body, body.size() + static_cast<std::size_t>(n), max_body_bytes);
                if (err != SALUS_NET_OK) break;
                const auto* wbytes = reinterpret_cast<const uint8_t*>(wire.buf.data());
                body.insert(body.end(), wbytes, wbytes + n);
            } else if (n == 0) {
                if (!step_eof) err = SALUS_NET_ERR_IO;
                break;
            } else {
                err = step_to ? SALUS_NET_ERR_TIMEOUT : SALUS_NET_ERR_IO;
                break;
            }
        }
    }

    cleanse_chars(wire.buf);
    cleanse_string(hdr_buf);

    if (err != SALUS_NET_OK) {
        cleanse_bytes(body);
        cleanse_headers(hdrs);
        return err;
    }
    const bool utf8_ok = is_valid_utf8(body.data(), body.size());
    if (!allow_binary && !utf8_ok) {
        cleanse_bytes(body);
        cleanse_headers(hdrs);
        return SALUS_NET_ERR_HTTP_PARSE;
    }
    return alloc_resp(status, std::move(body), utf8_ok, std::move(hdrs));
}

}  // namespace salus::kcenon_net_http

#endif  // SALUS_KCENON_BOUNDED_HTTP_HPP
