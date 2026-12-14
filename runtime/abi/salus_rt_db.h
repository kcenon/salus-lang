#ifndef SALUS_RT_DB_H
#define SALUS_RT_DB_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Flat status codes for Salus durable transactional storage C ABI (CL-29). */
enum salus_db_status {
    SALUS_DB_OK = 0,
    SALUS_DB_ERR_INVALID = -1,
    SALUS_DB_ERR_FULL = -2,
    SALUS_DB_ERR_OPEN = -3,
    SALUS_DB_ERR_SQL = -4,
    SALUS_DB_ERR_NOT_FOUND = -5,
    SALUS_DB_ERR_NUL = -7
};

/* Cross-backend contract limit enforced identically by standalone C99 and kcenon::database. */
#define SALUS_DB_MAX_HANDLES 64

/* GatewayJournal entry states. */
enum salus_journal_state {
    SALUS_JOURNAL_MISSING = 0,
    SALUS_JOURNAL_PENDING = 1,
    SALUS_JOURNAL_DONE = 2
};

/* Returns active database backend name ("standalone-sqlite3" or "kcenon::database").
 * Note: string-returning getters such as salus_sqlite_get validate UTF-8 without embedded
 * NUL bytes and return "" fail-closed on missing, binary, or non-UTF-8 rows. */
const char* salus_rt_db_backend_name(void);

/* Explicit transaction control on an open WAL handle. */
int32_t salus_rt_db_begin(int32_t handle);
int32_t salus_rt_db_commit(int32_t handle);
int32_t salus_rt_db_rollback(int32_t handle);

/* Idempotent workflow journal operations (CL-29 crash recovery without duplicate effects).
 * salus_rt_db_journal_append returns 1 if newly inserted, 0 if idempotency_key already exists,
 * or a negative salus_db_status error code. */
int32_t salus_rt_db_journal_append(
    int32_t handle,
    const char* idempotency_key,
    const char* payload,
    int64_t ts);

int32_t salus_rt_db_journal_mark_done(int32_t handle, const char* idempotency_key);
int32_t salus_rt_db_journal_state(int32_t handle, const char* idempotency_key);
int32_t salus_rt_db_journal_pending_count(int32_t handle);
int32_t salus_rt_db_journal_done_count(int32_t handle);

#ifdef __cplusplus
}
#endif

#endif /* SALUS_RT_DB_H */
