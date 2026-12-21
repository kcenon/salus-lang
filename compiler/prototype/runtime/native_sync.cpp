#include "native_sync.hpp"

#include "native_cell.hpp"

#include <memory>

extern "C" void salus_owned_drop(salus::native::Object* ptr, std::int32_t depth);
extern "C" [[noreturn]] void salus_raise(const char* source, std::int32_t line, std::int32_t col,
                                         const char* message);

namespace {

using salus::LockStatus;
using salus::native::Array;
using salus::native::Cell;
using salus::native::Member;
using salus::native::Object;
using salus::native::OwnedChild;
using salus::native::Text;

static_assert(sizeof(Cell) == 24 && alignof(Cell) == 8, "Cell ABI must match [3 x i64]");

void release_member(Member& member) {
    if (member.kind == OwnedChild::Owned && member.cell.handle()) {
        salus_owned_drop(static_cast<Object*>(member.cell.handle()), 0);
    } else if (member.kind == OwnedChild::SharedArray && member.cell.handle()) {
        salus_array_release(static_cast<Array*>(member.cell.handle()));
    } else if (member.kind == OwnedChild::SharedText && member.cell.handle()) {
        salus_text_release(static_cast<Text*>(member.cell.handle()));
    }
    member.kind = OwnedChild::Scalar;
}

struct NativeMutexState : salus::MutexState<Member> {
    ~NativeMutexState() { release_member(payload); }
};

struct NativeRwLockState : salus::RwLockState<Member> {
    ~NativeRwLockState() { release_member(payload); }
};

struct GuardResource : salus::SyncResource {
    virtual void* cell_ptr() noexcept = 0;
    virtual OwnedChild payload_kind() const noexcept = 0;
};

struct MutexObjectResource : salus::SyncResource {
    explicit MutexObjectResource(std::shared_ptr<NativeMutexState> s) : state(std::move(s)) {}
    std::shared_ptr<NativeMutexState> state;
};

struct MutexGuardResource : GuardResource {
    explicit MutexGuardResource(std::shared_ptr<NativeMutexState> s) : state(std::move(s)) {}
    ~MutexGuardResource() override { on_drop(false); }
    void on_drop(bool is_unwinding) noexcept override {
        if (!released) {
            released = true;
            state->unlock(is_unwinding);
        }
    }
    void* cell_ptr() noexcept override { return &state->payload.cell; }
    OwnedChild payload_kind() const noexcept override { return state->payload.kind; }

    std::shared_ptr<NativeMutexState> state;
    bool released = false;
};

struct RwLockObjectResource : salus::SyncResource {
    explicit RwLockObjectResource(std::shared_ptr<NativeRwLockState> s) : state(std::move(s)) {}
    std::shared_ptr<NativeRwLockState> state;
};

struct RwLockReadGuardResource : GuardResource {
    explicit RwLockReadGuardResource(std::shared_ptr<NativeRwLockState> s) : state(std::move(s)) {}
    ~RwLockReadGuardResource() override { on_drop(false); }
    void on_drop(bool is_unwinding) noexcept override {
        (void)is_unwinding;
        if (!released) {
            released = true;
            state->unlock_read();
        }
    }
    void* cell_ptr() noexcept override { return &state->payload.cell; }
    OwnedChild payload_kind() const noexcept override { return state->payload.kind; }

    std::shared_ptr<NativeRwLockState> state;
    bool released = false;
};

struct RwLockWriteGuardResource : GuardResource {
    explicit RwLockWriteGuardResource(std::shared_ptr<NativeRwLockState> s) : state(std::move(s)) {}
    ~RwLockWriteGuardResource() override { on_drop(false); }
    void on_drop(bool is_unwinding) noexcept override {
        if (!released) {
            released = true;
            state->unlock_write(is_unwinding);
        }
    }
    void* cell_ptr() noexcept override { return &state->payload.cell; }
    OwnedChild payload_kind() const noexcept override { return state->payload.kind; }

    std::shared_ptr<NativeRwLockState> state;
    bool released = false;
};

Object* make_sync_object(std::unique_ptr<salus::SyncResource> resource, std::int32_t line, std::int32_t col) {
    auto* obj = new Object{{}, nullptr, nullptr, {line, col}};
    obj->sync_resource = std::move(resource);
    return obj;
}

} // namespace

extern "C" {

Object* salus_mutex_new(std::int32_t kind, std::int32_t line, std::int32_t col) {
    auto state = std::make_shared<NativeMutexState>();
    state->payload.kind = static_cast<OwnedChild>(kind);
    return make_sync_object(std::make_unique<MutexObjectResource>(std::move(state)), line, col);
}

void* salus_mutex_cell(Object* mutex) {
    auto* res = static_cast<MutexObjectResource*>(mutex->sync_resource.get());
    return &res->state->payload.cell;
}

std::int32_t salus_mutex_lock(Object* mutex, std::int32_t is_try, Object** out_guard,
                              const char* source, std::int32_t line, std::int32_t col) {
    auto* res = static_cast<MutexObjectResource*>(mutex->sync_resource.get());
    const LockStatus st = is_try ? res->state->try_lock() : res->state->lock();
    if (st == LockStatus::Deadlock) {
        salus_raise(source ? source : "", line, col, "Mutex re-entrant lock deadlock on current thread");
    }
    if (st == LockStatus::Ok) {
        *out_guard = make_sync_object(std::make_unique<MutexGuardResource>(res->state), line, col);
    } else {
        *out_guard = nullptr;
    }
    return static_cast<std::int32_t>(st);
}

std::int32_t salus_mutex_is_poisoned(Object* mutex) {
    auto* res = static_cast<MutexObjectResource*>(mutex->sync_resource.get());
    return res->state->is_poisoned() ? 1 : 0;
}

void salus_mutex_clear_poison(Object* mutex) {
    auto* res = static_cast<MutexObjectResource*>(mutex->sync_resource.get());
    res->state->clear_poison();
}

std::int32_t salus_mutex_into_inner(Object* mutex, void* out_cell) {
    auto* res = static_cast<MutexObjectResource*>(mutex->sync_resource.get());
    Member out_member;
    const LockStatus st = res->state->take_if_unpoisoned(out_member);
    salus_owned_drop(mutex, 0);
    if (st == LockStatus::Ok && out_cell) {
        *static_cast<Cell*>(out_cell) = out_member.cell;
    }
    return static_cast<std::int32_t>(st);
}

Object* salus_rwlock_new(std::int32_t kind, std::int32_t line, std::int32_t col) {
    auto state = std::make_shared<NativeRwLockState>();
    state->payload.kind = static_cast<OwnedChild>(kind);
    return make_sync_object(std::make_unique<RwLockObjectResource>(std::move(state)), line, col);
}

void* salus_rwlock_cell(Object* rwlock) {
    auto* res = static_cast<RwLockObjectResource*>(rwlock->sync_resource.get());
    return &res->state->payload.cell;
}

std::int32_t salus_rwlock_acquire(Object* rwlock, std::int32_t mode, Object** out_guard,
                                 const char* source, std::int32_t line, std::int32_t col) {
    auto* res = static_cast<RwLockObjectResource*>(rwlock->sync_resource.get());
    LockStatus st = LockStatus::Ok;
    const bool is_write = (mode == 1 || mode == 3);
    switch (mode) {
    case 0: st = res->state->read(); break;
    case 1: st = res->state->write(); break;
    case 2: st = res->state->try_read(); break;
    default: st = res->state->try_write(); break;
    }
    if (st == LockStatus::Deadlock) {
        salus_raise(source ? source : "", line, col, "RwLock re-entrant deadlock while write lock held on current thread");
    }
    if (st == LockStatus::Ok) {
        if (is_write) {
            *out_guard = make_sync_object(std::make_unique<RwLockWriteGuardResource>(res->state), line, col);
        } else {
            *out_guard = make_sync_object(std::make_unique<RwLockReadGuardResource>(res->state), line, col);
        }
    } else {
        *out_guard = nullptr;
    }
    return static_cast<std::int32_t>(st);
}

std::int32_t salus_rwlock_is_poisoned(Object* rwlock) {
    auto* res = static_cast<RwLockObjectResource*>(rwlock->sync_resource.get());
    return res->state->is_poisoned() ? 1 : 0;
}

void salus_rwlock_clear_poison(Object* rwlock) {
    auto* res = static_cast<RwLockObjectResource*>(rwlock->sync_resource.get());
    res->state->clear_poison();
}

std::int32_t salus_rwlock_into_inner(Object* rwlock, void* out_cell) {
    auto* res = static_cast<RwLockObjectResource*>(rwlock->sync_resource.get());
    Member out_member;
    const LockStatus st = res->state->take_if_unpoisoned(out_member);
    salus_owned_drop(rwlock, 0);
    if (st == LockStatus::Ok && out_cell) {
        *static_cast<Cell*>(out_cell) = out_member.cell;
    }
    return static_cast<std::int32_t>(st);
}

void* salus_guard_cell(Object* guard) {
    auto* res = static_cast<GuardResource*>(guard->sync_resource.get());
    return res->cell_ptr();
}

void salus_guard_drop_old(Object* guard, void* old_cell) {
    if (!guard || !old_cell) return;
    auto* res = static_cast<GuardResource*>(guard->sync_resource.get());
    Member m;
    m.cell = *static_cast<Cell*>(old_cell);
    m.kind = res->payload_kind();
    release_member(m);
}

} // extern "C"
