#include "mir_fuzz_common.hpp"

#include <cstddef>
#include <cstdint>

namespace {

const char* kFramingDriver = R"SAL(
module fuzz_sal_framing;
import salus.framing;

fn main() {
    let raw: str = "__SALUS_FUZZ_INPUT__";
    let _ = framing::mllp_unwrap_str(raw);
    match framing::mllp_wrap_str(raw) {
        Ok(wrapped) => {
            match framing::mllp_unwrap_str(wrapped) {
                Ok(roundtrip) => assert(roundtrip == raw),
                Err(_) => assert(false),
            }
        },
        Err(_) => {},
    }
}
)SAL";

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    static salus::fuzz::CachedSalusFuzzer fuzzer("fuzz_sal_framing.sal", kFramingDriver);
    return fuzzer.run(data, size);
}
