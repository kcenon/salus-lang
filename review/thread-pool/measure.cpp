// 업스트림 C++ 풀을 독립적으로 검토한다. 행은 합성 데이터이며 서로 독립적이다.
#include <kcenon/thread/core/job_queue.h>
#include <kcenon/thread/core/thread_pool.h>
#include <kcenon/thread/core/thread_pool_builder.h>
#include <kcenon/thread/core/thread_worker.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <exception>
#include <future>
#include <iomanip>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using kcenon::thread::job_queue;
using kcenon::thread::thread_pool;
using kcenon::thread::thread_pool_builder;
using kcenon::thread::thread_worker;
using Clock = std::chrono::steady_clock;

constexpr unsigned rows = 16384;
constexpr unsigned trials = 21;

std::uint64_t subtotal(unsigned begin, unsigned end, std::uint64_t seed) {
    std::uint64_t sum = 0;
    for (unsigned i = begin; i < end; ++i) {
        std::uint64_t x = seed + i;
        for (unsigned step = 0; step < 128; ++step) {
            x ^= x >> 29;
            x *= UINT64_C(0x9E3779B185EBCA87);
        }
        sum += x;
    }
    return sum;
}

std::shared_ptr<thread_pool> start_pool(unsigned workers, unsigned capacity) {
    auto queue = std::make_shared<job_queue>(capacity);
    auto pool = std::make_shared<thread_pool>("salus-review", queue);
    for (unsigned i = 0; i < workers; ++i) {
        auto added = pool->enqueue(std::make_unique<thread_worker>());
        if (added.is_err()) throw std::runtime_error(added.error().message);
    }
    auto result = pool->start();
    if (result.is_err()) throw std::runtime_error(result.error().message);
    if (pool->get_job_queue() != queue || queue->get_max_size() != capacity)
        throw std::runtime_error("active queue differs from the configured bounded queue");
    return pool;
}

void stop_pool(thread_pool& pool) {
    auto result = pool.stop();
    if (result.is_err()) throw std::runtime_error(result.error().message);
}

void report_builder_capacity() {
    auto pool = thread_pool_builder("salus-builder-check")
                    .with_workers(1)
                    .with_queue(std::make_shared<job_queue>(1))
                    .build();
    auto result = pool->start();
    if (result.is_err()) throw std::runtime_error(result.error().message);
    auto capacity = pool->get_job_queue()->get_max_size();
    std::cerr << "builder_capacity requested=1 active="
              << (capacity ? std::to_string(*capacity) : "unbounded") << '\n';
    stop_pool(*pool);
}

// 작업 하나가 유일한 큐 슬롯을 채울 때까지 유일한 워커를 붙잡아 둔다.
// 대기열을 채운 상태에서 추가 작업의 수용 여부를 실제로 관찰한다. 설정에 쓴 용량과 실효 제한을 구별하기 위한 시험이다.
void check_bounded_admission() {
    std::promise<void> started;
    auto started_signal = started.get_future();
    auto pool = start_pool(1, 1);
    std::promise<void> release;
    auto gate = release.get_future().share();
    auto running = pool->submit([&started, gate] {
        started.set_value();
        gate.wait();
    });
    if (started_signal.wait_for(std::chrono::seconds(5)) != std::future_status::ready)
        throw std::runtime_error("worker did not start");
    auto queued = pool->submit([] { return 2; });
    auto overflow = pool->submit([] { return 3; });
    const bool immediate = overflow.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    release.set_value();
    running.get();
    if (queued.get() != 2 || !immediate)
        throw std::runtime_error("bounded admission did not preserve the queued job");
    bool rejected = false;
    try {
        overflow.get();
    } catch (const std::runtime_error& error) {
        rejected = std::string_view(error.what()).find("Job queue is full") != std::string_view::npos;
    }
    if (!rejected) throw std::runtime_error("expected queue-full rejection");
    stop_pool(*pool);
}

// 같은 계산 구간을 잡 크기만 바꿔 나누고 부분 결과를 더한다. 분할 횟수와 무관하게 검산값은 같아야 한다.
std::uint64_t batch(thread_pool& pool, unsigned grain, std::uint64_t seed) {
    std::vector<std::future<std::uint64_t>> results;
    results.reserve((rows + grain - 1) / grain);
    for (unsigned begin = 0; begin < rows; begin += grain) {
        const unsigned end = std::min(begin + grain, rows);
        results.push_back(pool.submit([begin, end, seed] { return subtotal(begin, end, seed); }));
    }
    std::uint64_t sum = 0;
    for (auto& result : results) sum += result.get();
    return sum;
}

int main() try {
    report_builder_capacity();
    check_bounded_admission();
    auto one = start_pool(1, rows);
    auto four = start_pool(4, rows);
    struct Scenario { unsigned workers, grain; thread_pool* pool; };
    const std::array<Scenario, 5> scenarios{{
        {0, rows, nullptr}, {1, 1, one.get()}, {1, 128, one.get()},
        {4, 1, four.get()}, {4, 128, four.get()}
    }};
    std::array<std::vector<double>, scenarios.size()> samples;
    constexpr std::uint64_t first_seed = 20261120;
    std::array<std::uint64_t, trials + 1> expected;
    for (unsigned round = 0; round <= trials; ++round)
        expected[round] = subtotal(0, rows, first_seed + round);
    std::uint64_t checksum = 0;
    for (unsigned round = 0; round <= trials; ++round) {
        const auto seed = first_seed + round;
        for (unsigned i = 0; i < scenarios.size(); ++i) {
            const unsigned slot = (round + i) % scenarios.size();
            const auto& scenario = scenarios[slot];
            const auto start = Clock::now();
            const auto sum = scenario.pool
                ? batch(*scenario.pool, scenario.grain, seed)
                : subtotal(0, rows, seed);
            const auto elapsed = std::chrono::duration<double, std::milli>(Clock::now() - start);
            if (sum != expected[round]) throw std::runtime_error("checksum mismatch");
            if (round > 0) samples[slot].push_back(elapsed.count());
        }
        checksum += expected[round];
    }
    stop_pool(*one);
    stop_pool(*four);

    std::cout << "workers,rows_per_job,submitted_jobs,p50_ms,p95_ms,checksum\n"
              << std::fixed << std::setprecision(3);
    for (unsigned i = 0; i < scenarios.size(); ++i) {
        const auto& scenario = scenarios[i];
        auto& times = samples[i];
        std::sort(times.begin(), times.end());
        const unsigned jobs = scenario.pool ? (rows + scenario.grain - 1) / scenario.grain : 0;
        std::cout << scenario.workers << ',' << scenario.grain << ',' << jobs << ','
                  << times[trials / 2] << ',' << times[(95 * trials + 99) / 100 - 1] << ','
                  << checksum << '\n';
    }
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
