#include "jpeg_ls_jobs.hpp"
#include "task_runtime.hpp"

#include <charls/charls.h>
#include <charls/version.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <mutex>
#include <numeric>
#include <optional>
#include <stdexcept>
#include <string_view>

using jpeg_ls_review::DecodeJob;
using salus::coop::StackTasks;
using enum salus::JobPriority;
using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;

namespace {
static_assert(std::array{CHARLS_VERSION_MAJOR, CHARLS_VERSION_MINOR, CHARLS_VERSION_PATCH} >= std::array{2, 4, 5},
              "The JPEG-LS comparison requires CharLS 2.4.5 or newer");
constexpr unsigned side = 256;
constexpr unsigned sample_count = side * side;
struct Frame {
    std::vector<std::uint8_t> encoded;
    std::vector<std::uint16_t> original;
    int bright;
};

std::vector<std::uint8_t> read_bytes(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("cannot open " + path.string());
    std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(in), {}};
    if (in.bad()) throw std::runtime_error("cannot read " + path.string());
    return bytes;
}

int bright_pixels(const std::vector<std::uint16_t>& pixels) {
    return static_cast<int>(std::count_if(pixels.begin(), pixels.end(), [](auto value) { return value >= 2048; }));
}

std::vector<std::uint8_t> encode(const std::vector<std::uint16_t>& pixels, int near_lossless) {
    charls::jpegls_encoder encoder;
    encoder.frame_info({side, side, 12, 1}).near_lossless(near_lossless);
    std::vector<std::uint8_t> output(encoder.estimated_destination_size());
    encoder.destination(output);
    const auto size = encoder.encode(pixels);
    output.resize(size);
    return output;
}

std::vector<Frame> load_frames(const fs::path& corpus, unsigned count) {
    // The P5 raster in the pinned 12-bit conformance pair is big-endian.
    constexpr std::string_view header = "P5\n256 256\n4095\n";
    const auto pgm = read_bytes(corpus / "test16.pgm");
    if (pgm.size() != header.size() + 2 * sample_count || !std::equal(header.begin(), header.end(), pgm.begin()))
        throw std::runtime_error("expected the 256x256 12-bit test16.pgm reference");
    std::vector<Frame> frames(count);
    for (unsigned i = 0; i < count; ++i) {
        auto& frame = frames[i];
        frame.original.resize(sample_count);
        for (unsigned j = 0; j < sample_count; ++j) {
            const auto offset = header.size() + 2 * ((j + i * 257) % sample_count);
            const unsigned value = pgm[offset] * 256u + pgm[offset + 1];
            if (value > 4095) throw std::runtime_error("PGM sample exceeds 12 bits");
            frame.original[j] = static_cast<std::uint16_t>((value + 19 * i) % 4096);
        }
        frame.encoded = i == 0 ? read_bytes(corpus / "t16e0.jls") : encode(frame.original, 0);
        frame.bright = bright_pixels(frame.original);
    }
    return frames;
}

struct PixelMismatch : std::runtime_error { using runtime_error::runtime_error; };
struct FrameMismatch : std::runtime_error { using runtime_error::runtime_error; };

int decode(const Frame& frame, bool compare_pixels) {
    const charls::jpegls_decoder decoder(frame.encoded, true);
    const auto& info = decoder.frame_info();
    if (info.width != side || info.height != side || info.component_count != 1 || info.bits_per_sample != 12 ||
        decoder.near_lossless() != 0 || decoder.destination_size() != 2 * sample_count)
        throw FrameMismatch("expected a single-component, lossless 12-bit JPEG-LS frame");
    std::vector<std::uint16_t> pixels(sample_count);
    decoder.decode(pixels);
    if (compare_pixels && pixels != frame.original) throw PixelMismatch("decoded pixels differ from the PGM reference");
    return bright_pixels(pixels);
}

// Used only in the untimed full-pixel check. Its mutex is never acquired in a measured run.
struct Overlap {
    explicit Overlap(std::size_t jobs) : first_ms(jobs, -1) {}
    std::mutex mutex;
    unsigned active = 0, peak = 0;
    Clock::time_point start = Clock::now();
    std::vector<double> first_ms;
    struct Entry {
        Overlap& probe;
        Entry(Overlap& p, std::size_t index) : probe(p) {
            const auto now = Clock::now();
            std::lock_guard lock(probe.mutex);
            auto& first = probe.first_ms.at(index);
            if (first < 0) first = std::chrono::duration<double, std::milli>(now - probe.start).count();
            ++probe.active;
            probe.peak = std::max(probe.peak, probe.active);
        }
        ~Entry() {
            std::lock_guard lock(probe.mutex);
            --probe.active;
        }
    };
};

struct Batch {
    std::vector<DecodeJob> jobs;
    std::vector<int> expected;
    std::size_t encoded_bytes = 0;
};

Batch batch(const std::vector<Frame>& frames, unsigned count, unsigned grain, Overlap* probe = nullptr) {
    constexpr std::array grades{Low, Normal, High};
    Batch result;
    for (unsigned first = 0; first < count; first += grain) {
        const unsigned end = std::min(first + grain, count);
        std::size_t bytes = 0;
        int expected = 0;
        for (unsigned i = first; i < end; ++i) {
            bytes += frames[i].encoded.size();
            expected += frames[i].bright;
        }
        const auto subtotal = [&frames, first, end, probe] {
            int bright = 0;
            for (unsigned i = first; i < end; ++i) {
                salus::coop::poll_pool_job();
                bright += decode(frames[i], probe != nullptr);
            }
            return bright;
        };
        const auto index = result.jobs.size();
        result.jobs.push_back({grades[index % grades.size()], bytes, [subtotal, probe, index] {
            if (!probe) return subtotal();
            Overlap::Entry active(*probe, index);
            return subtotal();
        }});
        result.expected.push_back(expected);
        result.encoded_bytes += bytes;
    }
    return result;
}

salus::WorkerPriorities worker_orders(unsigned workers) {
    if (workers == 1) return {{Low, Normal, High}};
    salus::WorkerPriorities orders{{High, Normal}, {Low, Normal}};
    if (workers == 4) {
        orders.push_back({Normal, High});
        orders.push_back({Normal, Low});
    }
    return orders;
}

struct Scenario { std::string_view backend; unsigned workers; };
constexpr Scenario scenarios[] = {
    {"direct", 0}, {"salus", 0}, {"salus", 1}, {"salus", 2}, {"salus", 4},
    {"salus-ordered", 1}, {"salus-ordered", 2}, {"salus-ordered", 4},
    {"upstream-typed", 1}, {"upstream-typed", 2}, {"upstream-typed", 4}
};

std::vector<int> run(Scenario scenario, const std::vector<DecodeJob>& jobs) {
    if (scenario.backend == "upstream-typed") return jpeg_ls_review::decode_upstream(jobs, worker_orders(scenario.workers));
    std::vector<int> results;
    results.reserve(jobs.size());
    if (scenario.backend == "direct") {
        for (const auto& job : jobs) results.push_back(job.decode());
        return results;
    }
    salus::RunOptions options;
    options.job_workers = scenario.workers;
    if (scenario.backend == "salus-ordered") options.worker_priorities = worker_orders(scenario.workers);
    const salus::Position pos{1, 1};
    StackTasks::run(options, {}, pos, [&] {
        const auto scope = StackTasks::open(pos);
        for (const auto& job : jobs)
            StackTasks::spawn_job(scope, job.decode, pos, job.priority, job.encoded_bytes, true);
        for (std::size_t i = 0; i < jobs.size(); ++i) results.push_back(StackTasks::next_job(scope, pos));
        StackTasks::join(scope, pos);
        if (!StackTasks::close(scope, pos)) throw std::runtime_error("JPEG-LS scope expired");
        return 0;
    });
    return results;
}

void check_failures(const std::vector<Frame>& frames) {
    // The corrupted frame is surrounded by valid work. Flipping a low oracle bit preserves its bright count.
    std::vector<Frame> truncated(frames.begin(), frames.begin() + 3), wrong_pixels = truncated, near = truncated;
    truncated[1].encoded.resize(1); // Incomplete start-of-image marker.
    wrong_pixels[1].original[0] ^= 1;
    near[1].encoded = encode(near[1].original, 2);
    for (auto scenario : scenarios) {
        Overlap probe(3);
        try {
            run(scenario, batch(truncated, 3, 1, &probe).jobs);
            throw std::runtime_error("truncated codestream was accepted");
        } catch (const charls::jpegls_error&) {}
        try {
            run(scenario, batch(near, 3, 1, &probe).jobs);
            throw std::runtime_error("near-lossless stream accepted as lossless");
        } catch (const FrameMismatch&) {}
        try {
            run(scenario, batch(wrong_pixels, 3, 1, &probe).jobs);
            throw std::runtime_error("incorrect reference pixel was accepted");
        } catch (const PixelMismatch&) {}
        if (probe.active) throw std::runtime_error("decode still active after error propagation");
    }
    std::atomic_bool ran{false};
    const auto mark = [&] { ran.store(true); return 0; };
    try {
        // Low could run, but a later Normal job has no eligible worker. The backlog must be rejected before start.
        jpeg_ls_review::decode_upstream({{Low, 0, mark}, {Normal, 0, mark}}, {{Low}});
        throw std::runtime_error("typed pool accepted a batch with an uncovered grade");
    } catch (const std::invalid_argument& error) {
        if (std::string_view(error.what()) != "no worker accepts a submitted grade") throw;
    }
    if (ran.load()) throw std::runtime_error("part of a rejected backlog ran");
}

double percentile(const std::vector<double>& sorted, std::size_t pct) {
    return sorted[(sorted.size() * pct + 99) / 100 - 1];
}

void compare(const std::vector<Frame>& frames, unsigned count, unsigned grain, unsigned repeats) {
    constexpr auto n = std::size(scenarios);
    std::array<unsigned, n> peaks{};
    std::array<std::vector<double>, n> times;
    std::array<std::array<std::optional<double>, 3>, n> first_p95{};
    const auto measured = batch(frames, count, grain);
    for (std::size_t i = 0; i < n; ++i) {
        Overlap probe(measured.jobs.size());
        const auto audit = batch(frames, count, grain, &probe);
        probe.start = Clock::now();
        if (run(scenarios[i], audit.jobs) != measured.expected || probe.active || !probe.peak ||
            probe.peak > std::max(1u, scenarios[i].workers))
            throw std::runtime_error("wrong ordered subtotals or worker count");
        peaks[i] = probe.peak;
        std::array<std::vector<double>, 3> starts;
        for (std::size_t j = 0; j < audit.jobs.size(); ++j) {
            if (probe.first_ms[j] < 0) throw std::runtime_error("missing decode start");
            starts[static_cast<std::size_t>(audit.jobs[j].priority)].push_back(probe.first_ms[j]);
        }
        for (std::size_t grade = 0; grade < starts.size(); ++grade) {
            std::sort(starts[grade].begin(), starts[grade].end());
            if (!starts[grade].empty()) first_p95[i][grade] = percentile(starts[grade], 95);
        }
    }
    for (unsigned round = 0; round < repeats; ++round) {
        for (std::size_t j = 0; j < n; ++j) {
            const auto i = (round + j) % n;
            const auto start = Clock::now();
            const auto results = run(scenarios[i], measured.jobs);
            const std::chrono::duration<double, std::milli> elapsed = Clock::now() - start;
            if (results != measured.expected) throw std::runtime_error("wrong decoded subtotal in a measured run");
            times[i].push_back(elapsed.count());
        }
    }
    if (!repeats) return;
    for (std::size_t i = 0; i < n; ++i) {
        auto& samples = times[i];
        std::sort(samples.begin(), samples.end());
        std::cout << count << ',' << grain << ',' << measured.jobs.size() << ',' << scenarios[i].backend << ','
                  << scenarios[i].workers << ',' << measured.encoded_bytes << ','
                  << std::accumulate(measured.expected.begin(), measured.expected.end(), 0) << ',' << peaks[i] << ','
                  << repeats << ',' << percentile(samples, 50) << ',' << percentile(samples, 95);
        for (auto first : first_p95[i]) {
            std::cout << ',';
            if (first) std::cout << *first;
        }
        std::cout << '\n';
    }
}
} // namespace

int main(int argc, char** argv) try {
    if (argc != 2 && argc != 3) throw std::invalid_argument("usage: salus_jpegls_review CONFORMANCE_DIR [REPEATS|--check]");
    unsigned repeats = 11;
    if (argc == 3) {
        std::string_view value = argv[2];
        if (value == "--check") repeats = 0;
        else {
            const auto end = value.data() + value.size();
            const auto parsed = std::from_chars(value.data(), end, repeats);
            if (parsed.ec != std::errc{} || parsed.ptr != end || !repeats)
                throw std::invalid_argument("repeats must be a positive integer");
        }
    }
    const auto frames = load_frames(argv[1], 65);
    check_failures(frames);
    if (repeats)
        std::cout << "frames,frames_per_job,jobs,backend,workers,encoded_bytes,bright_pixels,peak_active,runs,p50_ms,p95_ms,"
                     "low_start_p95_ms,normal_start_p95_ms,high_start_p95_ms\n"
                  << std::fixed << std::setprecision(3);
    for (unsigned count : {9u, 65u})
        for (unsigned grain : {1u, 8u}) compare(frames, count, grain, repeats);
    if (!repeats) std::cout << "JPEG-LS: 44 configurations passed full-pixel checks; codec and pixel errors propagated\n";
} catch (const salus::Diagnostic& error) {
    std::cerr << error.code << ": " << error.message << '\n';
    return 1;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
