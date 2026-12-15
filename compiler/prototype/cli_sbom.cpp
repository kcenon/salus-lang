#include "cli_subcommands.hpp"
#include "analysis.hpp"
#include "cli_file.hpp"
#include "cli_recording.hpp"
#include "live_io.hpp"
#include "mir.hpp"
#include "modules.hpp"
#include "project.hpp"
#include "replay_fingerprint.hpp"
#include "syntax.hpp"
#include "third_party/monocypher/monocypher.h"
#include "units.hpp"
#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace salus::cli_sub {
namespace {
bool uses_host_backend(const std::string& input) {
    if (!salus::project::is_manifest(input)) return true;
    const auto manifest = salus::project::load(input);
    return manifest.runtime_backend.value_or("standalone") == "standalone";
}
} // namespace

std::optional<std::string> resolve_kcenon_lock_path(const std::string& raw_arg,
                                                    const std::string& explicit_lock,
                                                    const char* driver) {
    if (!explicit_lock.empty()) return explicit_lock;
    if (!salus::project::is_manifest(raw_arg)) return std::nullopt;
    const auto manifest = salus::project::load(raw_arg);
    if (!manifest.runtime_backend || *manifest.runtime_backend != "kcenon") return std::nullopt;
    std::error_code ec;
    const auto local_lock = std::filesystem::path(raw_arg).parent_path() / "kcenon.lock.json";
    if (std::filesystem::is_regular_file(local_lock, ec) && !ec) return local_lock.string();
    std::filesystem::path cur = std::filesystem::weakly_canonical(std::filesystem::path(driver), ec).parent_path();
    for (int depth = 0; depth < 8 && !cur.empty(); ++depth) {
        const auto cand = cur / "runtime" / "adapters" / "kcenon.lock.json";
        if (std::filesystem::is_regular_file(cand, ec) && !ec) return cand.string();
        const auto parent = cur.parent_path();
        if (parent == cur) break;
        cur = parent;
    }
    return std::nullopt;
}

int sbom_command(int argc, char** argv) {
    std::string kcenon_lock_arg;
    int i = 2;
    while (i + 1 < argc) {
        const std::string_view flag = argv[i];
        if (flag == "--json") { ++i; }
        else if (flag == "--kcenon-lock" && kcenon_lock_arg.empty() && i + 2 < argc) {
            kcenon_lock_arg = argv[i + 1];
            i += 2;
        } else break;
    }
    if (i != argc - 1) return usage_error("expected sbom [--json] [--kcenon-lock FILE] FILE.salproj|FILE.sal");
    const std::string raw_arg = argv[i];
    const std::string target = entry_file(raw_arg);
    const auto source = salus::cli::read_file(target);
    if (!source) return usage_error("cannot read source file '" + target + "'");
    std::vector<salus::modules::File> files{{target, *source, {}}};
    try {
        salus::Program program = salus::parse(*source);
        const std::filesystem::path named(target);
        std::optional<std::filesystem::path> root;
        if (named.has_parent_path()) root = named.parent_path();
        salus::modules::link(program, root, files);

        std::vector<salus::project::LockedPackage> locked;
        const auto lock_path = std::filesystem::path(raw_arg).parent_path() / "salus.lock";
        std::error_code ec;
        if (std::filesystem::exists(lock_path, ec) && !ec) {
            locked = salus::project::verify_lockfile(lock_path.string());
        }

        std::vector<salus::project::LockedKcenonRepo> kcenon_soup;
        if (const auto kl = resolve_kcenon_lock_path(raw_arg, kcenon_lock_arg, argv[0])) {
            kcenon_soup = salus::project::read_kcenon_lock(*kl);
        }

        std::cout << "{\"bomFormat\":\"CycloneDX\",\"specVersion\":\"1.5\",\"version\":1,\"components\":[";
        bool first = true;
        for (const auto& f : files) {
            if (!first) std::cout << ',';
            first = false;
            std::cout << "{\"type\":\"library\",\"name\":" << json_escape(std::filesystem::path(f.path).filename().string())
                      << ",\"scope\":\"required\",\"hashes\":[{\"alg\":\"SHA-256\",\"content\":"
                      << json_escape(salus::replay::source_digest(f.text)) << "}]}";
        }
        for (const auto& p : locked) {
            if (!first) std::cout << ',';
            first = false;
            std::cout << "{\"type\":\"library\",\"name\":" << json_escape(p.name)
                      << ",\"scope\":\"soup\",\"hashes\":[{\"alg\":\"SHA-256\",\"content\":"
                      << json_escape(p.digest) << "}]}";
        }
        for (const auto& k : kcenon_soup) {
            if (!first) std::cout << ',';
            first = false;
            std::cout << "{\"type\":\"library\",\"name\":" << json_escape("kcenon/" + k.name)
                      << ",\"version\":" << json_escape(k.commit_sha)
                      << ",\"purl\":" << json_escape("pkg:github/kcenon/" + k.name + "@" + k.commit_sha)
                      << ",\"scope\":\"soup\",\"hashes\":[{\"alg\":\"SHA-1\",\"content\":"
                      << json_escape(k.commit_sha) << "}]}";
        }
        std::cout << "]}\n";
        return exit_ok;
    } catch (const salus::Diagnostic& d) {
        report(salus::modules::path_of(files, d, target), d);
        return exit_diagnosed;
    }
}

int provenance_command(int argc, char** argv) {
    std::string binary_path;
    std::string kcenon_lock_arg;
    int i = 2;
    while (i + 1 < argc) {
        const std::string_view flag = argv[i];
        if (flag == "--json") { ++i; }
        else if (flag == "-b" && binary_path.empty() && i + 2 < argc) { binary_path = argv[i + 1]; i += 2; }
        else if (flag == "--kcenon-lock" && kcenon_lock_arg.empty() && i + 2 < argc) { kcenon_lock_arg = argv[i + 1]; i += 2; }
        else break;
    }
    if (binary_path.empty() || i != argc - 1)
        return usage_error("expected provenance -b BINARY [--json] [--kcenon-lock FILE] FILE.salproj|FILE.sal");
    const std::string raw_arg = argv[i];
    const std::string target = entry_file(raw_arg);
    const auto source = salus::cli::read_file(target);
    if (!source) return usage_error("cannot read source file '" + target + "'");
    const auto bin_bytes = salus::cli::read_file(binary_path);
    if (!bin_bytes) return usage_error("cannot read binary '" + binary_path + "'");
    std::vector<salus::modules::File> files{{target, *source, {}}};
    try {
        salus::Program program = salus::parse(*source);
        const std::filesystem::path named(target);
        std::optional<std::filesystem::path> root;
        if (named.has_parent_path()) root = named.parent_path();
        salus::modules::link(program, root, files);

        const std::string src_digest = salus::modules::digest(files);
        const std::string bin_digest = salus::replay::source_digest(*bin_bytes);
        std::optional<std::string> lock_digest;
        const auto lock_path = std::filesystem::path(raw_arg).parent_path() / "salus.lock";
        std::error_code ec;
        if (std::filesystem::exists(lock_path, ec) && !ec) {
            if (const auto lb = salus::cli::read_file(lock_path.string()))
                lock_digest = salus::replay::source_digest(*lb);
        }

        std::optional<std::string> kcenon_lock_digest;
        if (const auto kl = resolve_kcenon_lock_path(raw_arg, kcenon_lock_arg, argv[0])) {
            (void)salus::project::read_kcenon_lock(*kl);
            if (const auto klb = salus::cli::read_file(*kl))
                kcenon_lock_digest = salus::replay::source_digest(*klb);
        }

        // 다른 백엔드의 출처도 읽을 수 있지만 재빌드 성공으로 표시하지 않는다.
        std::string comparison = "unsupported-backend";
        if (kcenon_lock_arg.empty() && uses_host_backend(raw_arg)) {
            salus::check(program, true);
            const auto module = salus::cli::lower_linked(program, files, false);
            try {
                comparison = salus::mir::matches_host_release(module, target, argv[0], *bin_bytes)
                                 ? "match" : "mismatch";
            } catch (const std::exception&) {
                comparison = "unavailable";
            }
        }
        std::cout << "{\"schema\":\"salus.provenance.v1\",\"reproducible\":"
                  << (comparison == "match" ? "true" : "false")
                  << ",\"profile\":" << (comparison == "match" ? "\"release\"" : "null")
                  << ",\"host_release_comparison\":" << json_escape(comparison)
                  << ",\"entry\":" << json_escape(target)
                  << ",\"source_digest\":" << json_escape(src_digest)
                  << ",\"lockfile_digest\":" << (lock_digest ? json_escape(*lock_digest) : "null");
        if (kcenon_lock_digest) {
            std::cout << ",\"kcenon_lock_digest\":" << json_escape(*kcenon_lock_digest);
        }
        std::cout << ",\"binary_digest\":" << json_escape(bin_digest)
                  << ",\"binary_size\":" << bin_bytes->size() << "}\n";
        return exit_ok;
    } catch (const salus::Diagnostic& d) {
        report(salus::modules::path_of(files, d, target), d);
        return exit_diagnosed;
    }
}

int verify_binary_command(int argc, char** argv) {
    std::string prov_path;
    std::string policy = "fail-closed";
    int i = 2;
    while (i + 1 < argc) {
        const std::string_view flag = argv[i];
        if (flag == "--provenance" && prov_path.empty() && i + 2 < argc) { prov_path = argv[i + 1]; i += 2; }
        else if (flag == "--policy" && i + 2 < argc) { policy = argv[i + 1]; i += 2; }
        else break;
    }
    if (prov_path.empty() || i != argc - 1)
        return usage_error("expected verify-binary --provenance PROV.json [--policy fail-closed|degraded] BINARY");
    if (policy != "fail-closed" && policy != "degraded")
        return usage_error("--policy expects fail-closed or degraded");
    const std::string bin_path = argv[i];
    const auto prov_text = salus::cli::read_file(prov_path);
    if (!prov_text) return usage_error("cannot read provenance '" + prov_path + "'");
    const auto bin_bytes = salus::cli::read_file(bin_path);
    if (!bin_bytes) return usage_error("cannot read binary '" + bin_path + "'");

    // 들여쓴 증거 파일도 읽되, 중복 키나 중첩된 다른 객체의 해시는 받지 않는다.
    std::string expected;
    try {
        auto field = salus::live_io::call(salus::live_io::Op::JsonGetStr, {}, {}, *prov_text, "binary_digest");
        if (!field.text || !salus::replay::is_digest(*field.text))
            return usage_error("malformed binary_digest in provenance");
        expected = std::move(*field.text);
    } catch (const salus::live_io::Error&) {
        return usage_error("expected a valid provenance object with one top-level binary_digest string");
    }
    const std::string actual = salus::replay::source_digest(*bin_bytes);

    if (actual == expected) {
        std::cout << "{\"status\":\"verified\",\"policy\":" << json_escape(policy)
                  << ",\"binary_digest\":" << json_escape(actual) << "}\n";
        return exit_ok;
    }
    if (policy == "degraded") {
        std::cout << "{\"status\":\"degraded\",\"policy\":\"degraded\",\"reason\":\"binary digest mismatch\""
                  << ",\"expected\":" << json_escape(expected)
                  << ",\"actual\":" << json_escape(actual) << "}\n";
        return exit_usage;
    }
    std::cerr << bin_path << ":1:1: [E_PROJECT] binary integrity check failed (fail-closed): expected "
              << expected << ", got " << actual << '\n';
    return exit_diagnosed;
}

int seal_command(int argc, char** argv) {
    std::string consent, key_text, out_path;
    std::string channel = "diag";
    int retention_days = 30;
    int i = 2;
    while (i + 1 < argc) {
        const std::string_view flag = argv[i];
        if (flag == "--consent" && i + 2 < argc) { consent = argv[i + 1]; i += 2; }
        else if (flag == "--key" && i + 2 < argc) { key_text = argv[i + 1]; i += 2; }
        else if (flag == "--channel" && i + 2 < argc) { channel = argv[i + 1]; i += 2; }
        else if (flag == "--retention" && i + 2 < argc) {
            const std::string_view num = argv[i + 1];
            const auto [end, ec] = std::from_chars(num.data(), num.data() + num.size(), retention_days);
            if (ec != std::errc{} || end != num.data() + num.size() || retention_days <= 0)
                return usage_error("--retention expects a positive number of days");
            i += 2;
        } else if (flag == "-o" && out_path.empty() && i + 2 < argc) { out_path = argv[i + 1]; i += 2; }
        else break;
    }
    if (i != argc - 1 || out_path.empty() || key_text.empty())
        return usage_error("expected seal --consent ID [--retention DAYS] [--channel diag|ops|audit|security] --key KEY -o BUNDLE INPUT");
    if (consent.find_first_not_of(" \t\r\n") == std::string::npos) {
        std::cerr << "salus: [E_PROJECT] sealed diagnostics require a non-empty --consent ID\n";
        return exit_diagnosed;
    }
    if (channel != "diag" && channel != "ops" && channel != "audit" && channel != "security")
        return usage_error("--channel expects diag, ops, audit or security");

    const std::string in_path = argv[i];
    const auto plain = salus::cli::read_file(in_path);
    if (!plain) return usage_error("cannot read input '" + in_path + "'");

    if (channel == "diag" || channel == "ops") {
        for (std::string_view marker : {"PHI:", "RRN:", "PID-5|", "PatientName="}) {
            if (plain->find(marker) != std::string::npos) {
                std::cerr << in_path << ":1:1: [E_PHI] unmasked PHI marker '" << marker
                          << "' is forbidden in '" << channel << "' channel\n";
                return exit_diagnosed;
            }
        }
    }

    const std::string input_digest = salus::replay::source_digest(*plain);
    const std::string header = "{\"consent\":" + json_escape(consent) +
                               ",\"retention_days\":" + std::to_string(retention_days) +
                               ",\"channel\":" + json_escape(channel) +
                               ",\"input_digest\":" + json_escape(input_digest) + "}";

    std::uint8_t key32[32]{};
    crypto_blake2b(key32, sizeof(key32), reinterpret_cast<const std::uint8_t*>(key_text.data()), key_text.size());
    std::uint8_t nonce[24]{};
    const std::string nonce_seed = consent + ":" + channel + ":" + input_digest;
    crypto_blake2b(nonce, sizeof(nonce), reinterpret_cast<const std::uint8_t*>(nonce_seed.data()), nonce_seed.size());

    std::uint8_t mac[16]{};
    std::string cipher(plain->size(), '\0');
    crypto_aead_lock(reinterpret_cast<std::uint8_t*>(cipher.data()), mac, key32, nonce,
                     reinterpret_cast<const std::uint8_t*>(header.data()), header.size(),
                     reinterpret_cast<const std::uint8_t*>(plain->data()), plain->size());
    crypto_wipe(key32, sizeof(key32));

    std::ofstream out(out_path, std::ios::binary | std::ios::trunc);
    if (!out) return usage_error("cannot write sealed bundle '" + out_path + "'");
    out.write("SALDIAG1", 8);
    const std::uint32_t hlen = static_cast<std::uint32_t>(header.size());
    const unsigned char len_bytes[4] = {
        static_cast<unsigned char>(hlen & 0xffU),
        static_cast<unsigned char>((hlen >> 8) & 0xffU),
        static_cast<unsigned char>((hlen >> 16) & 0xffU),
        static_cast<unsigned char>((hlen >> 24) & 0xffU),
    };
    out.write(reinterpret_cast<const char*>(len_bytes), 4);
    out.write(header.data(), static_cast<std::streamsize>(header.size()));
    out.write(reinterpret_cast<const char*>(nonce), 24);
    out.write(reinterpret_cast<const char*>(mac), 16);
    out.write(cipher.data(), static_cast<std::streamsize>(cipher.size()));
    if (!out) return usage_error("failed writing sealed bundle");
    std::cout << header << '\n';
    return exit_ok;
}

int unseal_command(int argc, char** argv) {
    std::string key_text;
    bool meta_only = false;
    int i = 2;
    while (i + 1 < argc) {
        const std::string_view flag = argv[i];
        if (flag == "--key" && i + 2 < argc) { key_text = argv[i + 1]; i += 2; }
        else if (flag == "--meta-only" && !meta_only) { meta_only = true; ++i; }
        else break;
    }
    if (i != argc - 1 || key_text.empty())
        return usage_error("expected unseal --key KEY [--meta-only] BUNDLE");
    const std::string path = argv[i];
    const auto raw = salus::cli::read_file(path);
    if (!raw) return usage_error("cannot read sealed bundle '" + path + "'");
    if (raw->size() < 8 + 4 + 24 + 16 || std::string_view(*raw).substr(0, 8) != "SALDIAG1") {
        std::cerr << path << ":1:1: [E_PROJECT] invalid sealed diagnostic bundle header\n";
        return exit_diagnosed;
    }
    const auto* bytes = reinterpret_cast<const unsigned char*>(raw->data());
    const std::uint32_t hlen = static_cast<std::uint32_t>(bytes[8]) |
                               (static_cast<std::uint32_t>(bytes[9]) << 8) |
                               (static_cast<std::uint32_t>(bytes[10]) << 16) |
                               (static_cast<std::uint32_t>(bytes[11]) << 24);
    if (raw->size() < 12ULL + hlen + 24ULL + 16ULL) {
        std::cerr << path << ":1:1: [E_PROJECT] truncated sealed diagnostic bundle\n";
        return exit_diagnosed;
    }
    const std::string_view header(raw->data() + 12, hlen);
    const std::uint8_t* nonce = reinterpret_cast<const std::uint8_t*>(raw->data() + 12 + hlen);
    const std::uint8_t* mac = nonce + 24;
    const std::uint8_t* cipher = mac + 16;
    const std::size_t cipher_len = raw->size() - (12 + hlen + 24 + 16);

    std::uint8_t key32[32]{};
    crypto_blake2b(key32, sizeof(key32), reinterpret_cast<const std::uint8_t*>(key_text.data()), key_text.size());
    std::string plain(cipher_len, '\0');
    const int rc = crypto_aead_unlock(reinterpret_cast<std::uint8_t*>(plain.data()), mac, key32, nonce,
                                      reinterpret_cast<const std::uint8_t*>(header.data()), header.size(),
                                      cipher, cipher_len);
    crypto_wipe(key32, sizeof(key32));
    if (rc != 0) {
        std::cerr << path << ":1:1: [E_PROJECT] sealed diagnostic authentication failed (wrong key or tampered bundle)\n";
        return exit_diagnosed;
    }
    if (meta_only) std::cout << header << '\n';
    else std::cout << plain;
    return exit_ok;
}

int coverage_matrix_command(int argc, char** argv) {
    bool library = false;
    int i = 2;
    while (i + 1 < argc) {
        const std::string_view flag = argv[i];
        if (flag == "--json") { ++i; }
        else if (flag == "--library" && !library) { library = true; ++i; }
        else break;
    }
    if (i != argc - 1) return usage_error("expected coverage-matrix [--json] [--library] FILE");
    const std::string target = entry_file(argv[i]);
    const auto source = salus::cli::read_file(target);
    if (!source) return usage_error("cannot read source file '" + target + "'");
    std::vector<salus::modules::File> files{{target, *source, {}}};
    try {
        salus::Program program = salus::parse(*source);
        const std::filesystem::path named(target);
        std::optional<std::filesystem::path> root;
        if (named.has_parent_path()) root = named.parent_path();
        salus::modules::link(program, root, files);
        salus::check(program, !library);

        std::unordered_map<std::string, std::size_t> mir_branches;
        if (!library) {
            const auto mod = salus::cli::lower_linked(program, files, false);
            for (const auto& mfn : mod.functions) {
                std::size_t branches = 0;
                for (const auto& ins : mfn.code) {
                    if (ins.op == salus::mir::Op::Branch) ++branches;
                }
                mir_branches[mfn.name] = branches;
            }
        }

        std::set<std::string> verified_ids;
        for (const auto& fn : program.functions) {
            for (const auto& v : fn.trace.verifies) verified_ids.insert(v);
        }

        std::size_t total_decisions = 0;
        std::cout << "{\"schema\":\"salus.coverage_matrix.v1\",\"functions\":[";
        for (std::size_t fi = 0; fi < program.functions.size(); ++fi) {
            const auto& fn = program.functions[fi];
            const std::size_t decisions = mir_branches.contains(fn.name) ? mir_branches[fn.name] : 0;
            total_decisions += decisions;
            if (fi) std::cout << ',';
            std::cout << "{\"name\":" << json_escape(fn.name)
                      << ",\"is_test\":" << (fn.is_test ? "true" : "false")
                      << ",\"mir_decision_points\":" << decisions
                      << ",\"requirements\":[";
            std::size_t ri = 0;
            for (const auto& r : fn.trace.requirements) {
                if (ri++) std::cout << ',';
                std::cout << "{\"id\":" << json_escape(r)
                          << ",\"verified\":" << (verified_ids.contains(r) ? "true" : "false") << '}';
            }
            std::cout << "],\"risk_controls\":[";
            std::size_t ci = 0;
            for (const auto& [cid, hz] : fn.trace.controls) {
                if (ci++) std::cout << ',';
                std::cout << "{\"id\":" << json_escape(cid)
                          << ",\"hazard\":" << json_escape(hz)
                          << ",\"verified\":" << (verified_ids.contains(cid) ? "true" : "false") << '}';
            }
            std::cout << "],\"verifies\":[";
            std::size_t vi = 0;
            for (const auto& v : fn.trace.verifies) {
                if (vi++) std::cout << ',';
                std::cout << json_escape(v);
            }
            std::cout << "]}";
        }
        std::cout << "],\"total_decision_points\":" << total_decisions
                  << ",\"verified_count\":" << verified_ids.size() << "}\n";
        return exit_ok;
    } catch (const salus::Diagnostic& d) {
        report(salus::modules::path_of(files, d, target), d);
        return exit_diagnosed;
    }
}

int evidence_command(int argc, char** argv) {
    std::string binary_path, out_dir;
    char safety_class = 0;
    int i = 2;
    while (i + 1 < argc) {
        const std::string_view flag = argv[i];
        if (flag == "--binary" && binary_path.empty() && i + 2 < argc) { binary_path = argv[i + 1]; i += 2; }
        else if (flag == "--safety-class" && !safety_class && i + 2 < argc) {
            const std::string_view cls = argv[i + 1];
            if (cls != "A" && cls != "B")
                return usage_error("evidence --safety-class supports release Class A or B");
            safety_class = cls[0];
            i += 2;
        } else if (flag == "-o" && out_dir.empty() && i + 2 < argc) { out_dir = argv[i + 1]; i += 2; }
        else break;
    }
    if (binary_path.empty() || !safety_class || out_dir.empty() || i != argc - 1)
        return usage_error("expected evidence --binary BIN --safety-class A|B -o OUT_DIR FILE.salproj|FILE.sal");

    const std::string target = entry_file(argv[i]);
    const auto source = salus::cli::read_file(target);
    if (!source) return usage_error("cannot read source file '" + target + "'");
    const auto bin_bytes = salus::cli::read_file(binary_path);
    if (!bin_bytes) return usage_error("cannot read release binary '" + binary_path + "'");

    std::vector<salus::modules::File> files{{target, *source, {}}};
    try {
        salus::Program program = salus::parse(*source);
        const std::filesystem::path named(target);
        std::optional<std::filesystem::path> root;
        if (named.has_parent_path()) root = named.parent_path();
        salus::modules::link(program, root, files);
        salus::check(program, true);
        enforce_safety_class(program, safety_class);

        const auto mod = salus::cli::lower_linked(program, files, false);
        if (!uses_host_backend(argv[i]))
            return usage_error("evidence requires a standalone host release build");
        try {
            if (!salus::mir::matches_host_release(mod, target, argv[0], *bin_bytes))
                return usage_error("binary does not match a fresh standalone host --release build");
        } catch (const std::exception& e) {
            return usage_error("cannot verify standalone host --release build: " + std::string(e.what()));
        }
        std::size_t total_decisions = 0;
        for (const auto& mfn : mod.functions) {
            for (const auto& ins : mfn.code) {
                if (ins.op == salus::mir::Op::Branch) ++total_decisions;
            }
        }
        std::size_t allow_count = 0, unsafe_count = 0;
        std::function<void(const salus::Expr&)> count_expr;
        std::function<void(const std::vector<salus::Statement>&)> count_stmts;
        count_expr = [&](const salus::Expr& e) {
            if (e.is_unsafe) ++unsafe_count;
            for (const auto& a : e.args) count_expr(a);
            count_stmts(e.body);
        };
        count_stmts = [&](const std::vector<salus::Statement>& stmts) {
            for (const auto& st : stmts) {
                if (st.plaintext_allow) ++allow_count;
                for (const auto& v : st.values) count_expr(v);
                if (st.function) count_stmts(st.function->body);
            }
        };
        for (const auto& fn : program.functions) count_stmts(fn.body);

        const std::string src_digest = salus::modules::digest(files);
        const std::string bin_digest = salus::replay::source_digest(*bin_bytes);
        const std::string core = "{\"schema\":\"salus.evidence.v1\",\"release_only\":true"
                                 ",\"safety_class\":" + json_escape(std::string(1, safety_class)) +
                                 ",\"entry\":" + json_escape(target) +
                                 ",\"source_digest\":" + json_escape(src_digest) +
                                 ",\"binary_digest\":" + json_escape(bin_digest) +
                                 ",\"binary_size\":" + std::to_string(bin_bytes->size()) +
                                 ",\"mir_decision_points\":" + std::to_string(total_decisions) +
                                 ",\"plaintext_allows\":" + std::to_string(allow_count) +
                                 ",\"unsafe_blocks\":" + std::to_string(unsafe_count) +
                                 ",\"extern_functions\":" + std::to_string(program.extern_functions.size());
        const std::string bundle_digest = salus::replay::source_digest(core);
        const std::string manifest = core + ",\"bundle_digest\":" + json_escape(bundle_digest) + "}\n";

        std::error_code ec;
        std::filesystem::create_directories(out_dir, ec);
        if (ec) return usage_error("cannot create evidence directory '" + out_dir + "'");
        const auto manifest_path = std::filesystem::path(out_dir) / "manifest.json";
        const auto aliases_manifest = [&](const std::string& path) {
            return std::filesystem::equivalent(manifest_path, path, ec);
        };
        if (aliases_manifest(binary_path) || aliases_manifest(argv[i]) ||
            std::ranges::any_of(files, [&](const auto& file) { return aliases_manifest(file.path); }))
            return usage_error("evidence manifest would overwrite an input");
        if (!salus::cli::write_file_atomic(manifest_path.string(), manifest, false))
            return usage_error("cannot write evidence manifest");
        std::cout << manifest;
        return exit_ok;
    } catch (const salus::Diagnostic& d) {
        report(salus::modules::path_of(files, d, target), d);
        return exit_diagnosed;
    }
}

namespace {
std::string_view trim_entry(std::string_view text, std::string_view blanks = " \t\r\n") {
    const auto first = text.find_first_not_of(blanks);
    if (first == std::string_view::npos) return {};
    return text.substr(first, text.find_last_not_of(blanks) - first + 1);
}

bool check_display_unit(std::string_view unit) {
    // 언어의 단독 스칼라는 빈 단위를 허용하지만 표시·입력 명령은 단위 표기가 필수다.
    if (unit.empty()) {
        report("<units>", {{1, 1}, "E_UNIT", "missing explicit unit"});
        return false;
    }
    try {
        (void)salus::parse_unit(unit, {1, 1});
    } catch (const salus::Diagnostic& d) {
        report("<units>", d);
        return false;
    }
    // 연산자 주변의 공백은 허용하되 별도 숫자 필드를 앞 기호의 지수로 읽지 않는다.
    const auto is_operator = [](char c) { return c == '.' || c == '/'; };
    for (auto i = unit.find_first_of(" \t"); i != unit.npos;) {
        const auto next = unit.find_first_not_of(" \t", i);
        if (next == unit.npos) break;
        if (i > 0 && !is_operator(unit[i - 1]) && !is_operator(unit[next])) {
            report("<units>", {{1, 1}, "E_UNIT", "unit exponents must be attached to the unit symbol"});
            return false;
        }
        i = unit.find_first_of(" \t", next);
    }
    return true;
}
} // namespace

int units_command(int argc, char** argv) {
    if (argc < 3) return usage_error("expected units format|parse-entry ...");
    const std::string_view sub = argv[2];
    static constexpr std::array<std::string_view, 3> input_aliases{"ml=mL", "mmHg=mm[Hg]", "mcg=ug"};
    if (argc == 3 && (sub == "--help" || sub == "-h")) {
        std::cout << "salus units format [--kind dose|measurement] VALUE UNIT\n"
                     "salus units parse-entry [--allow-alias LIST] 'VALUE UNIT'\n"
                     "Use an explicit unit. Attach exponents to their symbols, as in kg/m2.\n"
                     "The default dose format removes trailing fractional zeros. Measurement preserves them.\n"
                     "LIST selects comma-separated whole-unit spellings. Each pair may appear once.\n"
                     "Supported pairs are";
        for (auto pair : input_aliases) std::cout << ' ' << pair;
        std::cout << "\nExit codes\n  0 success\n  1 invalid input (E_UNIT)\n  2 invalid options\n";
        return exit_ok;
    }

    auto normalize_number = [](std::string_view raw, bool strip_trailing_zeros) -> std::optional<std::string> {
        std::string s(trim_entry(raw));
        bool neg = false;
        if (!s.empty() && (s.front() == '-' || s.front() == '+')) {
            neg = (s.front() == '-');
            s.erase(s.begin());
        }
        if (s.empty()) return std::nullopt;
        if (s.front() == '.') s.insert(s.begin(), '0'); // ISMP leading zero: .5 -> 0.5
        int dots = 0;
        for (char c : s) {
            if (c == '.') { if (++dots > 1) return std::nullopt; }
            else if (c < '0' || c > '9') return std::nullopt;
        }
        if (s.back() == '.') return std::nullopt;
        // Strip redundant leading zeros before decimal point (keep at least one digit)
        std::size_t dot = s.find('.');
        std::string int_part = dot == std::string::npos ? s : s.substr(0, dot);
        std::string frac_part = dot == std::string::npos ? "" : s.substr(dot + 1);
        std::size_t first_nz = int_part.find_first_not_of('0');
        int_part = first_nz == std::string::npos ? "0" : int_part.substr(first_nz);
        if (strip_trailing_zeros && !frac_part.empty()) {
            while (!frac_part.empty() && frac_part.back() == '0') frac_part.pop_back();
        }
        std::string out = (neg && (int_part != "0" || !frac_part.empty())) ? "-" : "";
        out += int_part;
        if (!frac_part.empty()) { out.push_back('.'); out += frac_part; }
        return out;
    };

    if (sub == "format") {
        std::string_view kind = "dose";
        int i = 3;
        if (i + 1 < argc && std::string_view(argv[i]) == "--kind") {
            kind = argv[i + 1];
            i += 2;
        }
        if (i + 2 != argc || std::string_view(argv[i]) == "--kind" ||
            (kind != "dose" && kind != "measurement"))
            return usage_error("expected units format [--kind dose|measurement] VALUE UNIT");
        const std::string_view val_str = argv[i];
        const auto unit_str = trim_entry(argv[i + 1], " \t");
        if (!check_display_unit(unit_str)) return exit_diagnosed;
        const auto formatted = normalize_number(val_str, kind == "dose");
        if (!formatted) {
            report("<units>", {{1, 1}, "E_UNIT", "invalid numeric value '" + std::string(val_str) + "'"});
            return exit_diagnosed;
        }
        std::cout << *formatted << ' ' << unit_str << '\n';
        return exit_ok;
    }

    if (sub == "parse-entry") {
        // 숫자를 환산하지 않는 입력 별칭이다. 기존 단위나 금지 약어의 재정의는 허용하지 않는다.
        std::map<std::string_view, std::string_view> aliases;
        int i = 3;
        while (i < argc && std::string_view(argv[i]) == "--allow-alias") {
            if (i + 2 >= argc) return usage_error("--allow-alias requires a list and an entry");
            std::string_view spec = argv[i + 1];
            for (;;) {
                const auto comma = spec.find(',');
                const auto pair = spec.substr(0, comma);
                if (std::find(input_aliases.begin(), input_aliases.end(), pair) == input_aliases.end())
                    return usage_error("invalid --allow-alias pair (see 'salus units --help')");
                const auto eq = pair.find('=');
                if (!aliases.emplace(pair.substr(0, eq), pair.substr(eq + 1)).second)
                    return usage_error("duplicate --allow-alias entry");
                if (comma == std::string_view::npos) break;
                spec.remove_prefix(comma + 1);
            }
            i += 2;
        }
        if (i != argc - 1) return usage_error("expected units parse-entry [--allow-alias a=b,...] ENTRY");
        const auto trimmed = trim_entry(argv[i]);
        if (trimmed.empty()) {
            report("<units>", {{1, 1}, "E_UNIT", "empty clinical unit entry"});
            return exit_diagnosed;
        }
        if (trimmed.find_first_of("\r\n") != trimmed.npos) {
            report("<units>", {{1, 1}, "E_UNIT", "unit entry must be on one line"});
            return exit_diagnosed;
        }
        const auto sep = trimmed.find_first_of(" \t");
        if (sep == std::string_view::npos) {
            report("<units>", {{1, 1}, "E_UNIT", "missing explicit unit in clinical entry '" + std::string(trimmed) + "'"});
            return exit_diagnosed;
        }
        const std::string_view num_part = trimmed.substr(0, sep);
        const auto entered = trim_entry(trimmed.substr(sep), " \t");
        const auto it = aliases.find(entered);
        const std::string unit_part(it == aliases.end() ? entered : it->second);
        if (!check_display_unit(unit_part)) return exit_diagnosed;
        const auto canonical = normalize_number(num_part, true);
        const auto preserved = normalize_number(num_part, false);
        if (!canonical || !preserved) {
            report("<units>", {{1, 1}, "E_UNIT", "invalid numeric value in clinical entry '" + std::string(num_part) + "'"});
            return exit_diagnosed;
        }
        std::cout << "{\"dose_display\":" << json_escape(*canonical + " " + unit_part)
                  << ",\"measurement_display\":" << json_escape(*preserved + " " + unit_part)
                  << ",\"unit\":" << json_escape(unit_part) << "}\n";
        return exit_ok;
    }

    return usage_error("expected units format or units parse-entry");
}

int doc_command(int argc, char** argv) {
    bool as_json = false;
    int i = 2;
    while (i + 1 < argc) {
        const std::string_view flag = argv[i];
        if (flag == "--json") { as_json = true; ++i; }
        else if (flag == "--markdown") { as_json = false; ++i; }
        else break;
    }
    if (i != argc - 1) return usage_error("expected doc [--json|--markdown] FILE|DIR");
    const std::string input = argv[i];
    std::error_code ec;
    std::vector<std::string> targets;
    if (std::filesystem::is_directory(input, ec) && !ec) {
        for (const auto& entry : std::filesystem::directory_iterator(input, ec)) {
            if (entry.is_regular_file(ec) && entry.path().extension() == ".sal") {
                targets.push_back(entry.path().string());
            }
        }
        std::sort(targets.begin(), targets.end());
    } else {
        targets.push_back(entry_file(input));
    }
    if (targets.empty()) return usage_error("no .sal files found at '" + input + "'");

    auto extract_doc = [](const std::vector<std::string>& lines, int decl_line) -> std::string {
        if (decl_line <= 1 || static_cast<std::size_t>(decl_line - 1) > lines.size()) return {};
        std::vector<std::string> doc_lines;
        for (int ln = decl_line - 2; ln >= 0; --ln) {
            const std::string& raw = lines[static_cast<std::size_t>(ln)];
            const auto first = raw.find_first_not_of(" \t\r");
            if (first == std::string::npos) break;
            std::string_view sv(raw.data() + first, raw.size() - first);
            if (!sv.starts_with("//")) break;
            sv.remove_prefix(2);
            if (!sv.empty() && sv.front() == '/') sv.remove_prefix(1);
            if (!sv.empty() && sv.front() == ' ') sv.remove_prefix(1);
            while (!sv.empty() && (sv.back() == '\r' || sv.back() == ' ')) sv.remove_suffix(1);
            doc_lines.emplace_back(sv);
        }
        std::reverse(doc_lines.begin(), doc_lines.end());
        std::string joined;
        for (std::size_t idx = 0; idx < doc_lines.size(); ++idx) {
            if (idx) joined.push_back('\n');
            joined += doc_lines[idx];
        }
        return joined;
    };

    struct DocItem { std::string kind, name, signature, doc; int line; };
    struct DocModule { std::string module_name, file; std::vector<DocItem> items; };
    std::vector<DocModule> modules;

    for (const auto& path : targets) {
        const auto text = salus::cli::read_file(path);
        if (!text) return usage_error("cannot read source file '" + path + "'");
        std::vector<std::string> lines;
        std::istringstream iss(*text);
        std::string line;
        while (std::getline(iss, line)) lines.push_back(line);
        salus::Program prog;
        try {
            prog = salus::parse(*text);
        } catch (const salus::Diagnostic& d) {
            report(path, d);
            return exit_diagnosed;
        }
        DocModule mod{prog.module_name, path, {}};
        for (const auto& fn : prog.functions) {
            if (!fn.exported) continue;
            std::string sig = (fn.is_async ? "async fn " : "fn ") + fn.name + "(";
            for (std::size_t p = 0; p < fn.params.size(); ++p) {
                if (p) sig += ", ";
                sig += fn.params[p].name + ": " + fn.params[p].type.name;
            }
            sig += ") -> " + fn.result.name;
            mod.items.push_back({"fn", fn.name, sig, extract_doc(lines, fn.pos.line), fn.pos.line});
        }
        for (const auto& st : prog.structures) {
            if (!st.exported) continue;
            const std::string kind = st.variants ? "enum" : "struct";
            mod.items.push_back({kind, st.name, kind + " " + st.name, extract_doc(lines, st.pos.line), st.pos.line});
        }
        for (const auto& c : prog.constants) {
            if (!c.exported) continue;
            mod.items.push_back({"const", c.name, "const " + c.name + ": " + c.type.name,
                                 extract_doc(lines, c.pos.line), c.pos.line});
        }
        modules.push_back(std::move(mod));
    }

    if (as_json) {
        std::cout << "{\"modules\":[";
        for (std::size_t mi = 0; mi < modules.size(); ++mi) {
            const auto& m = modules[mi];
            if (mi) std::cout << ',';
            std::cout << "{\"module\":" << json_escape(m.module_name)
                      << ",\"file\":" << json_escape(m.file) << ",\"items\":[";
            for (std::size_t ii = 0; ii < m.items.size(); ++ii) {
                const auto& it = m.items[ii];
                if (ii) std::cout << ',';
                std::cout << "{\"kind\":" << json_escape(it.kind)
                          << ",\"name\":" << json_escape(it.name)
                          << ",\"signature\":" << json_escape(it.signature)
                          << ",\"doc\":" << json_escape(it.doc)
                          << ",\"line\":" << it.line << '}';
            }
            std::cout << "]}";
        }
        std::cout << "]}\n";
    } else {
        for (const auto& m : modules) {
            std::cout << "# Module `" << m.module_name << "`\n\n";
            for (const auto& it : m.items) {
                std::cout << "## `" << it.signature << "`\n\n";
                if (!it.doc.empty()) std::cout << it.doc << "\n\n";
            }
        }
    }
    return exit_ok;
}

} // namespace salus::cli_sub
