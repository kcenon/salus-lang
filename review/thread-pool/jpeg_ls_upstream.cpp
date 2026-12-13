#include "jpeg_ls_jobs.hpp"

#include <kcenon/thread/core/typed_thread_pool.h>
#include <kcenon/thread/core/typed_thread_worker.h>
#include <kcenon/thread/impl/typed_pool/callback_typed_job.h>

#include <array>
#include <chrono>
#include <future>
#include <memory>
#include <stdexcept>

namespace jpeg_ls_review {
namespace {
using namespace kcenon::thread;

job_types grade(salus::JobPriority priority) {
    static constexpr std::array map{job_types::Background, job_types::Batch, job_types::RealTime};
    return map.at(static_cast<std::size_t>(priority));
}

void check(const kcenon::common::VoidResult& result) {
    if (result.is_err()) throw std::runtime_error("thread_system: " + result.error().message);
}
} // namespace

// Salus 잡의 등급을 비교 대상 풀의 등급으로 매핑한다. 결과를 원래 제출 순서에 돌려 같은 프레임끼리 대조한다.
std::vector<int> decode_upstream(const std::vector<DecodeJob>& jobs, const salus::WorkerPriorities& orders) {
    auto pool = std::make_shared<typed_thread_pool>();
    std::array<bool, 3> covered{};
    for (const auto& order : orders) {
        if (order.empty()) throw std::invalid_argument("worker accepts no grade");
        std::vector<job_types> kinds;
        for (const auto priority : order) {
            kinds.push_back(grade(priority));
            covered.at(static_cast<std::size_t>(priority)) = true;
        }
        check(pool->enqueue(std::make_unique<typed_thread_worker>(std::move(kinds))));
    }
    if (jobs.empty()) return {};
    std::vector<std::future<int>> futures;
    auto queue = pool->get_job_queue();
    for (const auto& job : jobs) {
        if (!covered.at(static_cast<std::size_t>(job.priority)))
            throw std::invalid_argument("no worker accepts a submitted grade");
        auto task = std::make_shared<std::packaged_task<int()>>(job.decode);
        futures.push_back(task->get_future());
        check(queue->enqueue(std::make_unique<callback_typed_job>([task] {
            (*task)();
            return kcenon::common::ok();
        }, grade(job.priority))));
    }
    check(pool->start());
    std::vector<int> output;
    try {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        for (auto& result : futures) {
            if (result.wait_until(deadline) != std::future_status::ready)
                throw std::runtime_error("typed worker did not settle its JPEG-LS job");
            output.push_back(result.get());
        }
    } catch (...) {
        (void)pool->stop(true);
        throw;
    }
    check(pool->stop(false));
    return output;
}
} // namespace jpeg_ls_review
