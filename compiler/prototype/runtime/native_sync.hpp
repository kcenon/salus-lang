#pragma once

#include "native_object.hpp"

#include <cstdint>

extern "C" {

salus::native::Object* salus_mutex_new(std::int32_t kind, std::int32_t line, std::int32_t col);
void* salus_mutex_cell(salus::native::Object* mutex);
std::int32_t salus_mutex_lock(salus::native::Object* mutex, std::int32_t is_try,
                              salus::native::Object** out_guard,
                              const char* source, std::int32_t line, std::int32_t col);
std::int32_t salus_mutex_is_poisoned(salus::native::Object* mutex);
void salus_mutex_clear_poison(salus::native::Object* mutex);
std::int32_t salus_mutex_into_inner(salus::native::Object* mutex, void* out_cell);

salus::native::Object* salus_rwlock_new(std::int32_t kind, std::int32_t line, std::int32_t col);
void* salus_rwlock_cell(salus::native::Object* rwlock);
std::int32_t salus_rwlock_acquire(salus::native::Object* rwlock, std::int32_t mode,
                                 salus::native::Object** out_guard,
                                 const char* source, std::int32_t line, std::int32_t col);
std::int32_t salus_rwlock_is_poisoned(salus::native::Object* rwlock);
void salus_rwlock_clear_poison(salus::native::Object* rwlock);
std::int32_t salus_rwlock_into_inner(salus::native::Object* rwlock, void* out_cell);

void* salus_guard_cell(salus::native::Object* guard);
void salus_guard_drop_old(salus::native::Object* guard, void* old_cell);

} // extern "C"
