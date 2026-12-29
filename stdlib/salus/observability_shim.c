/* Standalone C99 separated audit, operational log, and metrics implementation
 * of runtime/abi/salus_rt_observability.h (CL-04, CL-10).
 *
 * Unity entry point combining the modular translation units so existing single-file
 * compiler, fuzzer, sanitizer, and SBOM build invocations continue unchanged.
 */

#ifndef SALUS_OBS_UNITY_BUILD
#define SALUS_OBS_UNITY_BUILD 1
#endif

#include "obs_audit_chain.c"
#include "obs_redaction_rules.c"
#include "obs_redaction.c"
#include "obs_metrics_log.c"
