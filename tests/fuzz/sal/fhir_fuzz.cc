#include "mir_fuzz_common.hpp"

#include <cstddef>
#include <cstdint>

namespace {

const char* kFhirDriver = R"SAL(
module fuzz_sal_fhir;
import salus.fhir;

fn main() {
    let raw: str = "__SALUS_FUZZ_INPUT__";
    let _mod_ext = fhir::has_modifier_extension(raw);
    let _ = fhir::parse_resource_type(raw);
    let _ = fhir::parse_patient(raw);
    let _ = fhir::parse_observation_status(raw);
    let _vid = fhir::validate_fhir_id(raw);
    let _vdt = fhir::validate_fhir_date(raw);
}
)SAL";

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    static salus::fuzz::CachedSalusFuzzer fuzzer("fuzz_sal_fhir.sal", kFhirDriver);
    return fuzzer.run(data, size);
}
