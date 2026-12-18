#include "mir_fuzz_common.hpp"

#include <cstddef>
#include <cstdint>

namespace {

const char* kHl7Driver = R"SAL(
module fuzz_sal_hl7;
import salus.hl7;

fn main() {
    let raw: str = "__SALUS_FUZZ_INPUT__";
    let _ = hl7::escape_text(raw);
    let _unesc = hl7::unescape_text(raw);
    match hl7::parse(raw) {
        Ok(msg) => {
            let _ = hl7::build_ack_at(&msg, "AA", "OK", "GW", "FAC", "20261218120000");
        },
        Err(_) => {},
    }
}
)SAL";

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    static salus::fuzz::CachedSalusFuzzer fuzzer("fuzz_sal_hl7.sal", kHl7Driver);
    return fuzzer.run(data, size);
}
