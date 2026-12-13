/* Opt-in kcenon::database (database_system) backend for runtime/abi/salus_rt_db.h
 * and stdlib/salus/db.sal.
 *
 * Tracks kcenon/database_system 'develop' branch by default (configurable via
 * runtime/adapters/kcenon_ecosystem.json or SALUS_KCENON_REF=main).
 *
 * Implements durable WAL transactional storage and idempotent workflow_journal
 * crash recovery (CL-29) on top of kcenon::database::backends::sqlite_backend
 * with full C++ exception containment across extern "C".
 */

#include "../abi/salus_rt_db.h"

#if defined(SALUS_USE_KCENON_DB) && SALUS_USE_KCENON_DB

#include <kcenon/database/backends/sqlite_backend.h>

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <variant>
#include <vector>

namespace {

constexpr std::size_t kMaxDbSlots = 64;

struct DbSlot {
    std::mutex mu;
    std::unique_ptr<kcenon::database::backends::sqlite_backend> backend;
    std::string last_val;

    ~DbSlot() {
        if (backend) {
            (void)backend->shutdown();
        }
    }
};

struct DbRegistry {
    std::mutex mu;
    std::vector<std::shared_ptr<DbSlot>> slots{kMaxDbSlots};
    std::vector<uint32_t> gens{kMaxDbSlots, 0};
};

DbRegistry& registry() noexcept {
    static auto* const state = new DbRegistry();
    return *state;
}

int32_t encode_db_handle(std::size_t idx, uint32_t gen) noexcept {
    return static_cast<int32_t>(((gen & 0x7FFFFFu) << 8) | static_cast<uint32_t>(idx + 1));
}

bool decode_db_handle(int32_t handle, std::size_t& out_idx, uint32_t& out_gen) noexcept {
    if (handle < 1) return false;
    const uint32_t u = static_cast<uint32_t>(handle);
    const std::size_t idx = static_cast<std::size_t>((u & 0xFFu) - 1u);
    const uint32_t gen = u >> 8;
    if (idx >= kMaxDbSlots || gen == 0) return false;
    out_idx = idx;
    out_gen = gen;
    return true;
}

std::shared_ptr<DbSlot> lookup_slot(int32_t handle) noexcept {
    std::size_t idx = 0;
    uint32_t gen = 0;
    if (!decode_db_handle(handle, idx, gen)) return nullptr;
    auto& reg = registry();
    std::lock_guard<std::mutex> lock(reg.mu);
    if (!reg.slots[idx] || reg.gens[idx] != gen) return nullptr;
    return reg.slots[idx];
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

std::string extract_str(const kcenon::database::core::database_value& v) {
    if (const auto* sv = std::get_if<std::string>(&v)) return *sv;
    if (const auto* iv = std::get_if<int64_t>(&v)) return std::to_string(*iv);
    return {};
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
    if (!path || !*path) return SALUS_DB_ERR_INVALID;
    try {
        auto slot = std::make_shared<DbSlot>();
        slot->backend = std::make_unique<kcenon::database::backends::sqlite_backend>();

        kcenon::database::core::connection_config cfg{};
        cfg.database = path;
        auto init_res = slot->backend->initialize(cfg);
        if (init_res.is_err()) return SALUS_DB_ERR_OPEN;

        static const char* kInitStatements[] = {
            "PRAGMA journal_mode=WAL;",
            "PRAGMA synchronous=FULL;",
            "PRAGMA busy_timeout=5000;",
            "CREATE TABLE IF NOT EXISTS gateway_kv ("
            "  k TEXT PRIMARY KEY NOT NULL,"
            "  v TEXT NOT NULL,"
            "  updated_ts INTEGER NOT NULL"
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
                return SALUS_DB_ERR_SQL;
            }
        }

        auto& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        for (std::size_t i = 0; i < reg.slots.size(); ++i) {
            if (!reg.slots[i]) {
                uint32_t next_gen = (reg.gens[i] & 0x7FFFFFu) + 1u;
                if (next_gen == 0 || next_gen > 0x7FFFFFu) next_gen = 1u;
                reg.gens[i] = next_gen;
                reg.slots[i] = std::move(slot);
                return encode_db_handle(i, next_gen);
            }
        }
        return SALUS_DB_ERR_FULL;
    } catch (...) {
        return SALUS_DB_ERR_OPEN;
    }
}

int32_t salus_sqlite_put(int32_t handle, const char* key, const char* val, int64_t ts) {
    if (!key || !val) return SALUS_DB_ERR_INVALID;
    auto slot = lookup_slot(handle);
    if (!slot || !slot->backend) return SALUS_DB_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        std::vector<kcenon::database::core::database_value> params;
        params.emplace_back(std::string(key));
        params.emplace_back(std::string(val));
        params.emplace_back(ts);
        auto res = slot->backend->execute_prepared(
            "INSERT INTO gateway_kv (k, v, updated_ts) VALUES (?, ?, ?) "
            "ON CONFLICT(k) DO UPDATE SET v = excluded.v, updated_ts = excluded.updated_ts;",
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
        std::vector<kcenon::database::core::database_value> params;
        params.emplace_back(std::string(key));
        auto res = slot->backend->select_prepared("SELECT v FROM gateway_kv WHERE k = ?;", params);
        if (res.is_err() || res.value().empty()) {
            slot->last_val.clear();
            return "";
        }
        const auto& row = res.value().front();
        auto it = row.find("v");
        if (it == row.end()) {
            slot->last_val.clear();
            return "";
        }
        static thread_local std::string tls_val;
        tls_val = extract_str(it->second);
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
        auto res = slot->backend->select_query("SELECT COUNT(*) AS cnt FROM gateway_kv;");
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
    std::size_t idx = 0;
    uint32_t gen = 0;
    if (!decode_db_handle(handle, idx, gen)) {
        return SALUS_DB_ERR_NOT_FOUND;
    }
    std::shared_ptr<DbSlot> removed;
    {
        auto& reg = registry();
        std::lock_guard<std::mutex> lock(reg.mu);
        if (!reg.slots[idx] || reg.gens[idx] != gen) return SALUS_DB_ERR_NOT_FOUND;
        removed = std::move(reg.slots[idx]);
    }
    if (removed && removed->backend) {
        std::lock_guard<std::mutex> lock(removed->mu);
        (void)removed->backend->shutdown();
    }
    return SALUS_DB_OK;
}

int32_t salus_rt_db_begin(int32_t handle) {
    auto slot = lookup_slot(handle);
    if (!slot || !slot->backend) return SALUS_DB_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        auto res = slot->backend->begin_transaction();
        return res.is_err() ? SALUS_DB_ERR_SQL : SALUS_DB_OK;
    } catch (...) {
        return SALUS_DB_ERR_SQL;
    }
}

int32_t salus_rt_db_commit(int32_t handle) {
    auto slot = lookup_slot(handle);
    if (!slot || !slot->backend) return SALUS_DB_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        auto res = slot->backend->commit_transaction();
        return res.is_err() ? SALUS_DB_ERR_SQL : SALUS_DB_OK;
    } catch (...) {
        return SALUS_DB_ERR_SQL;
    }
}

int32_t salus_rt_db_rollback(int32_t handle) {
    auto slot = lookup_slot(handle);
    if (!slot || !slot->backend) return SALUS_DB_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        auto res = slot->backend->rollback_transaction();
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
        std::vector<kcenon::database::core::database_value> check_params;
        check_params.emplace_back(std::string(idempotency_key));
        auto existing = slot->backend->select_prepared(
            "SELECT state FROM workflow_journal WHERE idempotency_key = ?;",
            check_params);
        if (existing.is_err()) return SALUS_DB_ERR_SQL;
        if (!existing.value().empty()) return 0;

        std::vector<kcenon::database::core::database_value> ins_params;
        ins_params.emplace_back(std::string(idempotency_key));
        ins_params.emplace_back(std::string(payload));
        ins_params.emplace_back(static_cast<int64_t>(SALUS_JOURNAL_PENDING));
        ins_params.emplace_back(ts);
        auto res = slot->backend->execute_prepared(
            "INSERT OR IGNORE INTO workflow_journal (idempotency_key, payload, state, ts) "
            "VALUES (?, ?, ?, ?);",
            ins_params);
        if (res.is_err()) return SALUS_DB_ERR_SQL;
        return 1;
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
        std::vector<kcenon::database::core::database_value> params;
        params.emplace_back(std::string(idempotency_key));
        auto res = slot->backend->select_prepared(
            "SELECT state FROM workflow_journal WHERE idempotency_key = ?;",
            params);
        if (res.is_err()) return SALUS_DB_ERR_SQL;
        if (res.value().empty()) return SALUS_JOURNAL_MISSING;
        auto it = res.value().front().find("state");
        if (it == res.value().front().end()) return SALUS_JOURNAL_MISSING;
        return static_cast<int32_t>(extract_i64(it->second, SALUS_JOURNAL_MISSING));
    } catch (...) {
        return SALUS_DB_ERR_SQL;
    }
}

int32_t salus_rt_db_journal_pending_count(int32_t handle) {
    auto slot = lookup_slot(handle);
    if (!slot || !slot->backend) return SALUS_DB_ERR_NOT_FOUND;
    try {
        std::lock_guard<std::mutex> lock(slot->mu);
        auto res = slot->backend->select_query(
            "SELECT COUNT(*) AS cnt FROM workflow_journal WHERE state = 1;");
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
        auto res = slot->backend->select_query(
            "SELECT COUNT(*) AS cnt FROM workflow_journal WHERE state = 2;");
        if (res.is_err() || res.value().empty()) return SALUS_DB_ERR_SQL;
        auto it = res.value().front().find("cnt");
        if (it == res.value().front().end()) return SALUS_DB_ERR_SQL;
        return static_cast<int32_t>(extract_i64(it->second, 0));
    } catch (...) {
        return SALUS_DB_ERR_SQL;
    }
}

} // extern "C"

#endif /* SALUS_USE_KCENON_DB */
