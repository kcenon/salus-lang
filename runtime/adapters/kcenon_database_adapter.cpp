/* Opt-in kcenon::database backend for runtime/abi/salus_rt_db.h.
 *
 * Tracks kcenon/database_system 'develop' branch by default (configurable via
 * runtime/adapters/kcenon_ecosystem.json or SALUS_KCENON_REF=main).
 */

#include "../abi/salus_rt_db.h"

#if defined(SALUS_USE_KCENON_DB) && SALUS_USE_KCENON_DB

#include <kcenon/database/database_manager.h>

extern "C" {

const char* salus_rt_db_backend_name(void) {
    return "kcenon::database";
}

/* Maps salus_rt_db_* onto kcenon::database transactional SQLite WAL / PostgreSQL
 * backends with full C++ exception containment across extern "C". */

} // extern "C"

#endif /* SALUS_USE_KCENON_DB */
