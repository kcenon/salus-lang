/* C ABI SQLite3 WAL + transactional GatewayJournal shim for Salus native binaries.
 *
 * Links against system libsqlite3 (-lsqlite3) and exposes an opaque generational
 * integer handle table guarded by a mutex so Salus code never manipulates raw
 * sqlite3* pointers directly and stale handles cannot alias reused slots.
 * Enforces PRAGMA journal_mode=WAL and PRAGMA synchronous=FULL for CL-29 durability.
 */
#if !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "../../runtime/abi/salus_rt_db.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sqlite3.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define SALUS_MAX_DB_HANDLES SALUS_DB_MAX_HANDLES

typedef struct {
    char* key;
    size_t key_len;
    char* payload;
    size_t payload_len;
} SalusDbPendingItem;

typedef struct {
    sqlite3* db;
    uint32_t gen;
    int closing;
    int active_ops;
    int in_tx;
    pthread_t tx_owner;
    int lock_fd;
    dev_t lock_dev;
    ino_t lock_ino;
    int has_lock;
} SalusDbSlot;

typedef struct {
    char* ret_str;
    int32_t kv_handle;
    char* kv_value;
    size_t kv_value_len;
    int32_t snap_handle;
    SalusDbPendingItem* snap_items;
    int32_t snap_count;
} SalusDbTlsState;

static void clear_tls_kv(SalusDbTlsState* st) {
    if (!st) return;
    free(st->kv_value);
    st->kv_value = NULL;
    st->kv_value_len = 0u;
    st->kv_handle = 0;
}

static void clear_tls_snap(SalusDbTlsState* st) {
    if (!st) return;
    if (st->snap_items) {
        for (int32_t i = 0; i < st->snap_count; ++i) {
            free(st->snap_items[i].key);
            free(st->snap_items[i].payload);
        }
        free(st->snap_items);
        st->snap_items = NULL;
    }
    st->snap_count = 0;
    st->snap_handle = 0;
}

static void db_tls_state_free(void* ptr) {
    SalusDbTlsState* st = (SalusDbTlsState*)ptr;
    if (!st) return;
    free(st->ret_str);
    clear_tls_kv(st);
    clear_tls_snap(st);
    free(st);
}

static SalusDbSlot g_slots[SALUS_MAX_DB_HANDLES];
static pthread_mutex_t g_db_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_db_close_cv = PTHREAD_COND_INITIALIZER;
static pthread_mutex_t g_slot_io_mu[SALUS_MAX_DB_HANDLES];
static pthread_key_t g_db_tls_key;
static pthread_once_t g_db_init_once = PTHREAD_ONCE_INIT;
static int g_db_tls_ready = 0;

static void db_init_once(void) {
    if (pthread_key_create(&g_db_tls_key, db_tls_state_free) == 0) {
        g_db_tls_ready = 1;
    }
    for (int i = 0; i < SALUS_MAX_DB_HANDLES; ++i) {
        (void)pthread_mutex_init(&g_slot_io_mu[i], NULL);
    }
}

static void ensure_db_init(void) {
    (void)pthread_once(&g_db_init_once, db_init_once);
}

static SalusDbTlsState* get_db_tls_state(int create) {
    ensure_db_init();
    if (!g_db_tls_ready) return NULL;
    SalusDbTlsState* st = (SalusDbTlsState*)pthread_getspecific(g_db_tls_key);
    if (!st && create) {
        st = (SalusDbTlsState*)calloc(1u, sizeof(SalusDbTlsState));
        if (!st) return NULL;
        if (pthread_setspecific(g_db_tls_key, st) != 0) {
            free(st);
            return NULL;
        }
    }
    return st;
}

static int is_valid_utf8_no_nul(const unsigned char* s, size_t len) {
    size_t i = 0;
    while (i < len) {
        unsigned char c = s[i];
        if (c == 0x00) return 0;
        if (c < 0x80) {
            i += 1;
            continue;
        }
        if (c < 0xC2 || c > 0xF4) return 0;
        size_t w = (c < 0xE0) ? 2u : ((c < 0xF0) ? 3u : 4u);
        if (i + w > len) return 0;
        for (size_t k = 1; k < w; ++k) {
            if ((s[i + k] & 0xC0u) != 0x80u) return 0;
        }
        unsigned char second = s[i + 1];
        if ((c == 0xE0 && second < 0xA0) || (c == 0xED && second >= 0xA0) ||
            (c == 0xF0 && second < 0x90) || (c == 0xF4 && second >= 0x90)) {
            return 0;
        }
        i += w;
    }
    return 1;
}

static const char* db_copy_thread_local_n(const char* src, size_t len) {
    if (!src || len == 0) return "";
    SalusDbTlsState* st = get_db_tls_state(1);
    if (!st) return "";
    char* copy = (char*)malloc(len + 1u);
    if (!copy) return "";
    memcpy(copy, src, len);
    copy[len] = '\0';
    free(st->ret_str);
    st->ret_str = copy;
    return copy;
}

static void sync_tx_state_locked(SalusDbSlot* slot) {
    if (slot->in_tx && sqlite3_get_autocommit(slot->db) != 0) {
        slot->in_tx = 0;
    }
}

static int tx_allowed_locked(SalusDbSlot* slot) {
    sync_tx_state_locked(slot);
    if (!slot->in_tx) return 1;
    return pthread_equal(slot->tx_owner, pthread_self()) ? 1 : 0;
}

static int ascii_ieq(const char* a, const char* b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a + 32) : *a;
        char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b + 32) : *b;
        if (ca != cb) return 0;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

static int32_t encode_db_handle(int idx, uint32_t gen) {
    return (int32_t)(((gen & 0x7FFFFFu) << 8) | (uint32_t)(idx + 1));
}

static int find_free_slot_locked(void) {
    for (int i = 0; i < SALUS_MAX_DB_HANDLES; ++i) {
        if (g_slots[i].db == NULL && !g_slots[i].closing && g_slots[i].active_ops == 0 && !g_slots[i].has_lock)
            return i;
    }
    return -1;
}

static SalusDbSlot* get_slot_locked(int32_t handle) {
    if (handle < 1) return NULL;
    int idx = (handle & 0xFF) - 1;
    uint32_t gen = ((uint32_t)handle) >> 8;
    if (idx < 0 || idx >= SALUS_MAX_DB_HANDLES || gen == 0) return NULL;
    SalusDbSlot* slot = &g_slots[idx];
    return (slot->db != NULL && !slot->closing && slot->gen == gen) ? slot : NULL;
}

static SalusDbSlot* acquire_db_op(int32_t handle, int* out_idx) {
    ensure_db_init();
    pthread_mutex_lock(&g_db_mu);
    SalusDbSlot* slot = get_slot_locked(handle);
    if (!slot) {
        pthread_mutex_unlock(&g_db_mu);
        return NULL;
    }
    int idx = (handle & 0xFF) - 1;
    slot->active_ops += 1;
    pthread_mutex_unlock(&g_db_mu);
    pthread_mutex_lock(&g_slot_io_mu[idx]);
    *out_idx = idx;
    return slot;
}

static void release_db_op(SalusDbSlot* slot, int idx) {
    pthread_mutex_unlock(&g_slot_io_mu[idx]);
    pthread_mutex_lock(&g_db_mu);
    if (slot->active_ops > 0) {
        slot->active_ops -= 1;
    }
    if (slot->active_ops == 0) {
        pthread_cond_broadcast(&g_db_close_cv);
    }
    pthread_mutex_unlock(&g_db_mu);
}

const char* salus_rt_db_backend_name(void) {
    return "standalone-sqlite3";
}

static void tighten_db_permissions(const char* path) {
    if (!path || strcmp(path, ":memory:") == 0) return;
    (void)chmod(path, 0600);
    size_t plen = strlen(path);
    char* aux = (char*)malloc(plen + 8u);
    if (!aux) return;
    snprintf(aux, plen + 8u, "%s-wal", path);
    (void)chmod(aux, 0600);
    snprintf(aux, plen + 8u, "%s-shm", path);
    (void)chmod(aux, 0600);
    free(aux);
}

static sqlite3* open_wal_sqlite_internal(const char* path, int32_t* out_err) {
    int is_memory = (strcmp(path, ":memory:") == 0);
    if (!is_memory) {
        int pfd = open(path, O_RDWR | O_CREAT, 0600);
        if (pfd >= 0) {
            (void)fchmod(pfd, 0600);
            close(pfd);
        }
    }
    sqlite3* db = NULL;
    if (sqlite3_open(path, &db) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        *out_err = SALUS_DB_ERR_OPEN;
        return NULL;
    }
    sqlite3_busy_timeout(db, 5000);
    sqlite3_stmt* wal_stmt = NULL;
    int wal_ok = 0;
    if (sqlite3_prepare_v2(db, "PRAGMA journal_mode=WAL;", -1, &wal_stmt, NULL) == SQLITE_OK) {
        if (sqlite3_step(wal_stmt) == SQLITE_ROW) {
            const unsigned char* mode = sqlite3_column_text(wal_stmt, 0);
            if (is_memory || (mode && ascii_ieq((const char*)mode, "wal"))) {
                wal_ok = 1;
            }
        }
        sqlite3_finalize(wal_stmt);
    }
    if (!wal_ok) {
        sqlite3_close(db);
        *out_err = SALUS_DB_ERR_SQL;
        return NULL;
    }
    const char* setup_sql =
        "PRAGMA synchronous=FULL;"
        "CREATE TABLE IF NOT EXISTS kv_journal ("
        "  k TEXT PRIMARY KEY NOT NULL,"
        "  v TEXT NOT NULL,"
        "  ts INTEGER NOT NULL"
        ");"
        "CREATE TABLE IF NOT EXISTS workflow_journal ("
        "  idempotency_key TEXT PRIMARY KEY NOT NULL,"
        "  payload TEXT NOT NULL,"
        "  state INTEGER NOT NULL,"
        "  ts INTEGER NOT NULL"
        ");";
    if (sqlite3_exec(db, setup_sql, NULL, NULL, NULL) != SQLITE_OK) {
        sqlite3_close(db);
        *out_err = SALUS_DB_ERR_SQL;
        return NULL;
    }
    tighten_db_permissions(path);
    sqlite3_stmt* sync_stmt = NULL;
    int sync_ok = 0;
    if (sqlite3_prepare_v2(db, "PRAGMA synchronous;", -1, &sync_stmt, NULL) == SQLITE_OK) {
        if (sqlite3_step(sync_stmt) == SQLITE_ROW && sqlite3_column_int(sync_stmt, 0) >= 2) {
            sync_ok = 1;
        }
        sqlite3_finalize(sync_stmt);
    }
    if (!sync_ok) {
        sqlite3_close(db);
        *out_err = SALUS_DB_ERR_SQL;
        return NULL;
    }
    *out_err = SALUS_DB_OK;
    return db;
}

int32_t salus_sqlite_open_wal(const char* path) {
    if (!path || path[0] == '\0') return SALUS_DB_ERR_INVALID;
    int32_t open_err = SALUS_DB_OK;
    sqlite3* db = open_wal_sqlite_internal(path, &open_err);
    if (!db) return open_err;
    ensure_db_init();
    pthread_mutex_lock(&g_db_mu);
    int idx = find_free_slot_locked();
    if (idx < 0) {
        pthread_mutex_unlock(&g_db_mu);
        sqlite3_close(db);
        return SALUS_DB_ERR_FULL;
    }
    uint32_t next_gen = (g_slots[idx].gen + 1u) & 0x7FFFFFu;
    if (next_gen == 0) next_gen = 1u;
    g_slots[idx].db = db;
    g_slots[idx].gen = next_gen;
    g_slots[idx].closing = 0;
    g_slots[idx].active_ops = 0;
    g_slots[idx].in_tx = 0;
    g_slots[idx].lock_fd = -1;
    g_slots[idx].lock_dev = 0;
    g_slots[idx].lock_ino = 0;
    g_slots[idx].has_lock = 0;
    int32_t handle = encode_db_handle(idx, next_gen);
    pthread_mutex_unlock(&g_db_mu);
    return handle;
}

int32_t salus_rt_db_open_wal_exclusive(const char* path) {
    if (!path || path[0] == '\0' || strcmp(path, ":memory:") == 0) return SALUS_DB_ERR_INVALID;
    size_t plen = strlen(path);
    char* lock_path = (char*)malloc(plen + 6u);
    if (!lock_path) return SALUS_DB_ERR_OPEN;
    snprintf(lock_path, plen + 6u, "%s.lock", path);

    ensure_db_init();
    pthread_mutex_lock(&g_db_mu);
    int idx = find_free_slot_locked();
    if (idx < 0) {
        pthread_mutex_unlock(&g_db_mu);
        free(lock_path);
        return SALUS_DB_ERR_FULL;
    }
    /* POSIX fcntl closes any duplicate fd on the same inode and drops the process's lock;
     * always stat and check active slots BEFORE opening lock_path. */
    struct stat st;
    if (stat(lock_path, &st) == 0) {
        for (int i = 0; i < SALUS_MAX_DB_HANDLES; ++i) {
            if (g_slots[i].has_lock && g_slots[i].lock_dev == st.st_dev && g_slots[i].lock_ino == st.st_ino) {
                pthread_mutex_unlock(&g_db_mu);
                free(lock_path);
                return SALUS_DB_ERR_LOCKED;
            }
        }
    }
    int open_flags = O_RDWR | O_CREAT;
#ifdef O_CLOEXEC
    open_flags |= O_CLOEXEC;
#endif
    int lfd = open(lock_path, open_flags, 0600);
    free(lock_path);
    if (lfd < 0) {
        pthread_mutex_unlock(&g_db_mu);
        return SALUS_DB_ERR_OPEN;
    }
#ifndef O_CLOEXEC
    (void)fcntl(lfd, F_SETFD, FD_CLOEXEC);
#endif
    (void)fchmod(lfd, 0600);
    struct stat fst;
    if (fstat(lfd, &fst) != 0) {
        close(lfd);
        pthread_mutex_unlock(&g_db_mu);
        return SALUS_DB_ERR_OPEN;
    }
    struct flock fl;
    memset(&fl, 0, sizeof(fl));
    fl.l_type = F_WRLCK;
    fl.l_whence = SEEK_SET;
    fl.l_start = 0;
    fl.l_len = 0;
    while (fcntl(lfd, F_SETLK, &fl) != 0) {
        if (errno == EINTR) continue;
        int err = (errno == EACCES || errno == EAGAIN) ? SALUS_DB_ERR_LOCKED : SALUS_DB_ERR_OPEN;
        close(lfd);
        pthread_mutex_unlock(&g_db_mu);
        return err;
    }
    g_slots[idx].has_lock = 1;
    g_slots[idx].lock_fd = lfd;
    g_slots[idx].lock_dev = fst.st_dev;
    g_slots[idx].lock_ino = fst.st_ino;
    g_slots[idx].closing = 1;
    pthread_mutex_unlock(&g_db_mu);

    int32_t open_err = SALUS_DB_OK;
    sqlite3* db = open_wal_sqlite_internal(path, &open_err);

    if (!db) {
        close(lfd);
        pthread_mutex_lock(&g_db_mu);
        g_slots[idx].has_lock = 0;
        g_slots[idx].lock_fd = -1;
        g_slots[idx].lock_dev = 0;
        g_slots[idx].lock_ino = 0;
        g_slots[idx].closing = 0;
        pthread_mutex_unlock(&g_db_mu);
        return open_err;
    }
    pthread_mutex_lock(&g_db_mu);
    uint32_t next_gen = (g_slots[idx].gen + 1u) & 0x7FFFFFu;
    if (next_gen == 0) next_gen = 1u;
    g_slots[idx].db = db;
    g_slots[idx].gen = next_gen;
    g_slots[idx].closing = 0;
    g_slots[idx].active_ops = 0;
    g_slots[idx].in_tx = 0;
    int32_t handle = encode_db_handle(idx, next_gen);
    pthread_mutex_unlock(&g_db_mu);
    return handle;
}

int32_t salus_sqlite_put(int32_t handle, const char* key, const char* val, int64_t ts) {
    if (!key || !val) return SALUS_DB_ERR_INVALID;
    int idx = 0;
    SalusDbSlot* slot = acquire_db_op(handle, &idx);
    if (!slot) return SALUS_DB_ERR_NOT_FOUND;
    if (!tx_allowed_locked(slot)) {
        release_db_op(slot, idx);
        return SALUS_DB_ERR_SQL;
    }
    sqlite3_stmt* stmt = NULL;
    const char* sql = "INSERT OR REPLACE INTO kv_journal (k, v, ts) VALUES (?1, ?2, ?3);";
    if (sqlite3_prepare_v2(slot->db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        release_db_op(slot, idx);
        return SALUS_DB_ERR_SQL;
    }
    sqlite3_bind_text(stmt, 1, key, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, val, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 3, ts);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    release_db_op(slot, idx);
    return rc == SQLITE_DONE ? SALUS_DB_OK : SALUS_DB_ERR_SQL;
}

const char* salus_sqlite_get(int32_t handle, const char* key) {
    if (!key) return "";
    int idx = 0;
    SalusDbSlot* slot = acquire_db_op(handle, &idx);
    if (!slot) return "";
    if (!tx_allowed_locked(slot)) {
        release_db_op(slot, idx);
        return "";
    }
    sqlite3_stmt* stmt = NULL;
    const char* sql = "SELECT v FROM kv_journal WHERE k = ?1;";
    if (sqlite3_prepare_v2(slot->db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        release_db_op(slot, idx);
        return "";
    }
    sqlite3_bind_text(stmt, 1, key, -1, SQLITE_TRANSIENT);
    const char* out = "";
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        int col_type = sqlite3_column_type(stmt, 0);
        const unsigned char* raw = (col_type == SQLITE_BLOB)
            ? (const unsigned char*)sqlite3_column_blob(stmt, 0)
            : sqlite3_column_text(stmt, 0);
        int raw_len = sqlite3_column_bytes(stmt, 0);
        if (raw && raw_len > 0 && is_valid_utf8_no_nul(raw, (size_t)raw_len)) {
            out = db_copy_thread_local_n((const char*)raw, (size_t)raw_len);
        }
    }
    sqlite3_finalize(stmt);
    release_db_op(slot, idx);
    return out;
}

int32_t salus_sqlite_count(int32_t handle) {
    int idx = 0;
    SalusDbSlot* slot = acquire_db_op(handle, &idx);
    if (!slot) return SALUS_DB_ERR_NOT_FOUND;
    if (!tx_allowed_locked(slot)) {
        release_db_op(slot, idx);
        return SALUS_DB_ERR_SQL;
    }
    sqlite3_stmt* stmt = NULL;
    const char* sql = "SELECT COUNT(*) FROM kv_journal;";
    if (sqlite3_prepare_v2(slot->db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        release_db_op(slot, idx);
        return SALUS_DB_ERR_SQL;
    }
    int32_t count = SALUS_DB_ERR_SQL;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        count = (int32_t)sqlite3_column_int(stmt, 0);
    }
    sqlite3_finalize(stmt);
    release_db_op(slot, idx);
    return count;
}

int32_t salus_sqlite_close(int32_t handle) {
    ensure_db_init();
    pthread_mutex_lock(&g_db_mu);
    SalusDbSlot* slot = get_slot_locked(handle);
    if (!slot) {
        pthread_mutex_unlock(&g_db_mu);
        return SALUS_DB_ERR_NOT_FOUND;
    }
    slot->closing = 1;
    while (slot->active_ops > 0) {
        pthread_cond_wait(&g_db_close_cv, &g_db_mu);
    }
    sqlite3* db = slot->db;
    int lfd = slot->lock_fd;
    int has_lock = slot->has_lock;
    pthread_mutex_unlock(&g_db_mu);
    SalusDbTlsState* st = get_db_tls_state(0);
    if (st) {
        if (st->kv_handle == handle) clear_tls_kv(st);
        if (st->snap_handle == handle) clear_tls_snap(st);
    }
    int rc = sqlite3_close(db);
    if (has_lock && lfd >= 0) {
        close(lfd);
    }
    pthread_mutex_lock(&g_db_mu);
    slot->db = NULL;
    slot->closing = 0;
    slot->in_tx = 0;
    slot->has_lock = 0;
    slot->lock_fd = -1;
    slot->lock_dev = 0;
    slot->lock_ino = 0;
    pthread_mutex_unlock(&g_db_mu);
    return rc == SQLITE_OK ? SALUS_DB_OK : SALUS_DB_ERR_SQL;
}

const char* salus_sqlite_version(void) {
    return sqlite3_libversion();
}

int32_t salus_rt_db_begin(int32_t handle) {
    int idx = 0;
    SalusDbSlot* slot = acquire_db_op(handle, &idx);
    if (!slot) return SALUS_DB_ERR_NOT_FOUND;
    sync_tx_state_locked(slot);
    if (slot->in_tx) {
        release_db_op(slot, idx);
        return SALUS_DB_ERR_SQL;
    }
    int32_t rc = sqlite3_exec(slot->db, "BEGIN IMMEDIATE;", NULL, NULL, NULL) == SQLITE_OK
        ? SALUS_DB_OK : SALUS_DB_ERR_SQL;
    if (rc == SALUS_DB_OK) {
        slot->in_tx = 1;
        slot->tx_owner = pthread_self();
    }
    release_db_op(slot, idx);
    return rc;
}

int32_t salus_rt_db_commit(int32_t handle) {
    int idx = 0;
    SalusDbSlot* slot = acquire_db_op(handle, &idx);
    if (!slot) return SALUS_DB_ERR_NOT_FOUND;
    if (!tx_allowed_locked(slot)) {
        release_db_op(slot, idx);
        return SALUS_DB_ERR_SQL;
    }
    int32_t rc = sqlite3_exec(slot->db, "COMMIT;", NULL, NULL, NULL) == SQLITE_OK
        ? SALUS_DB_OK : SALUS_DB_ERR_SQL;
    sync_tx_state_locked(slot);
    release_db_op(slot, idx);
    return rc;
}

int32_t salus_rt_db_rollback(int32_t handle) {
    int idx = 0;
    SalusDbSlot* slot = acquire_db_op(handle, &idx);
    if (!slot) return SALUS_DB_ERR_NOT_FOUND;
    if (!tx_allowed_locked(slot)) {
        release_db_op(slot, idx);
        return SALUS_DB_ERR_SQL;
    }
    int32_t rc = sqlite3_exec(slot->db, "ROLLBACK;", NULL, NULL, NULL) == SQLITE_OK
        ? SALUS_DB_OK : SALUS_DB_ERR_SQL;
    sync_tx_state_locked(slot);
    release_db_op(slot, idx);
    return rc;
}

int32_t salus_rt_db_journal_append(
    int32_t handle,
    const char* idempotency_key,
    const char* payload,
    int64_t ts) {
    if (!idempotency_key || idempotency_key[0] == '\0' || !payload) return SALUS_DB_ERR_INVALID;
    int idx = 0;
    SalusDbSlot* slot = acquire_db_op(handle, &idx);
    if (!slot) return SALUS_DB_ERR_NOT_FOUND;
    if (!tx_allowed_locked(slot)) {
        release_db_op(slot, idx);
        return SALUS_DB_ERR_SQL;
    }

    sqlite3_stmt* stmt = NULL;
    const char* sql =
        "INSERT OR IGNORE INTO workflow_journal (idempotency_key, payload, state, ts) "
        "VALUES (?1, ?2, ?3, ?4);";
    if (sqlite3_prepare_v2(slot->db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        release_db_op(slot, idx);
        return SALUS_DB_ERR_SQL;
    }
    sqlite3_bind_text(stmt, 1, idempotency_key, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, payload, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 3, SALUS_JOURNAL_PENDING);
    sqlite3_bind_int64(stmt, 4, ts);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    int32_t out = (rc != SQLITE_DONE) ? SALUS_DB_ERR_SQL : (sqlite3_changes(slot->db) > 0 ? 1 : 0);
    release_db_op(slot, idx);
    return out;
}

int32_t salus_rt_db_journal_mark_done(int32_t handle, const char* idempotency_key) {
    if (!idempotency_key || idempotency_key[0] == '\0') return SALUS_DB_ERR_INVALID;
    int idx = 0;
    SalusDbSlot* slot = acquire_db_op(handle, &idx);
    if (!slot) return SALUS_DB_ERR_NOT_FOUND;
    if (!tx_allowed_locked(slot)) {
        release_db_op(slot, idx);
        return SALUS_DB_ERR_SQL;
    }

    sqlite3_stmt* stmt = NULL;
    const char* sql = "UPDATE workflow_journal SET state = ?1 WHERE idempotency_key = ?2;";
    if (sqlite3_prepare_v2(slot->db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        release_db_op(slot, idx);
        return SALUS_DB_ERR_SQL;
    }
    sqlite3_bind_int(stmt, 1, SALUS_JOURNAL_DONE);
    sqlite3_bind_text(stmt, 2, idempotency_key, -1, SQLITE_TRANSIENT);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    int32_t out = (rc != SQLITE_DONE) ? SALUS_DB_ERR_SQL : (sqlite3_changes(slot->db) > 0 ? SALUS_DB_OK : SALUS_DB_ERR_NOT_FOUND);
    release_db_op(slot, idx);
    return out;
}

int32_t salus_rt_db_journal_state(int32_t handle, const char* idempotency_key) {
    if (!idempotency_key || idempotency_key[0] == '\0') return SALUS_DB_ERR_INVALID;
    int idx = 0;
    SalusDbSlot* slot = acquire_db_op(handle, &idx);
    if (!slot) return SALUS_DB_ERR_NOT_FOUND;
    if (!tx_allowed_locked(slot)) {
        release_db_op(slot, idx);
        return SALUS_DB_ERR_SQL;
    }

    sqlite3_stmt* stmt = NULL;
    const char* sql = "SELECT state FROM workflow_journal WHERE idempotency_key = ?1;";
    if (sqlite3_prepare_v2(slot->db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        release_db_op(slot, idx);
        return SALUS_DB_ERR_SQL;
    }
    sqlite3_bind_text(stmt, 1, idempotency_key, -1, SQLITE_TRANSIENT);
    int32_t result = SALUS_JOURNAL_MISSING;
    if (sqlite3_step(stmt) == SQLITE_ROW && sqlite3_column_type(stmt, 0) == SQLITE_INTEGER) {
        sqlite3_int64 st_val = sqlite3_column_int64(stmt, 0);
        if (st_val == (sqlite3_int64)SALUS_JOURNAL_DONE) {
            result = SALUS_JOURNAL_DONE;
        } else if (st_val == (sqlite3_int64)SALUS_JOURNAL_PENDING) {
            result = SALUS_JOURNAL_PENDING;
        }
    }
    sqlite3_finalize(stmt);
    release_db_op(slot, idx);
    return result;
}

static int32_t count_journal_by_state(int32_t handle, int32_t state) {
    int idx = 0;
    SalusDbSlot* slot = acquire_db_op(handle, &idx);
    if (!slot) return SALUS_DB_ERR_NOT_FOUND;
    if (!tx_allowed_locked(slot)) {
        release_db_op(slot, idx);
        return SALUS_DB_ERR_SQL;
    }
    sqlite3_stmt* stmt = NULL;
    const char* sql = "SELECT COUNT(*) FROM workflow_journal WHERE typeof(state) = 'integer' AND state = ?1;";
    if (sqlite3_prepare_v2(slot->db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        release_db_op(slot, idx);
        return SALUS_DB_ERR_SQL;
    }
    sqlite3_bind_int(stmt, 1, state);
    int32_t count = SALUS_DB_ERR_SQL;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        count = (int32_t)sqlite3_column_int(stmt, 0);
    }
    sqlite3_finalize(stmt);
    release_db_op(slot, idx);
    return count;
}

int32_t salus_rt_db_journal_pending_count(int32_t handle) {
    return count_journal_by_state(handle, SALUS_JOURNAL_PENDING);
}

int32_t salus_rt_db_journal_done_count(int32_t handle) {
    return count_journal_by_state(handle, SALUS_JOURNAL_DONE);
}

static char* dup_raw_cstr(const unsigned char* raw, size_t len) {
    char* p = (char*)malloc(len + 1u);
    if (!p) return NULL;
    if (len > 0u && raw) memcpy(p, raw, len);
    p[len] = '\0';
    return p;
}

int32_t salus_rt_db_kv_fetch(int32_t handle, const char* key) {
    SalusDbTlsState* st = get_db_tls_state(1);
    if (st) clear_tls_kv(st);
    if (!key) return SALUS_DB_ERR_INVALID;
    if (!st) return SALUS_DB_ERR_FULL;
    int idx = 0;
    SalusDbSlot* slot = acquire_db_op(handle, &idx);
    if (!slot) return SALUS_DB_ERR_INVALID;
    if (!tx_allowed_locked(slot)) {
        release_db_op(slot, idx);
        return SALUS_DB_ERR_SQL;
    }
    sqlite3_stmt* stmt = NULL;
    const char* sql = "SELECT v FROM kv_journal WHERE k = ?1;";
    if (sqlite3_prepare_v2(slot->db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        release_db_op(slot, idx);
        return SALUS_DB_ERR_SQL;
    }
    sqlite3_bind_text(stmt, 1, key, -1, SQLITE_TRANSIENT);
    int step_rc = sqlite3_step(stmt);
    int32_t status = SALUS_DB_ERR_SQL;
    if (step_rc == SQLITE_DONE) {
        status = SALUS_DB_ERR_NOT_FOUND;
    } else if (step_rc == SQLITE_ROW) {
        int col_type = sqlite3_column_type(stmt, 0);
        const unsigned char* raw = (col_type == SQLITE_BLOB)
            ? (const unsigned char*)sqlite3_column_blob(stmt, 0)
            : sqlite3_column_text(stmt, 0);
        int raw_len = sqlite3_column_bytes(stmt, 0);
        if (raw_len < 0) raw_len = 0;
        if (raw_len > 0 && (!raw || !is_valid_utf8_no_nul(raw, (size_t)raw_len))) {
            status = SALUS_DB_ERR_NUL;
        } else {
            char* copy = dup_raw_cstr(raw, (size_t)raw_len);
            if (!copy) {
                status = SALUS_DB_ERR_FULL;
            } else {
                st->kv_value = copy;
                st->kv_value_len = (size_t)raw_len;
                st->kv_handle = handle;
                status = SALUS_DB_OK;
            }
        }
    }
    sqlite3_finalize(stmt);
    release_db_op(slot, idx);
    return status;
}

const char* salus_rt_db_kv_last_value(int32_t handle) {
    SalusDbTlsState* st = get_db_tls_state(0);
    if (!st || st->kv_handle != handle || !st->kv_value || st->kv_value_len == 0u) {
        return "";
    }
    return st->kv_value;
}

int32_t salus_rt_db_journal_snapshot_pending(int32_t handle) {
    SalusDbTlsState* st = get_db_tls_state(1);
    if (st) clear_tls_snap(st);
    if (!st) return SALUS_DB_ERR_FULL;
    int idx = 0;
    SalusDbSlot* slot = acquire_db_op(handle, &idx);
    if (!slot) return SALUS_DB_ERR_INVALID;
    if (!tx_allowed_locked(slot)) {
        release_db_op(slot, idx);
        return SALUS_DB_ERR_SQL;
    }
    sqlite3_stmt* stmt = NULL;
    const char* sql =
        "SELECT idempotency_key, payload FROM workflow_journal "
        "WHERE typeof(state) = 'integer' AND state = 1 "
        "ORDER BY ts ASC, idempotency_key ASC LIMIT 65537;";
    if (sqlite3_prepare_v2(slot->db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        release_db_op(slot, idx);
        return SALUS_DB_ERR_SQL;
    }
    int32_t cap = 16;
    int32_t count = 0;
    SalusDbPendingItem* items = (SalusDbPendingItem*)calloc((size_t)cap, sizeof(SalusDbPendingItem));
    if (!items) {
        sqlite3_finalize(stmt);
        release_db_op(slot, idx);
        return SALUS_DB_ERR_FULL;
    }
    int32_t err = SALUS_DB_OK;
    int step_rc;
    while ((step_rc = sqlite3_step(stmt)) == SQLITE_ROW) {
        if (count >= SALUS_DB_MAX_PENDING_SNAPSHOT) {
            err = SALUS_DB_ERR_FULL;
            break;
        }
        int k_type = sqlite3_column_type(stmt, 0);
        int p_type = sqlite3_column_type(stmt, 1);
        const unsigned char* kraw = (k_type == SQLITE_BLOB)
            ? (const unsigned char*)sqlite3_column_blob(stmt, 0)
            : sqlite3_column_text(stmt, 0);
        int klen = sqlite3_column_bytes(stmt, 0);
        const unsigned char* praw = (p_type == SQLITE_BLOB)
            ? (const unsigned char*)sqlite3_column_blob(stmt, 1)
            : sqlite3_column_text(stmt, 1);
        int plen = sqlite3_column_bytes(stmt, 1);
        if (klen < 0) klen = 0;
        if (plen < 0) plen = 0;
        if ((klen > 0 && (!kraw || !is_valid_utf8_no_nul(kraw, (size_t)klen))) ||
            (plen > 0 && (!praw || !is_valid_utf8_no_nul(praw, (size_t)plen)))) {
            err = SALUS_DB_ERR_NUL;
            break;
        }
        if (count == cap) {
            int32_t next_cap = (cap <= SALUS_DB_MAX_PENDING_SNAPSHOT / 2) ? (cap * 2) : SALUS_DB_MAX_PENDING_SNAPSHOT;
            SalusDbPendingItem* grown = (SalusDbPendingItem*)realloc(items, (size_t)next_cap * sizeof(SalusDbPendingItem));
            if (!grown) {
                err = SALUS_DB_ERR_FULL;
                break;
            }
            items = grown;
            cap = next_cap;
        }
        char* kcopy = dup_raw_cstr(kraw, (size_t)klen);
        char* pcopy = dup_raw_cstr(praw, (size_t)plen);
        if (!kcopy || !pcopy) {
            free(kcopy);
            free(pcopy);
            err = SALUS_DB_ERR_FULL;
            break;
        }
        items[count].key = kcopy;
        items[count].key_len = (size_t)klen;
        items[count].payload = pcopy;
        items[count].payload_len = (size_t)plen;
        count += 1;
    }
    if (err == SALUS_DB_OK && step_rc != SQLITE_DONE) {
        err = SALUS_DB_ERR_SQL;
    }
    sqlite3_finalize(stmt);
    release_db_op(slot, idx);
    if (err != SALUS_DB_OK) {
        for (int32_t i = 0; i < count; ++i) {
            free(items[i].key);
            free(items[i].payload);
        }
        free(items);
        return err;
    }
    st->snap_items = items;
    st->snap_count = count;
    st->snap_handle = handle;
    return count;
}

const char* salus_rt_db_journal_snapshot_key(int32_t handle, int32_t index) {
    SalusDbTlsState* st = get_db_tls_state(0);
    if (!st || st->snap_handle != handle || index < 0 || index >= st->snap_count || !st->snap_items) {
        return "";
    }
    SalusDbPendingItem* it = &st->snap_items[index];
    return (it->key && it->key_len > 0u) ? it->key : "";
}

const char* salus_rt_db_journal_snapshot_payload(int32_t handle, int32_t index) {
    SalusDbTlsState* st = get_db_tls_state(0);
    if (!st || st->snap_handle != handle || index < 0 || index >= st->snap_count || !st->snap_items) {
        return "";
    }
    SalusDbPendingItem* it = &st->snap_items[index];
    return (it->payload && it->payload_len > 0u) ? it->payload : "";
}
