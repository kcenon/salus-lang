#include "cpu_job_pool.hpp"

#include <stdexcept>
#include <utility>

namespace salus::coop {

CpuJobPool::CpuJobPool(unsigned workers) {
    if (workers < 1 || workers > max_workers) throw std::invalid_argument("CpuJobPool needs 1 to 64 workers");
    slots_.resize(workers);
    threads_.reserve(workers);
    try {
        while (threads_.size() < workers) threads_.emplace_back(&CpuJobPool::work, this);
    } catch (...) {
        shut_down();
        throw;
    }
}

CpuJobPool::~CpuJobPool() { shut_down(); }

void CpuJobPool::shut_down() noexcept {
    cancel_pending();
    for (std::thread& thread : threads_) thread.join();
}

std::future<int> CpuJobPool::submit(Body body) {
    if (!body) throw std::invalid_argument("CpuJobPool::submit needs a job body");
    auto job = std::make_unique<Handoff>();
    job->task = std::packaged_task<int(Body&)>([this](Body& claimed) { return run(claimed); });
    job->body = std::move(body);
    std::future<int> result = job->task.get_future();
    {
        std::lock_guard lock(mutex_);
        if (closed_) throw std::logic_error("CpuJobPool::submit after cancel_pending");
        if (queued_ == slots_.size()) throw std::length_error("CpuJobPool handoff queue is full");
        slots_[(head_ + queued_) % slots_.size()] = std::move(job);
        ++queued_;
    }
    wake_.notify_one();
    return result;
}

void CpuJobPool::cancel_pending() noexcept {
    std::vector<std::unique_ptr<Handoff>> discarded;
    {
        std::lock_guard lock(mutex_);
        closed_ = true;
        discarded.swap(slots_); // Destroy unclaimed callbacks outside the lock.
        head_ = queued_ = 0;
    }
    wake_.notify_all();
}

unsigned CpuJobPool::peak_active() const noexcept { return peak_.load(); }

void CpuJobPool::work() noexcept {
    std::unique_lock lock(mutex_);
    for (;;) {
        wake_.wait(lock, [this] { return closed_ || queued_ != 0; });
        if (closed_) return;
        std::unique_ptr<Handoff> job = std::move(slots_[head_]);
        head_ = (head_ + 1) % slots_.size();
        --queued_;
        if (++active_ > peak_.load()) peak_.store(active_);
        lock.unlock();
        job->task(job->body);
        job.reset();
        lock.lock();
    }
}

// Finish cleanup before packaged_task makes the result or exception observable.
int CpuJobPool::run(Body& body) {
    struct Leave {
        CpuJobPool& pool;
        Body& body;
        ~Leave() {
            body = nullptr;
            std::lock_guard lock(pool.mutex_);
            --pool.active_;
        }
    } leave{*this, body};
    return body();
}

} // namespace salus::coop
