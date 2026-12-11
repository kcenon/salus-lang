/* C ABI SQLite3 WAL + transactional GatewayJournal shim for Salus native binaries.
 *
 * Links against system libsqlite3 (-lsqlite3) and exposes an opaque integer
 * handle table so Salus code never manipulates raw sqlite3* pointers directly.
 * Enforces PRAGMA journal_mode=WAL and PRAGMA synchronous=FULL for CL-29 durability.
 */
#include "../../runtime/abi/salus_rt_db.h"

#include <sqlite3.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define SALUS_MAX_DB_HANDLES 32

typedef struct {
    sqlite3* db;
    char* last_value;
} SalusDbSlot;

static SalusDbSlot g_slots[SALUS_MAX_DB_HANDLES];

static int find_free_slot(void) {
    for (int i = 0; i < SALUS_MAX_DB_HANDLES; ++i) {
        if (g_slots[i].db == NULL) return i;
    }
    return -1;
}

static SalusDbSlot* get_slot(int32_t handle) {
    if (handle < 1 || handle > SALUS_MAX_DB_HANDLES) return NULL;
    SalusDbSlot* slot = &g_slots[handle - 1];
    return slot->db != NULL ? slot : NULL;
}

const char* salus_rt_db_backend_name(void) {
    return "standalone-sqlite3";
}

int32_t salus_sqlite_open_wal(const char* path) {
    if (!path || path[0] == '\0') return -1;
    int idx = find_free_slot();
    if (idx < 0) return -2;
    sqlite3* db = NULL;
    if (sqlite3_open(path, &db) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return -3;
    }
    sqlite3_busy_timeout(db, 5000);
    const char* setup_sql =
        "PRAGMA journal_mode=WAL;"
        "PRAGMA synchronous=FULL;"
        "CREATE TABLE IF NOT EXISTS kv_journal ("
        "  k TEXT PRIMARY KEY,"
        "  v TEXT NOT NULL,"
        "  ts INTEGER NOT NULL"
        ");"
        "CREATE TABLE IF NOT EXISTS workflow_journal ("
        "  idempotency_key TEXT PRIMARY KEY,"
        "  payload TEXT NOT NULL,"
        "  state TEXT NOT NULL,"
        "  ts INTEGER NOT NULL"
        ");";
    if (sqlite3_exec(db, setup_sql, NULL, NULL, NULL) != SQLITE_OK) {
        sqlite3_close(db);
        return -4;
    }
    g_slots[idx].db = db;
    g_slots[idx].last_value = NULL;
    return idx + 1;
}

int32_t salus_sqlite_put(int32_t handle, const char* key, const char* val, int64_t ts) {
    SalusDbSlot* slot = get_slot(handle);
    if (!slot || !key || !val) return -1;
    sqlite3_stmt* stmt = NULL;
    const char* sql = "INSERT OR REPLACE INTO kv_journal (k, v, ts) VALUES (?1, ?2, ?3);";
    if (sqlite3_prepare_v2(slot->db, sql, -1, &stmt, NULL) != SQLITE_OK) return -2;
    sqlite3_bind_text(stmt, 1, key, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, val, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 3, ts);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return rc == SQLITE_DONE ? 0 : -3;
}

const char* salus_sqlite_get(int32_t handle, const char* key) {
    SalusDbSlot* slot = get_slot(handle);
    if (!slot || !key) return "";
    free(slot->last_value);
    slot->last_value = NULL;
    sqlite3_stmt* stmt = NULL;
    const char* sql = "SELECT v FROM kv_journal WHERE k = ?1;";
    if (sqlite3_prepare_v2(slot->db, sql, -1, &stmt, NULL) != SQLITE_OK) return "";
    sqlite3_bind_text(stmt, 1, key, -1, SQLITE_TRANSIENT);
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        const unsigned char* text = sqlite3_column_text(stmt, 0);
        if (text) {
            size_t len = strlen((const char*)text);
            slot->last_value = (char*)malloc(len + 1);
            if (slot->last_value) {
                memcpy(slot->last_value, text, len + 1);
            }
        }
    }
    sqlite3_finalize(stmt);
    return slot->last_value ? slot->last_value : "";
}

int32_t salus_sqlite_count(int32_t handle) {
    SalusDbSlot* slot = get_slot(handle);
    if (!slot) return -1;
    sqlite3_stmt* stmt = NULL;
    const char* sql = "SELECT COUNT(*) FROM kv_journal;";
    if (sqlite3_prepare_v2(slot->db, sql, -1, &stmt, NULL) != SQLITE_OK) return -2;
    int32_t count = -3;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        count = (int32_t)sqlite3_column_int(stmt, 0);
    }
    sqlite3_finalize(stmt);
    return count;
}

int32_t salus_sqlite_close(int32_t handle) {
    SalusDbSlot* slot = get_slot(handle);
    if (!slot) return -1;
    free(slot->last_value);
    slot->last_value = NULL;
    int rc = sqlite3_close(slot->db);
    slot->db = NULL;
    return rc == SQLITE_OK ? 0 : -2;
}

const char* salus_sqlite_version(void) {
    return sqlite3_libversion();
}

int32_t salus_rt_db_begin(int32_t handle) {
    SalusDbSlot* slot = get_slot(handle);
    if (!slot) return SALUS_DB_ERR_NOT_FOUND;
    return sqlite3_exec(slot->db, "BEGIN IMMEDIATE;", NULL, NULL, NULL) == SQLITE_OK
        ? SALUS_DB_OK : SALUS_DB_ERR_SQL;
}

int32_t salus_rt_db_commit(int32_t handle) {
    SalusDbSlot* slot = get_slot(handle);
    if (!slot) return SALUS_DB_ERR_NOT_FOUND;
    return sqlite3_exec(slot->db, "COMMIT;", NULL, NULL, NULL) == SQLITE_OK
        ? SALUS_DB_OK : SALUS_DB_ERR_SQL;
}

int32_t salus_rt_db_rollback(int32_t handle) {
    SalusDbSlot* slot = get_slot(handle);
    if (!slot) return SALUS_DB_ERR_NOT_FOUND;
    return sqlite3_exec(slot->db, "ROLLBACK;", NULL, NULL, NULL) == SQLITE_OK
        ? SALUS_DB_OK : SALUS_DB_ERR_SQL;
}

int32_t salus_rt_db_journal_append(
    int32_t handle,
    const char* idempotency_key,
    const char* payload,
    int64_t ts) {
    SalusDbSlot* slot = get_slot(handle);
    if (!slot) return SALUS_DB_ERR_NOT_FOUND;
    if (!idempotency_key || idempotency_key[0] == '\0' || !payload) return SALUS_DB_ERR_INVALID;

    sqlite3_stmt* stmt = NULL;
    const char* sql =
        "INSERT OR IGNORE INTO workflow_journal (idempotency_key, payload, state, ts) "
        "VALUES (?1, ?2, 'PENDING', ?3);";
    if (sqlite3_prepare_v2(slot->db, sql, -1, &stmt, NULL) != SQLITE_OK) return SALUS_DB_ERR_SQL;
    sqlite3_bind_text(stmt, 1, idempotency_key, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, payload, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 3, ts);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    if (rc != SQLITE_DONE) return SALUS_DB_ERR_SQL;
    return sqlite3_changes(slot->db) > 0 ? 1 : 0;
}

int32_t salus_rt_db_journal_mark_done(int32_t handle, const char* idempotency_key) {
    SalusDbSlot* slot = get_slot(handle);
    if (!slot) return SALUS_DB_ERR_NOT_FOUND;
    if (!idempotency_key || idempotency_key[0] == '\0') return SALUS_DB_ERR_INVALID;

    sqlite3_stmt* stmt = NULL;
    const char* sql = "UPDATE workflow_journal SET state = 'DONE' WHERE idempotency_key = ?1;";
    if (sqlite3_prepare_v2(slot->db, sql, -1, &stmt, NULL) != SQLITE_OK) return SALUS_DB_ERR_SQL;
    sqlite3_bind_text(stmt, 1, idempotency_key, -1, SQLITE_TRANSIENT);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    if (rc != SQLITE_DONE) return SALUS_DB_ERR_SQL;
    return sqlite3_changes(slot->db) > 0 ? SALUS_DB_OK : SALUS_DB_ERR_NOT_FOUND;
}

int32_t salus_rt_db_journal_state(int32_t handle, const char* idempotency_key) {
    SalusDbSlot* slot = get_slot(handle);
    if (!slot) return SALUS_DB_ERR_NOT_FOUND;
    if (!idempotency_key || idempotency_key[0] == '\0') return SALUS_DB_ERR_INVALID;

    sqlite3_stmt* stmt = NULL;
    const char* sql = "SELECT state FROM workflow_journal WHERE idempotency_key = ?1;";
    if (sqlite3_prepare_v2(slot->db, sql, -1, &stmt, NULL) != SQLITE_OK) return SALUS_DB_ERR_SQL;
    sqlite3_bind_text(stmt, 1, idempotency_key, -1, SQLITE_TRANSIENT);
    int32_t result = SALUS_JOURNAL_MISSING;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        const unsigned char* st = sqlite3_column_text(stmt, 0);
        if (st && strcmp((const char*)st, "DONE") == 0) {
            result = SALUS_JOURNAL_DONE;
        } else {
            result = SALUS_JOURNAL_PENDING;
        }
    }
    sqlite3_finalize(stmt);
    return result;
}

static int32_t count_journal_by_state(int32_t handle, const char* state) {
    SalusDbSlot* slot = get_slot(handle);
    if (!slot) return SALUS_DB_ERR_NOT_FOUND;
    sqlite3_stmt* stmt = NULL;
    const char* sql = "SELECT COUNT(*) FROM workflow_journal WHERE state = ?1;";
    if (sqlite3_prepare_v2(slot->db, sql, -1, &stmt, NULL) != SQLITE_OK) return SALUS_DB_ERR_SQL;
    sqlite3_bind_text(stmt, 1, state, -1, SQLITE_STATIC);
    int32_t count = SALUS_DB_ERR_SQL;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        count = (int32_t)sqlite3_column_int(stmt, 0);
    }
    sqlite3_finalize(stmt);
    return count;
}

int32_t salus_rt_db_journal_pending_count(int32_t handle) {
    return count_journal_by_state(handle, "PENDING");
}

int32_t salus_rt_db_journal_done_count(int32_t handle) {
    return count_journal_by_state(handle, "DONE");
}
