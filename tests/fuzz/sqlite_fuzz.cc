#include "salus_rt_db.h"

#include <cstddef>
#include <cstdint>
#include <string>

extern "C" {
int32_t salus_sqlite_open_wal(const char* path);
int32_t salus_sqlite_put(int32_t handle, const char* key, const char* val, int64_t ts);
const char* salus_sqlite_get(int32_t handle, const char* key);
int32_t salus_sqlite_count(int32_t handle);
int32_t salus_sqlite_close(int32_t handle);
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (size < 2) return 0;

    int32_t db = salus_sqlite_open_wal(":memory:");
    if (db < 1) return 0;

    size_t mid = size / 2;
    std::string key(reinterpret_cast<const char*>(data), mid);
    std::string val(reinterpret_cast<const char*>(data + mid), size - mid);
    for (char& c : key) {
        if (c == '\0') c = '_';
    }
    for (char& c : val) {
        if (c == '\0') c = '_';
    }

    (void)salus_rt_db_begin(db);
    (void)salus_sqlite_put(db, key.c_str(), val.c_str(), 1000);
    (void)salus_sqlite_get(db, key.c_str());
    (void)salus_sqlite_count(db);
    if (data[0] & 1) {
        (void)salus_rt_db_commit(db);
    } else {
        (void)salus_rt_db_rollback(db);
    }

    (void)salus_rt_db_journal_append(db, key.c_str(), val.c_str(), 2000);
    (void)salus_rt_db_journal_state(db, key.c_str());
    (void)salus_rt_db_journal_mark_done(db, key.c_str());
    (void)salus_rt_db_journal_pending_count(db);
    (void)salus_rt_db_journal_done_count(db);

    (void)salus_sqlite_close(db);
    // Stale handle must fail closed.
    (void)salus_rt_db_journal_pending_count(db);
    return 0;
}
