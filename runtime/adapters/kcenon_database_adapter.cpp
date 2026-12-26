/* Opt-in kcenon::database (database_system) backend for runtime/abi/salus_rt_db.h
 * and stdlib/salus/db.sal.
 *
 * Tracks kcenon/database_system 'main' branch by default (configurable via
 * runtime/adapters/kcenon_ecosystem.json or SALUS_KCENON_REF).
 *
 * Implements durable WAL transactional storage and idempotent workflow_journal
 * crash recovery (CL-29) on top of kcenon::database::backends::sqlite_backend
 * with full C++ exception containment across extern "C".
 */

#include "../abi/salus_rt_db.h"
#include "kcenon_handle_registry.hpp"

#if defined(SALUS_USE_KCENON_DB) && SALUS_USE_KCENON_DB

#include <kcenon/database/backends/sqlite_backend.h>

#include <cstdint>
#include <cstring>
#include <iomanip>
#include <locale>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#if defined(__unix__) || defined(__APPLE__)
#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#endif

namespace {

constexpr std::size_t kMaxDbSlots = SALUS_DB_MAX_HANDLES;

struct PendingJournalItem {
    std::string key;
    std::string payload;
};

struct DbSlot {
    std::mutex mu;
    std::unique_ptr<kcenon::database::backends::sqlite_backend> backend;
    bool in_tx = false;
    std::thread::id tx_owner{};
#if defined(__unix__) || defined(__APPLE__)
    int lock_fd = -1;
    dev_t lock_dev = 0;
    ino_t lock_ino = 0;
    bool has_lock = false;
#endif

    ~DbSlot() {
        if (backend) {
            (void)backend->shutdown();
        }
#if defined(__unix__) || defined(__APPLE__)
        if (has_lock && lock_fd >= 0) {
            ::close(lock_fd);
            lock_fd = -1;
            has_lock = false;
        }
#endif
    }
};

struct DbTlsState {
    int32_t kv_handle = 0;
    std::string kv_value;
    int32_t snap_handle = 0;
    std::vector<PendingJournalItem> snap_items;

    void clear_kv() noexcept {
        kv_handle = 0;
        kv_value.clear();
    }

    void clear_snap() noexcept {
        snap_handle = 0;
        snap_items.clear();
    }
};

DbTlsState& db_tls_state() noexcept {
    static thread_local DbTlsState st;
    return st;
}

void sync_tx_state_locked(DbSlot& slot) noexcept {
    if (slot.in_tx && slot.backend && !slot.backend->in_transaction()) {
        slot.in_tx = false;
    }
}

bool tx_allowed_locked(DbSlot& slot) noexcept {
    sync_tx_state_locked(slot);
    return !slot.in_tx || slot.tx_owner == std::this_thread::get_id();
}

bool ascii_ieq(const std::string& a, const char* b) noexcept {
    if (!b) return false;
    const std::size_t blen = std::strlen(b);
    if (a.size() != blen) return false;
    for (std::size_t i = 0; i < blen; ++i) {
        char ca = a[i];
        char cb = b[i];
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca + 32);
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb + 32);
        if (ca != cb) return false;
    }
    return true;
}

void tighten_db_permissions(const char* path) noexcept {
#if defined(__unix__) || defined(__APPLE__)
    if (!path || std::strcmp(path, ":memory:") == 0) return;
    (void)::chmod(path, 0600);
    const std::string base(path);
    (void)::chmod((base + "-wal").c_str(), 0600);
    (void)::chmod((base + "-shm").c_str(), 0600);
#else
    (void)path;
#endif
}

struct DbRegistry {
    struct Inner {
        std::mutex mu;
        salus::kcenon_rt::GenSlotTable<std::shared_ptr<DbSlot>, kMaxDbSlots> table;
#if defined(__unix__) || defined(__APPLE__)
        std::vector<std::pair<dev_t, ino_t>> held_locks;
#endif

        ~Inner() {
            std::array<std::shared_ptr<DbSlot>, kMaxDbSlots> remaining{};
            {
                std::lock_guard<std::mutex> lock(mu);
                remaining = table.drain_locked();
#if defined(__unix__) || defined(__APPLE__)
                held_locks.clear();
#endif
            }
            remaining.fill({});
        }
    };
    union Storage {
        Inner inner;
        Storage() : inner() {}
        ~Storage() {}
        Storage(const Storage&) = delete;
        Storage& operator=(const Storage&) = delete;
    } storage;

    std::mutex& mu = storage.inner.mu;
    salus::kcenon_rt::GenSlotTable<std::shared_ptr<DbSlot>, kMaxDbSlots>& table = storage.inner.table;
#if defined(__unix__) || defined(__APPLE__)
    std::vector<std::pair<dev_t, ino_t>>& held_locks = storage.inner.held_locks;
#endif

    ~DbRegistry();
};

std::atomic<bool> g_db_registry_destroyed{false};

DbRegistry::~DbRegistry() {
    const bool quiesced = salus::rt::exit_quiesce_registry().quiesce_all_pools();
    if (g_db_registry_destroyed.exchange(true, std::memory_order_acq_rel)) return;
    if (!quiesced) return;
    storage.inner.~Inner();
}

DbRegistry& registry() noexcept {
    static DbRegistry state;
    return state;
}

std::shared_ptr<DbSlot> lookup_slot(int32_t handle) noexcept {
    if (g_db_registry_destroyed.load(std::memory_order_acquire)) return {};
    auto& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mu);
    return reg.table.get_locked(handle);
}

int64_t extract_i64(const kcenon::database::core::database_value& v, int64_t fallback = 0) noexcept {
    if (const auto* iv = std::get_if<int64_t>(&v)) return *iv;
    if (const auto* dv = std::get_if<double>(&v)) return static_cast<int64_t>(*dv);
    if (const auto* sv = std::get_if<std::string>(&v)) {
        try {
            return std::stoll(*sv);
        } catch (...) {
            return fallback;
        }
    }
    return fallback;
}

bool is_valid_utf8_no_nul(const unsigned char* s, std::size_t len) noexcept {
    std::size_t i = 0;
    while (i < len) {
        const unsigned char c = s[i];
        if (c == 0x00) return false;
        if (c < 0x80) {
            i += 1;
            continue;
        }
        if (c < 0xC2 || c > 0xF4) return false;
        const std::size_t w = (c < 0xE0) ? 2u : ((c < 0xF0) ? 3u : 4u);
        if (i + w > len) return false;
        for (std::size_t k = 1; k < w; ++k) {
            if ((s[i + k] & 0xC0u) != 0x80u) return false;
        }
        const unsigned char second = s[i + 1];
        if ((c == 0xE0 && second < 0xA0) || (c == 0xED && second >= 0xA0) ||
            (c == 0xF0 && second < 0x90) || (c == 0xF4 && second >= 0x90)) {
            return false;
        }
        i += w;
    }
    return true;
}

std::string extract_str(const kcenon::database::core::database_value& v) {
    if (const auto* sv = std::get_if<std::string>(&v)) return *sv;
    if (const auto* iv = std::get_if<int64_t>(&v)) return std::to_string(*iv);
    if (const auto* dv = std::get_if<double>(&v)) {
        std::ostringstream oss;
        oss.imbue(std::locale::classic());
        oss << std::setprecision(15) << *dv;
        return oss.str();
    }
    if (const auto* bv = std::get_if<bool>(&v)) return *bv ? "1" : "0";
    return {};
}

std::shared_ptr<DbSlot> open_wal_slot_internal(const char* path, int32_t& out_err) {
#if defined(__unix__) || defined(__APPLE__)
    if (std::strcmp(path, ":memory:") != 0) {
        const int pfd = ::open(path, O_RDWR | O_CREAT, 0600);
        if (pfd >= 0) {
            (void)::fchmod(pfd, 0600);
            ::close(pfd);
        }
    }
#endif
    auto slot = std::make_shared<DbSlot>();
    slot->backend = std::make_unique<kcenon::database::backends::sqlite_backend>();

    kcenon::database::core::connection_config cfg{};
    cfg.database = path;
    auto init_res = slot->backend->initialize(cfg);
    if (init_res.is_err()) {
        out_err = SALUS_DB_ERR_OPEN;
        return nullptr;
    }

    const bool is_memory = (std::strcmp(path, ":memory:") == 0);
    if (auto r = slot->backend->execute_query("PRAGMA busy_timeout=5000;"); r.is_err()) {
        (void)slot->backend->shutdown();
        out_err = SALUS_DB_ERR_SQL;
        return nullptr;
    }
    {
        auto wal_res = slot->backend->select_query("PRAGMA journal_mode=WAL;");
        bool wal_ok = false;
        if (!wal_res.is_err() && !wal_res.value().empty() && !wal_res.value().front().empty()) {
            const std::string mode = extract_str(wal_res.value().front().begin()->second);
            if (is_memory || ascii_ieq(mode, "wal")) {
                wal_ok = true;
            }
        }
        if (!wal_ok) {
            (void)slot->backend->shutdown();
            out_err = SALUS_DB_ERR_SQL;
            return nullptr;
        }
    }
    static const char* kInitStatements[] = {
        "PRAGMA synchronous=FULL;",
        "CREATE TABLE IF NOT EXISTS kv_journal ("
        "  k TEXT PRIMARY KEY NOT NULL,"
        "  v TEXT NOT NULL,"
        "  ts INTEGER NOT NULL"
        ");",
        "CREATE TABLE IF NOT EXISTS workflow_journal ("
        "  idempotency_key TEXT PRIMARY KEY NOT NULL,"
        "  payload TEXT NOT NULL,"
        "  state INTEGER NOT NULL,"
        "  ts INTEGER NOT NULL"
        ");",
    };
    for (const char* sql : kInitStatements) {
        auto r = slot->backend->execute_query(sql);
        if (r.is_err()) {
            (void)slot->backend->shutdown();
            out_err = SALUS_DB_ERR_SQL;
            return nullptr;
        }
    }
    tighten_db_permissions(path);
    {
        auto sync_res = slot->backend->select_query("PRAGMA synchronous;");
        bool sync_ok = false;
        if (!sync_res.is_err() && !sync_res.value().empty() && !sync_res.value().front().empty()) {
            if (extract_i64(sync_res.value().front().begin()->second, -1) >= 2) {
                sync_ok = true;
            }
        }
        if (!sync_ok) {
            (void)slot->backend->shutdown();
            out_err = SALUS_DB_ERR_SQL;
            return nullptr;
        }
    }
    out_err = SALUS_DB_OK;
    return slot;
}

} // namespace

extern "C" {

const char* salus_rt_db_backend_name(void) {
    return "kcenon::database";
}

const char* salus_sqlite_version(void) {
    return "kcenon::database-sqlite3";
}

int32_t salus_sqlite_open_wal(const char* path) {
    if (g_db_registry_destroyed.load(std::memory_order_acquire)) return SALUS_DB_ERR_OPEN;
    if (!path || !*path) return SALUS_DB_ERR_INVALID;
    try {
        int32_t open_err = SALUS_DB_OK;
        auto slot = open_wal_slot_internal(path, open_err);
        if (!slot) return open_err;

        if (g_db_registry_destroyed.load(std::memory_order_acquire)) {
            if (slot->backend) {
                (void)slot->backend->shutdown();
                slot->backend.reset();
            }
            return SALUS_DB_ERR_OPEN;
        }
        auto& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        return reg.table.alloc_locked(std::move(slot), SALUS_DB_ERR_FULL);
    } catch (...) {
        return SALUS_DB_ERR_OPEN;
    }
}

int32_t salus_rt_db_open_wal_exclusive(const char* path) {
    if (g_db_registry_destroyed.load(std::memory_order_acquire)) return SALUS_DB_ERR_OPEN;
    if (!path || !*path || std::strcmp(path, ":memory:") == 0) return SALUS_DB_ERR_INVALID;
#if defined(__unix__) || defined(__APPLE__)
    try {
        const std::string lock_path = std::string(path) + ".lock";
        if (g_db_registry_destroyed.load(std::memory_order_acquire)) return SALUS_DB_ERR_OPEN;
        auto& reg = registry();
        int lfd = -1;
        dev_t ldev = 0;
        ino_t lino = 0;
        {
            std::lock_guard<std::mutex> lock(reg.mu);
            struct stat st{};
            if (::stat(lock_path.c_str(), &st) == 0) {
                const auto needle = std::make_pair(st.st_dev, st.st_ino);
                if (std::find(reg.held_locks.begin(), reg.held_locks.end(), needle) != reg.held_locks.end()) {
                    return SALUS_DB_ERR_LOCKED;
                }
            }
            int open_flags = O_RDWR | O_CREAT;
#ifdef O_CLOEXEC
            open_flags |= O_CLOEXEC;
#endif
            lfd = ::open(lock_path.c_str(), open_flags, 0600);
            if (lfd < 0) return SALUS_DB_ERR_OPEN;
#ifndef O_CLOEXEC
            (void)::fcntl(lfd, F_SETFD, FD_CLOEXEC);
#endif
            (void)::fchmod(lfd, 0600);
            struct stat fst{};
            if (::fstat(lfd, &fst) != 0) {
                ::close(lfd);
                return SALUS_DB_ERR_OPEN;
            }
            struct flock fl{};
            fl.l_type = F_WRLCK;
            fl.l_whence = SEEK_SET;
            fl.l_start = 0;
            fl.l_len = 0;
            while (::fcntl(lfd, F_SETLK, &fl) != 0) {
                if (errno == EINTR) continue;
                const int32_t err = (errno == EACCES || errno == EAGAIN) ? SALUS_DB_ERR_LOCKED : SALUS_DB_ERR_OPEN;
                ::close(lfd);
                return err;
            }
            ldev = fst.st_dev;
            lino = fst.st_ino;
            reg.held_locks.emplace_back(ldev, lino);
        }

        auto release_held = [&]() noexcept {
            if (g_db_registry_destroyed.load(std::memory_order_acquire)) return;
            std::lock_guard<std::mutex> lock(reg.mu);
            const auto needle = std::make_pair(ldev, lino);
            auto it = std::find(reg.held_locks.begin(), reg.held_locks.end(), needle);
            if (it != reg.held_locks.end()) reg.held_locks.erase(it);
        };

        int32_t open_err = SALUS_DB_OK;
        std::shared_ptr<DbSlot> slot;
        try {
            slot = open_wal_slot_internal(path, open_err);
        } catch (...) {
            slot.reset();
            open_err = SALUS_DB_ERR_OPEN;
        }
        if (!slot) {
            ::close(lfd);
            release_held();
            return open_err;
        }

        slot->lock_fd = lfd;
        slot->lock_dev = ldev;
        slot->lock_ino = lino;
        slot->has_lock = true;

        int32_t handle = SALUS_DB_ERR_FULL;
        if (g_db_registry_destroyed.load(std::memory_order_acquire)) {
            handle = SALUS_DB_ERR_OPEN;
        } else {
            std::lock_guard<std::mutex> lock(reg.mu);
            handle = reg.table.alloc_locked(std::move(slot), SALUS_DB_ERR_FULL);
        }
        if (handle < 0) {
            if (slot) {
                std::lock_guard<std::mutex> slock(slot->mu);
                if (slot->backend) {
                    (void)slot->backend->shutdown();
                    slot->backend.reset();
                }
                if (slot->has_lock && slot->lock_fd >= 0) {
                    ::close(slot->lock_fd);
                    slot->lock_fd = -1;
                    slot->has_lock = false;
                }
            }
            release_held();
        }
        return handle;
    } catch (...) {
        return SALUS_DB_ERR_OPEN;
    }
#else
    return salus_sqlite_open_wal(path);
#endif
}

int32_t salus_sqlite_put(int32_t handle, const char* key, const char* val, int64_t ts) {
    if (!key || !val) return SALUS_DB_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot || !slot->backend) return SALUS_DB_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        if (!tx_allowed_locked(*slot)) return SALUS_DB_ERR_SQL;
        std::vector<kcenon::database::core::database_value> params;
        params.emplace_back(std::string(key));
        params.emplace_back(std::string(val));
        params.emplace_back(ts);
        auto res = slot->backend->execute_prepared(
            "INSERT INTO kv_journal (k, v, ts) VALUES (?, ?, ?) "
            "ON CONFLICT(k) DO UPDATE SET v = excluded.v, ts = excluded.ts;",
            params);
        return res.is_err() ? SALUS_DB_ERR_SQL : SALUS_DB_OK;
    } catch (...) {
        return SALUS_DB_ERR_SQL;
    }
}

const char* salus_sqlite_get(int32_t handle, const char* key) {
    if (!key) return "";
    auto slot = lookup_slot(handle);
    if (!slot || !slot->backend) return "";
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        if (!tx_allowed_locked(*slot)) return "";
        std::vector<kcenon::database::core::database_value> params;
        params.emplace_back(std::string(key));
        auto res = slot->backend->select_prepared("SELECT v FROM kv_journal WHERE k = ?;", params);
        if (res.is_err() || res.value().empty()) {
            return "";
        }
        const auto& row = res.value().front();
        auto it = row.find("v");
        if (it == row.end()) {
            return "";
        }
        std::string val = extract_str(it->second);
        if (!is_valid_utf8_no_nul(reinterpret_cast<const unsigned char*>(val.data()), val.size())) {
            return "";
        }
        static thread_local std::string tls_val;
        tls_val = std::move(val);
        return tls_val.c_str();
    } catch (...) {
        return "";
    }
}

int32_t salus_sqlite_count(int32_t handle) {
    auto slot = lookup_slot(handle);
    if (!slot || !slot->backend) return SALUS_DB_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        if (!tx_allowed_locked(*slot)) return SALUS_DB_ERR_SQL;
        auto res = slot->backend->select_query("SELECT COUNT(*) AS cnt FROM kv_journal;");
        if (res.is_err() || res.value().empty()) return SALUS_DB_ERR_SQL;
        const auto& row = res.value().front();
        auto it = row.find("cnt");
        if (it == row.end()) return SALUS_DB_ERR_SQL;
        return static_cast<int32_t>(extract_i64(it->second, 0));
    } catch (...) {
        return SALUS_DB_ERR_SQL;
    }
}

int32_t salus_sqlite_close(int32_t handle) {
    if (g_db_registry_destroyed.load(std::memory_order_acquire)) return SALUS_DB_ERR_NOT_FOUND;
    std::shared_ptr<DbSlot> removed;
    auto& reg = registry();
    {
        std::lock_guard<std::mutex> lock(reg.mu);
        if (!reg.table.take_locked(handle, removed)) return SALUS_DB_ERR_NOT_FOUND;
    }
    if (removed) {
        std::lock_guard<std::mutex> lock(removed->mu);
        if (removed->backend) {
            (void)removed->backend->shutdown();
        }
#if defined(__unix__) || defined(__APPLE__)
        if (removed->has_lock && removed->lock_fd >= 0) {
            ::close(removed->lock_fd);
            removed->lock_fd = -1;
            removed->has_lock = false;
            if (!g_db_registry_destroyed.load(std::memory_order_acquire)) {
                std::lock_guard<std::mutex> rlock(reg.mu);
                const auto needle = std::make_pair(removed->lock_dev, removed->lock_ino);
                auto it = std::find(reg.held_locks.begin(), reg.held_locks.end(), needle);
                if (it != reg.held_locks.end()) reg.held_locks.erase(it);
            }
        }
#endif
    }
    auto& st = db_tls_state();
    if (st.kv_handle == handle) st.clear_kv();
    if (st.snap_handle == handle) st.clear_snap();
    return SALUS_DB_OK;
}

int32_t salus_rt_db_begin(int32_t handle) {
    auto slot = lookup_slot(handle);
    if (!slot || !slot->backend) return SALUS_DB_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        sync_tx_state_locked(*slot);
        if (slot->in_tx) return SALUS_DB_ERR_SQL;
        auto res = slot->backend->begin_transaction();
        if (res.is_err()) return SALUS_DB_ERR_SQL;
        slot->in_tx = true;
        slot->tx_owner = std::this_thread::get_id();
        return SALUS_DB_OK;
    } catch (...) {
        return SALUS_DB_ERR_SQL;
    }
}

int32_t salus_rt_db_commit(int32_t handle) {
    auto slot = lookup_slot(handle);
    if (!slot || !slot->backend) return SALUS_DB_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        if (!tx_allowed_locked(*slot) || !slot->in_tx) return SALUS_DB_ERR_SQL;
        auto res = slot->backend->commit_transaction();
        if (!res.is_err()) {
            slot->in_tx = false;
            return SALUS_DB_OK;
        }
        const std::string err = slot->backend->last_error();
        if (err.find("no transaction is active") != std::string::npos ||
            err.find("No active transaction") != std::string::npos) {
            (void)slot->backend->rollback_transaction();
            slot->in_tx = false;
        }
        return SALUS_DB_ERR_SQL;
    } catch (...) {
        return SALUS_DB_ERR_SQL;
    }
}

int32_t salus_rt_db_rollback(int32_t handle) {
    auto slot = lookup_slot(handle);
    if (!slot || !slot->backend) return SALUS_DB_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        if (!tx_allowed_locked(*slot) || !slot->in_tx) return SALUS_DB_ERR_SQL;
        auto res = slot->backend->rollback_transaction();
        /* sqlite_backend::rollback_transaction unconditionally clears in_transaction_. */
        slot->in_tx = false;
        return res.is_err() ? SALUS_DB_ERR_SQL : SALUS_DB_OK;
    } catch (...) {
        return SALUS_DB_ERR_SQL;
    }
}

int32_t salus_rt_db_journal_append(
    int32_t handle,
    const char* idempotency_key,
    const char* payload,
    int64_t ts) {
    if (!idempotency_key || !*idempotency_key || !payload) return SALUS_DB_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot || !slot->backend) return SALUS_DB_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        if (!tx_allowed_locked(*slot)) return SALUS_DB_ERR_SQL;
        std::vector<kcenon::database::core::database_value> ins_params;
        ins_params.emplace_back(std::string(idempotency_key));
        ins_params.emplace_back(std::string(payload));
        ins_params.emplace_back(static_cast<int64_t>(SALUS_JOURNAL_PENDING));
        ins_params.emplace_back(ts);
        auto res = slot->backend->select_prepared(
            "INSERT OR IGNORE INTO workflow_journal (idempotency_key, payload, state, ts) "
            "VALUES (?, ?, ?, ?) RETURNING idempotency_key;",
            ins_params);
        if (res.is_err()) return SALUS_DB_ERR_SQL;
        return res.value().empty() ? 0 : 1;
    } catch (...) {
        return SALUS_DB_ERR_SQL;
    }
}

int32_t salus_rt_db_journal_mark_done(int32_t handle, const char* idempotency_key) {
    if (!idempotency_key || !*idempotency_key) return SALUS_DB_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot || !slot->backend) return SALUS_DB_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        if (!tx_allowed_locked(*slot)) return SALUS_DB_ERR_SQL;
        std::vector<kcenon::database::core::database_value> check_params;
        check_params.emplace_back(std::string(idempotency_key));
        auto existing = slot->backend->select_prepared(
            "SELECT state FROM workflow_journal WHERE idempotency_key = ?;",
            check_params);
        if (existing.is_err()) return SALUS_DB_ERR_SQL;
        if (existing.value().empty()) return SALUS_DB_ERR_NOT_FOUND;

        std::vector<kcenon::database::core::database_value> params;
        params.emplace_back(static_cast<int64_t>(SALUS_JOURNAL_DONE));
        params.emplace_back(std::string(idempotency_key));
        auto res = slot->backend->execute_prepared(
            "UPDATE workflow_journal SET state = ? WHERE idempotency_key = ?;",
            params);
        return res.is_err() ? SALUS_DB_ERR_SQL : SALUS_DB_OK;
    } catch (...) {
        return SALUS_DB_ERR_SQL;
    }
}

int32_t salus_rt_db_journal_state(int32_t handle, const char* idempotency_key) {
    if (!idempotency_key || !*idempotency_key) return SALUS_DB_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot || !slot->backend) return SALUS_DB_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        if (!tx_allowed_locked(*slot)) return SALUS_DB_ERR_SQL;
        std::vector<kcenon::database::core::database_value> params;
        params.emplace_back(std::string(idempotency_key));
        auto res = slot->backend->select_prepared(
            "SELECT state FROM workflow_journal WHERE idempotency_key = ?;",
            params);
        if (res.is_err()) return SALUS_DB_ERR_SQL;
        if (res.value().empty()) return SALUS_JOURNAL_MISSING;
        auto it = res.value().front().find("state");
        if (it == res.value().front().end()) return SALUS_JOURNAL_MISSING;
        const auto* st_ptr = std::get_if<int64_t>(&it->second);
        if (!st_ptr) return SALUS_JOURNAL_MISSING;
        if (*st_ptr == SALUS_JOURNAL_DONE) return SALUS_JOURNAL_DONE;
        if (*st_ptr == SALUS_JOURNAL_PENDING) return SALUS_JOURNAL_PENDING;
        return SALUS_JOURNAL_MISSING;
    } catch (...) {
        return SALUS_DB_ERR_SQL;
    }
}

int32_t salus_rt_db_journal_pending_count(int32_t handle) {
    auto slot = lookup_slot(handle);
    if (!slot || !slot->backend) return SALUS_DB_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        if (!tx_allowed_locked(*slot)) return SALUS_DB_ERR_SQL;
        auto res = slot->backend->select_query(
            "SELECT COUNT(*) AS cnt FROM workflow_journal WHERE typeof(state) = 'integer' AND state = 1;");
        if (res.is_err() || res.value().empty()) return SALUS_DB_ERR_SQL;
        auto it = res.value().front().find("cnt");
        if (it == res.value().front().end()) return SALUS_DB_ERR_SQL;
        return static_cast<int32_t>(extract_i64(it->second, 0));
    } catch (...) {
        return SALUS_DB_ERR_SQL;
    }
}

int32_t salus_rt_db_journal_done_count(int32_t handle) {
    auto slot = lookup_slot(handle);
    if (!slot || !slot->backend) return SALUS_DB_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        if (!tx_allowed_locked(*slot)) return SALUS_DB_ERR_SQL;
        auto res = slot->backend->select_query(
            "SELECT COUNT(*) AS cnt FROM workflow_journal WHERE typeof(state) = 'integer' AND state = 2;");
        if (res.is_err() || res.value().empty()) return SALUS_DB_ERR_SQL;
        auto it = res.value().front().find("cnt");
        if (it == res.value().front().end()) return SALUS_DB_ERR_SQL;
        return static_cast<int32_t>(extract_i64(it->second, 0));
    } catch (...) {
        return SALUS_DB_ERR_SQL;
    }
}

int32_t salus_rt_db_kv_fetch(int32_t handle, const char* key) {
    auto& st = db_tls_state();
    st.clear_kv();
    if (!key) return SALUS_DB_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot || !slot->backend) return SALUS_DB_ERR_INVALID;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        if (!tx_allowed_locked(*slot)) return SALUS_DB_ERR_SQL;
        std::vector<kcenon::database::core::database_value> params;
        params.emplace_back(std::string(key));
        auto res = slot->backend->select_prepared("SELECT v FROM kv_journal WHERE k = ?;", params);
        if (res.is_err()) return SALUS_DB_ERR_SQL;
        if (res.value().empty()) return SALUS_DB_ERR_NOT_FOUND;
        const auto& row = res.value().front();
        auto it = row.find("v");
        if (it == row.end()) return SALUS_DB_ERR_NOT_FOUND;
        std::string val = extract_str(it->second);
        if (!val.empty() && !is_valid_utf8_no_nul(reinterpret_cast<const unsigned char*>(val.data()), val.size())) {
            return SALUS_DB_ERR_NUL;
        }
        st.kv_value = std::move(val);
        st.kv_handle = handle;
        return SALUS_DB_OK;
    } catch (...) {
        st.clear_kv();
        return SALUS_DB_ERR_SQL;
    }
}

const char* salus_rt_db_kv_last_value(int32_t handle) {
    const auto& st = db_tls_state();
    if (st.kv_handle != handle || st.kv_value.empty()) return "";
    return st.kv_value.c_str();
}

int32_t salus_rt_db_journal_snapshot_pending(int32_t handle) {
    auto& st = db_tls_state();
    st.clear_snap();
    auto slot = lookup_slot(handle);
    if (!slot || !slot->backend) return SALUS_DB_ERR_INVALID;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        if (!tx_allowed_locked(*slot)) return SALUS_DB_ERR_SQL;
        auto res = slot->backend->select_query(
            "SELECT idempotency_key, payload FROM workflow_journal "
            "WHERE typeof(state) = 'integer' AND state = 1 "
            "ORDER BY ts ASC, idempotency_key ASC LIMIT 65537;");
        if (res.is_err()) return SALUS_DB_ERR_SQL;
        const auto& rows = res.value();
        if (rows.size() > SALUS_DB_MAX_PENDING_SNAPSHOT) return SALUS_DB_ERR_FULL;
        std::vector<PendingJournalItem> items;
        items.reserve(rows.size());
        for (const auto& row : rows) {
            auto kit = row.find("idempotency_key");
            auto pit = row.find("payload");
            if (kit == row.end() || pit == row.end()) return SALUS_DB_ERR_SQL;
            std::string k = extract_str(kit->second);
            std::string p = extract_str(pit->second);
            if ((!k.empty() && !is_valid_utf8_no_nul(reinterpret_cast<const unsigned char*>(k.data()), k.size())) ||
                (!p.empty() && !is_valid_utf8_no_nul(reinterpret_cast<const unsigned char*>(p.data()), p.size()))) {
                return SALUS_DB_ERR_NUL;
            }
            items.push_back(PendingJournalItem{std::move(k), std::move(p)});
        }
        st.snap_items = std::move(items);
        st.snap_handle = handle;
        return static_cast<int32_t>(st.snap_items.size());
    } catch (...) {
        st.clear_snap();
        return SALUS_DB_ERR_SQL;
    }
}

const char* salus_rt_db_journal_snapshot_key(int32_t handle, int32_t index) {
    const auto& st = db_tls_state();
    if (st.snap_handle != handle || index < 0) return "";
    const auto uidx = static_cast<std::size_t>(index);
    if (uidx >= st.snap_items.size() || st.snap_items[uidx].key.empty()) return "";
    return st.snap_items[uidx].key.c_str();
}

const char* salus_rt_db_journal_snapshot_payload(int32_t handle, int32_t index) {
    const auto& st = db_tls_state();
    if (st.snap_handle != handle || index < 0) return "";
    const auto uidx = static_cast<std::size_t>(index);
    if (uidx >= st.snap_items.size() || st.snap_items[uidx].payload.empty()) return "";
    return st.snap_items[uidx].payload.c_str();
}

} // extern "C"

#endif /* SALUS_USE_KCENON_DB */
