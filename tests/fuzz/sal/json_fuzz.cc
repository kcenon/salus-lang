#include "mir_fuzz_common.hpp"

#include <cstddef>
#include <cstdint>

namespace {

const char* kJsonDriver = R"SAL(
module fuzz_sal_json;
import salus.json;

fn main() {
    let raw: str = "__SALUS_FUZZ_INPUT__";
    let _valid = json::is_valid(raw);
    let _has = json::has_path(raw, "a");
    let _s = json::try_get_str(raw, "a");
    let _n = json::try_get_i64(raw, "b");
    let _len = json::array_len(raw, "arr");
    let _esc = json::escape(raw);
}
)SAL";

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    static salus::fuzz::CachedSalusFuzzer fuzzer("fuzz_sal_json.sal", kJsonDriver);
    return fuzzer.run(data, size);
}
