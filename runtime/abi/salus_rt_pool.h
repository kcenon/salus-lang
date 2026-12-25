#ifndef SALUS_RT_POOL_H
#define SALUS_RT_POOL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Flat status codes for the Salus native runtime C ABI.
 * C++ exceptions must never unwind across any salus_rt_* symbol. */
enum salus_rt_status {
    SALUS_RT_OK = 0,
    SALUS_RT_ERR_INVALID = -1,
    SALUS_RT_ERR_FULL = -2,
    SALUS_RT_ERR_CLOSED = -3,
    SALUS_RT_ERR_PANIC = -4,
    SALUS_RT_ERR_NOT_FOUND = -5
};

/* Priority grades matching Salus JobPriority (High=0, Normal=1, Low=2). */
enum salus_rt_priority {
    SALUS_RT_PRIO_HIGH = 0,
    SALUS_RT_PRIO_NORMAL = 1,
    SALUS_RT_PRIO_LOW = 2
};

typedef int32_t (*salus_rt_pool_fn)(void* ctx);
typedef int32_t (*salus_rt_pool_claim_fn)(void* ctx, uint32_t worker_index, uint64_t claim_order);

/* Returns the active pool backend name ("standalone" or "kcenon::thread"). */
const char* salus_rt_pool_backend_name(void);

/* Creates a worker pool with 1..64 workers. Returns handle >= 1 or negative status. */
int32_t salus_rt_pool_create(int32_t workers);

/* Creates a worker pool with per-worker priority preferences (workers in 1..64).
 * worker_counts[w] specifies 1..3 preference grades (SALUS_RT_PRIO_*, no duplicates)
 * read sequentially from worker_priorities. */
int32_t salus_rt_pool_create_ordered(
    int32_t workers,
    const int32_t* worker_priorities,
    const int32_t* worker_counts);

/* Submits a callback job to the pool. Writes job id to *out_job_id on SALUS_RT_OK. */
int32_t salus_rt_pool_submit(
    int32_t handle,
    int32_t priority,
    salus_rt_pool_fn fn,
    void* ctx,
    int64_t* out_job_id);

/* Submits a callback job receiving (worker_index, claim_order). */
int32_t salus_rt_pool_submit_with_claim(
    int32_t handle,
    int32_t priority,
    salus_rt_pool_claim_fn fn,
    void* ctx,
    int64_t* out_job_id);

/* Waits for a submitted job and writes its return value to *out_result. */
int32_t salus_rt_pool_wait(int32_t handle, int64_t job_id, int32_t* out_result);

/* Cancels a still-queued job before execution starts (returns SALUS_RT_ERR_NOT_FOUND
 * if already dequeued/completed or unknown). */
int32_t salus_rt_pool_cancel_job(int32_t handle, int64_t job_id);

/* Dispatches a deterministic CPU compute step on a pool worker and waits for completion.
 * Deprecated: retained as a deterministic smoke/benchmark helper; prefer salus_rt_pool_submit,
 * salus_rt_pool_submit_with_claim, or Salus spawn_parallel for callable parallel jobs. */
int32_t salus_rt_pool_run_i32(
    int32_t handle,
    int32_t priority,
    int32_t payload,
    int32_t work_iters);

/* Cancels queued jobs and transitions the pool to closed state. */
int32_t salus_rt_pool_cancel_pending(int32_t handle);

/* Returns current queued job count, or negative status on invalid handle. */
int32_t salus_rt_pool_queued_count(int32_t handle);

/* Returns peak concurrent active workers, or negative status on invalid handle. */
int32_t salus_rt_pool_peak_active(int32_t handle);

/* Returns total claimed jobs, or negative status on invalid handle. */
int64_t salus_rt_pool_claims(int32_t handle);

/* Synchronously joins pool workers, destroys the pool, and releases its handle slot.
 * Returns SALUS_RT_ERR_INVALID without removing the pool if called from a worker
 * thread belonging to that pool. */
int32_t salus_rt_pool_destroy(int32_t handle);

#ifdef __cplusplus
}
#endif

#endif /* SALUS_RT_POOL_H */
