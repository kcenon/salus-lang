#pragma once

#include "syntax.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <vector>

namespace salus::coop {

// 고정 풀이다. 기본 대기열은 유한 용량 FIFO다. 명시적 워커 프로필은
// 등급별 FIFO 레인 중에서 해당 워커의 순서대로 선택한다.
class CpuJobPool {
public:
    static constexpr unsigned max_workers = 64;
    // 어느 워커가 어떤 등급의 잡을 몇 번째로 가져갔는지 기록한다. 결과를 소비하는 제출 순서는 이 통계와 독립적이다.
    struct Claim {
        unsigned worker;     // 0부터 시작하는 물리 워커다.
        std::uint64_t order; // 설정된 풀에서 1부터 시작하는 가져가기 순번이다.
    };
    struct Job {
        std::uint64_t id;
        JobPriority priority;
        std::function<int(Claim)> body;
    };

    struct ExternalPoolOps {
        const char* (*backend_name)() = nullptr;
        std::int32_t (*create)(std::int32_t workers) = nullptr;
        std::int32_t (*create_ordered)(std::int32_t workers, const std::int32_t* priorities,
                                       const std::int32_t* counts) = nullptr;
        std::int32_t (*submit_with_claim)(std::int32_t handle, std::int32_t priority,
                                          void* ctx, std::int64_t* out_job_id) = nullptr;
        std::int32_t (*cancel_job)(std::int32_t handle, std::int64_t job_id) = nullptr;
        std::int32_t (*cancel_pending)(std::int32_t handle) = nullptr;
        std::int32_t (*peak_active)(std::int32_t handle) = nullptr;
        std::int64_t (*claims)(std::int32_t handle) = nullptr;
        std::int32_t (*queued_count)(std::int32_t handle) = nullptr;
        std::int32_t (*destroy)(std::int32_t handle) = nullptr;
        std::int32_t (*wait)(std::int32_t handle, std::int64_t job_id, std::int32_t* out_result) = nullptr;
    };

    static void set_external_backend(const ExternalPoolOps* ops) noexcept;
    static std::int32_t external_trampoline(void* ctx, std::uint32_t worker, std::uint64_t order) noexcept;
    static bool is_current_thread_worker() noexcept;
    static void yield_current_worker_for_awaited(unsigned worker);
    bool is_current_thread_own_worker() const noexcept;

    explicit CpuJobPool(unsigned workers, const WorkerPriorities& preferences = {}, bool enable_aging = false);
    ~CpuJobPool();
    CpuJobPool(const CpuJobPool&) = delete;
    CpuJobPool& operator=(const CpuJobPool&) = delete;

    std::future<int> submit(std::function<int()> body);
    // 완전한 배치와 현재 대기 중인 ID를 함께 게시한다. Future는 입력 순서를 따른다.
    std::vector<std::future<int>> submit_prioritized(std::uint64_t awaited, std::vector<Job> jobs);
    // 워커가 이미 가져간 잡과 큐에 남은 잡의 수명이 다르므로 미배정 콜백은 ID로 찾아 취소한다.
    void cancel_queued(std::uint64_t id);
    bool cancel_queued_if_pending(std::uint64_t id);
    // 재시작 가능하고 부작용 없는 커널만 안전 지점에서 이를 호출할 수 있다.
    void yield_for_awaited(unsigned worker);
    void cancel_pending() noexcept; // 종료 상태다. 가져가지 않은 콜백을 소멸시킨 뒤 소멸자에서 join한다.
    bool try_shut_down() noexcept;
    unsigned peak_active() const noexcept;
    std::uint64_t claims() const noexcept;
    std::size_t queued_count() noexcept;
    std::size_t external_retired_count() noexcept;

private:
    struct Impl;
    std::shared_ptr<Impl> load_impl() const noexcept;
    mutable std::mutex impl_mu_;
    std::shared_ptr<Impl> impl_;
};

} // namespace salus::coop
