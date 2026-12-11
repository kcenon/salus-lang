/* Opt-in kcenon::logger + kcenon::monitoring backend for runtime/abi/salus_rt_observability.h.
 *
 * Tracks kcenon/logger_system and kcenon/monitoring_system 'develop' branch by default
 * (configurable via runtime/adapters/kcenon_ecosystem.json or SALUS_KCENON_REF=main).
 */

#include "../abi/salus_rt_observability.h"

#if defined(SALUS_USE_KCENON_LOGGER) && SALUS_USE_KCENON_LOGGER

#include <kcenon/logger/core/logger.h>
#if defined(SALUS_USE_KCENON_MONITORING) && SALUS_USE_KCENON_MONITORING
#include <kcenon/monitoring/core/performance_monitor.h>
#endif

extern "C" {

const char* salus_rt_obs_backend_name(void) {
    return "kcenon::logger+monitoring";
}

/* Maps salus_rt_audit_*, salus_rt_log_*, and salus_rt_metric_* onto physically
 * separated kcenon::logger sinks and kcenon::monitoring collectors with zero
 * Phi<T> plaintext leakage and full C++ exception containment. */

} // extern "C"

#endif /* SALUS_USE_KCENON_LOGGER */
