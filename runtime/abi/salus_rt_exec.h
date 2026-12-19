#ifndef SALUS_RT_EXEC_H
#define SALUS_RT_EXEC_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Flat status codes for the cooperative stackless async executor C ABI.
 * C++ exceptions must never unwind across any salus_rt_exec_* or waker symbol. */
enum salus_rt_exec_status {
    SALUS_RT_EXEC_OK = 0,
    SALUS_RT_EXEC_ERR_INVALID = -1,
    SALUS_RT_EXEC_ERR_FULL = -2,
    SALUS_RT_EXEC_ERR_CLOSED = -3,
    SALUS_RT_EXEC_ERR_NOT_FOUND = -4,
    SALUS_RT_EXEC_ERR_PANIC = -5
};

/* Poll outcome returned by stackless coroutine frame poll functions. */
enum salus_rt_poll_status {
    SALUS_RT_POLL_READY = 0,
    SALUS_RT_POLL_PENDING = 1,
    SALUS_RT_POLL_CANCELLED = 2,
    SALUS_RT_POLL_PANIC = 3
};

typedef struct salus_rt_waker salus_rt_waker;

typedef struct salus_rt_poll_context {
    salus_rt_waker* waker;
    uint64_t task_id;
    int32_t exec_handle;
} salus_rt_poll_context;

typedef int32_t (*salus_rt_poll_fn)(void* frame, salus_rt_poll_context* cx);
typedef void (*salus_rt_drop_fn)(void* frame);

/* Returns the active executor backend name ("standalone" or "kcenon::thread"). */
const char* salus_rt_exec_backend_name(void);

/* Creates an executor with `workers` in 0..64.
 * workers = 0 creates a single-thread local poller (all tasks run on the caller).
 * workers in 1..64 runs Send tasks across fixed OS workers plus a caller-pinned LocalSet.
 * Returns handle >= 1 or negative salus_rt_exec_status. */
int32_t salus_rt_exec_create(int32_t workers);

/* Spawns a non-Send task pinned strictly to the LocalSet caller thread. */
int32_t salus_rt_exec_spawn_local(
    int32_t handle,
    salus_rt_poll_fn poll,
    salus_rt_drop_fn drop,
    void* frame,
    uint64_t* out_task_id);

/* Spawns a Send task eligible for work-stealing dispatch across worker threads
 * (or the caller thread when workers == 0). */
int32_t salus_rt_exec_spawn_send(
    int32_t handle,
    salus_rt_poll_fn poll,
    salus_rt_drop_fn drop,
    void* frame,
    uint64_t* out_task_id);

/* Idempotently wakes the associated task in a thread-safe lock-free transition. */
void salus_rt_waker_wake(salus_rt_waker* waker);

/* Retains/clones a waker handle so external threads or I/O callbacks can wake safely. */
salus_rt_waker* salus_rt_waker_clone(const salus_rt_waker* waker);

/* Releases a cloned waker handle (no-op on NULL). */
void salus_rt_waker_drop(salus_rt_waker* waker);

/* Runs the LocalSet (and Send tasks if workers == 0) until all spawned tasks complete
 * (including waiting for background Send workers to finish). Writes completed task count
 * to *out_completed if non-NULL. */
int32_t salus_rt_exec_run_until_idle(int32_t handle, uint64_t* out_completed);

/* Returns the configured Send OS worker thread count (0..64), or negative status. */
int32_t salus_rt_exec_worker_count(int32_t handle);

/* Returns the current number of uncompleted (live) tasks, or negative status. */
int32_t salus_rt_exec_live_tasks(int32_t handle);

/* Stops workers, joins worker threads, drops any remaining uncompleted frames, and
 * releases the executor handle. */
int32_t salus_rt_exec_destroy(int32_t handle);

#ifdef __cplusplus
}
#endif

#endif /* SALUS_RT_EXEC_H */
