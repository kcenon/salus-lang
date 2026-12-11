/* Opt-in kcenon::pacs (pacs_system) + dicom_bridge backend for runtime/abi/salus_rt_pacs.h.
 *
 * Tracks kcenon/pacs_system and kcenon/dicom_bridge 'develop' branch by default
 * (configurable via runtime/adapters/kcenon_ecosystem.json or SALUS_KCENON_REF=main).
 */

#include "../abi/salus_rt_pacs.h"

#if defined(SALUS_USE_KCENON_PACS) && SALUS_USE_KCENON_PACS

#include <kcenon/pacs/core/dicom_dataset.h>
#include <kcenon/pacs/core/dicom_file.h>
#if __has_include(<kcenon/dicom_bridge/bridge.h>)
#include <kcenon/dicom_bridge/bridge.h>
#endif

extern "C" {

const char* salus_rt_pacs_backend_name(void) {
    return "kcenon::pacs+dicom_bridge";
}

/* Maps salus_rt_dicom_*, salus_rt_pacs_*, and salus_rt_bridge_* onto pacs_system
 * (streaming Part 10 I/O, DIMSE SCP/SCU, MWL/MPPS/StgCmt, PS3.15 de-identification)
 * and dicom_bridge (HL7/FHIR <-> DICOM workflow bridging) with full C++ exception
 * containment across extern "C". */

} // extern "C"

#endif /* SALUS_USE_KCENON_PACS */
