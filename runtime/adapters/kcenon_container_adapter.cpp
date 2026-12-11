/* Opt-in kcenon::container backend for runtime/abi/salus_rt_bytes.h.
 *
 * Tracks kcenon/container_system 'develop' branch by default (configurable via
 * runtime/adapters/kcenon_ecosystem.json or SALUS_KCENON_REF=main).
 */

#include "../abi/salus_rt_bytes.h"

#if defined(SALUS_USE_KCENON_CONTAINER) && SALUS_USE_KCENON_CONTAINER

#include <kcenon/container/container.h>

extern "C" {

const char* salus_rt_bytes_backend_name(void) {
    return "kcenon::container";
}

/* Maps salus_rt_bytes_* onto kcenon::container::value_container zero-copy views
 * and bounded framing serializers with full C++ exception containment. */

} // extern "C"

#endif /* SALUS_USE_KCENON_CONTAINER */
