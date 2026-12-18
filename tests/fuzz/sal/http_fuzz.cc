#include "mir_fuzz_common.hpp"

#include <cstddef>
#include <cstdint>

namespace {

const char* kHttpDriver = R"SAL(
module fuzz_sal_http;
import salus.http;

fn main() {
    let raw: str = "__SALUS_FUZZ_INPUT__";
    let _m = http::parse_method(raw);
    let _p = http::parse_path(raw);
    let _cl = http::parse_header(raw, "Content-Length");
    let _te = http::parse_header(raw, "Transfer-Encoding");
    let _ = http::parse_body_framed(raw);
    let _ = http::parse_body_framed_strict(raw);
}
)SAL";

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    static salus::fuzz::CachedSalusFuzzer fuzzer("fuzz_sal_http.sal", kHttpDriver);
    return fuzzer.run(data, size);
}
