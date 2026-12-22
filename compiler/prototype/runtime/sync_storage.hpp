#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>

namespace salus {

struct SyncResource {
    virtual ~SyncResource() = default;
    virtual void on_drop(bool is_unwinding) noexcept { (void)is_unwinding; }
};

enum class LockStatus : std::int32_t {
    Ok = 0,
    Poisoned = 1,
    WouldBlock = 2,
    Deadlock = 3,
};

template <class Payload>
struct MutexState {
    mutable std::mutex mu;
    std::condition_variable cv;
    bool locked = false;
    bool poisoned = false;
    std::thread::id owner{};
    Payload payload{};

    LockStatus lock() {
        std::unique_lock<std::mutex> lk(mu);
        const auto self = std::this_thread::get_id();
        if (locked && owner == self) return LockStatus::Deadlock;
        cv.wait(lk, [this] { return !locked; });
        if (poisoned) return LockStatus::Poisoned;
        locked = true;
        owner = self;
        return LockStatus::Ok;
    }

    LockStatus try_lock() {
        std::lock_guard<std::mutex> lk(mu);
        if (poisoned) return LockStatus::Poisoned;
        if (locked) return LockStatus::WouldBlock;
        locked = true;
        owner = std::this_thread::get_id();
        return LockStatus::Ok;
    }

    void unlock(bool is_unwinding) noexcept {
        std::lock_guard<std::mutex> lk(mu);
        if (is_unwinding) poisoned = true;
        locked = false;
        owner = std::thread::id{};
        cv.notify_all();
    }

    bool is_poisoned() const {
        std::lock_guard<std::mutex> lk(mu);
        return poisoned;
    }

    void clear_poison() {
        std::lock_guard<std::mutex> lk(mu);
        poisoned = false;
    }

    LockStatus take_if_unpoisoned(Payload& out) {
        std::lock_guard<std::mutex> lk(mu);
        if (locked) return LockStatus::WouldBlock;
        if (poisoned) return LockStatus::Poisoned;
        out = std::move(payload);
        payload = Payload{};
        return LockStatus::Ok;
    }
};

template <class Payload>
struct RwLockState {
    mutable std::mutex mu;
    std::condition_variable cv;
    std::size_t readers = 0;
    bool writer = false;
    bool poisoned = false;
    std::thread::id writer_owner{};
    std::unordered_map<std::thread::id, std::size_t> reader_owners{};
    Payload payload{};

    LockStatus read() {
        std::unique_lock<std::mutex> lk(mu);
        const auto self = std::this_thread::get_id();
        if (writer && writer_owner == self) return LockStatus::Deadlock;
        cv.wait(lk, [this] { return !writer; });
        if (poisoned) return LockStatus::Poisoned;
        ++readers;
        ++reader_owners[self];
        return LockStatus::Ok;
    }

    LockStatus try_read() {
        std::lock_guard<std::mutex> lk(mu);
        if (poisoned) return LockStatus::Poisoned;
        if (writer) return LockStatus::WouldBlock;
        ++readers;
        ++reader_owners[std::this_thread::get_id()];
        return LockStatus::Ok;
    }

    LockStatus write() {
        std::unique_lock<std::mutex> lk(mu);
        const auto self = std::this_thread::get_id();
        if (writer && writer_owner == self) return LockStatus::Deadlock;
        if (const auto it = reader_owners.find(self); it != reader_owners.end() && it->second > 0)
            return LockStatus::Deadlock;
        cv.wait(lk, [this] { return !writer && readers == 0; });
        if (poisoned) return LockStatus::Poisoned;
        writer = true;
        writer_owner = self;
        return LockStatus::Ok;
    }

    LockStatus try_write() {
        std::lock_guard<std::mutex> lk(mu);
        if (poisoned) return LockStatus::Poisoned;
        if (writer || readers > 0) return LockStatus::WouldBlock;
        writer = true;
        writer_owner = std::this_thread::get_id();
        return LockStatus::Ok;
    }

    void unlock_read() noexcept {
        std::lock_guard<std::mutex> lk(mu);
        const auto self = std::this_thread::get_id();
        if (const auto it = reader_owners.find(self); it != reader_owners.end()) {
            if (--it->second == 0) reader_owners.erase(it);
        }
        if (readers > 0) --readers;
        if (readers == 0) cv.notify_all();
    }

    void unlock_write(bool is_unwinding) noexcept {
        std::lock_guard<std::mutex> lk(mu);
        if (is_unwinding) poisoned = true;
        writer = false;
        writer_owner = std::thread::id{};
        cv.notify_all();
    }

    bool is_poisoned() const {
        std::lock_guard<std::mutex> lk(mu);
        return poisoned;
    }

    void clear_poison() {
        std::lock_guard<std::mutex> lk(mu);
        poisoned = false;
    }

    LockStatus take_if_unpoisoned(Payload& out) {
        std::lock_guard<std::mutex> lk(mu);
        if (writer || readers > 0) return LockStatus::WouldBlock;
        if (poisoned) return LockStatus::Poisoned;
        out = std::move(payload);
        payload = Payload{};
        return LockStatus::Ok;
    }
};

} // namespace salus
