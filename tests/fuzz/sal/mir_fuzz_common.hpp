#pragma once

#include "mir.hpp"
#include "modules.hpp"
#include "syntax.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace salus::fuzz {

// Preloads, type-checks, and lowers a Salus fuzz driver importing `stdlib/salus/*.sal` once,
// then injects raw fuzz bytes directly into the lowered Op::String sentinel slot on each
// libFuzzer iteration so stdlib decoders run at MIR speed without per-iteration parsing.
class CachedSalusFuzzer {
public:
    CachedSalusFuzzer(const char* virtual_name, const std::string& driver_src,
                      std::size_t max_input_bytes = 2048)
        : virtual_name_(virtual_name ? virtual_name : ""), max_input_bytes_(max_input_bytes) {
        try {
            std::vector<salus::modules::File> files;
            auto program = salus::modules::load(virtual_name, driver_src, std::nullopt, files);
            salus::check(program, /*require_main=*/true);
            mod_ = salus::mir::lower(program, /*debug=*/false);
            for (std::size_t f = 0; f < mod_.functions.size(); ++f) {
                const auto& code = mod_.functions[f].code;
                for (std::size_t i = 0; i < code.size(); ++i) {
                    if (code[i].op == salus::mir::Op::String && code[i].text == "__SALUS_FUZZ_INPUT__") {
                        patch_sites_.emplace_back(f, i);
                    }
                }
            }
            if (patch_sites_.empty()) {
                std::cerr << "fuzz driver " << virtual_name << " contains no __SALUS_FUZZ_INPUT__ sentinel\n";
                std::abort();
            }
        } catch (const salus::Diagnostic& d) {
            std::cerr << "failed to initialize fuzzer " << virtual_name << ": [" << d.code << "] "
                      << d.message << "\n";
            std::abort();
        } catch (const std::exception& e) {
            std::cerr << "failed to initialize fuzzer " << virtual_name << ": " << e.what() << "\n";
            std::abort();
        }
    }

    int run(const uint8_t* data, size_t size) {
        const std::size_t len = std::min(size, max_input_bytes_);
        std::string payload(reinterpret_cast<const char*>(data), len);
        for (const auto& [f, i] : patch_sites_) {
            mod_.functions[f].code[i].text = payload;
        }
        std::ostringstream out, audit;
        salus::RunOptions opts{};
        try {
            (void)salus::mir::run(mod_, out, audit, nullptr, opts);
        } catch (const salus::Diagnostic& d) {
            std::cerr << "unexpected runtime diagnostic in Salus fuzzer " << virtual_name_
                      << ": [" << d.code << "] " << d.message << "\n";
            std::abort();
        }
        return 0;
    }

private:
    salus::mir::Module mod_;
    std::string virtual_name_;
    std::vector<std::pair<std::size_t, std::size_t>> patch_sites_;
    std::size_t max_input_bytes_;
};

} // namespace salus::fuzz
