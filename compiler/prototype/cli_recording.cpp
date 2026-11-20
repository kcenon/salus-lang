#include "cli_recording.hpp"

#include "analysis.hpp"
#include "cli_file.hpp"
#include "mir.hpp"

#include <exception>
#include <iostream>
#include <sstream>

namespace salus::cli {
namespace {

// 외부 파일 또는 기록이 보유한 입력을 선택한다. 실행 전에 입력 지문을 비교해야 다른 데이터에 과거 스케줄을 적용하는 일을 막을 수 있다.
std::string playback_input(const replay::Recording& r, const std::optional<std::string>& file) {
    std::string bytes;
    if (file) {
        std::ifstream in;
        if (!open_binary(in, *file)) throw replay::RecordError("cannot read replay input file");
        bytes.resize(r.input_size);
        if (!in.read(bytes.data(), static_cast<std::streamsize>(bytes.size())))
            throw replay::RecordError("replay input has changed");
    } else if (r.embedded_input) bytes = *r.embedded_input;
    else if (r.input_size) throw replay::RecordError("replay requires --input FILE with the original consumed bytes");
    if (replay::input_digest(r.identity.source, bytes) != r.identity.input)
        throw replay::RecordError("replay input has changed");
    return bytes;
}

} // namespace

mir::Module lower_linked(const Program& program, const std::vector<modules::File>& files, bool debug) {
    auto module = mir::lower(program, debug);
    if (files.size() > 1) for (const auto& file : files) module.sources.push_back(file.path);
    return module;
}

void check_replay_sources(const replay::Recording& r, const std::vector<modules::File>& files) {
    bool same = r.sources.empty() ? files.size() == 1 : files.size() == r.sources.size();
    for (std::size_t i = 0; same && i < r.sources.size(); ++i)
        same = files[i].module == r.sources[i].module && replay::source_digest(files[i].text) == r.sources[i].digest;
    if (!same || modules::digest(files) != r.identity.source) throw replay::RecordError("replay source has changed");
}

// 소스와 실행 중 소비한 입력, 태스크 선택을 같은 실행의 증거로 묶는다. 재생 경로도 여기서 같은 입력 조건을 거친다.
void recorded_run(const Program& program, const std::vector<modules::File>& files,
                  const std::optional<std::string>& destination, replay::Recording* playback,
                  const std::optional<std::string>& input_file, bool embed, bool mir,
                  bool debug, bool editor, std::ostream* hits, RunOptions options) {
    const auto& path = files.front().path;
    const auto& source = files.front().text;
    replay::Recording fresh;
    auto& r = playback ? *playback : fresh;
    std::ifstream fixture;
    std::istringstream replay_input;
    std::istream* input = &std::cin;
    coop::ScheduleTape tape;
    if (playback) {
        options.child_first = r.child_first;
        options.newest_first = r.newest_first;
        tape = coop::ScheduleTape(std::move(r.events));
        replay_input.str(playback_input(r, input_file));
        input = &replay_input;
    } else {
        if (input_file) {
            if (!open_binary(fixture, *input_file)) throw replay::RecordError("cannot read program input file");
            input = &fixture;
        }
        replay::prepare_recording(*destination);
        r.source_path = std::filesystem::absolute(path).string();
        // 파일이 하나면 modules::digest는 source_digest와 같으므로 v1 기록의 지문은 이전 판과 같다.
        r.identity.source = modules::digest(files);
        if (files.size() > 1)
            for (const auto& file : files) r.sources.push_back({file.module, replay::source_digest(file.text)});
        r.child_first = options.child_first;
        r.newest_first = options.newest_first;
        r.mir = mir;
    }

    replay::CaptureInput capture(input->rdbuf());
    std::istream observed(&capture);
    observed.tie(&std::cout); // 프로그램이 입력을 기다리며 블록되기 전에 대화형 프롬프트가 보인다.
    options.input = &observed;
    options.tape = &tape;
    std::optional<int> result;
    std::optional<replay::Recording::Failure> failure;
    std::exception_ptr panic;
    try {
        if (mir) {
            auto module = lower_linked(program, files, debug);
            if (options.task_trace) module.tasks = true;
            if (debug) {
                if (!mir::debug(module, path, source, editor, std::cout, std::cerr, hits, options, &result,
                                playback != nullptr, playback ? nullptr : &r.reloads)) {
                    if (playback) return;
                    r.interrupted = true;
                }
            } else result = mir::run(module, std::cout, std::cerr, hits, options);
        } else result = detail::execute_checked(detail::analyze(program), std::cout, std::cerr, options);
    } catch (const Diagnostic& diagnostic) {
        if (diagnostic.code != "E_RUNTIME") throw;
        failure = replay::Recording::Failure{diagnostic.pos.file, static_cast<std::uint32_t>(diagnostic.pos.line),
                                             static_cast<std::uint32_t>(diagnostic.pos.column)};
        panic = std::current_exception();
    }

    tape.finish();
    const auto& bytes = capture.bytes();
    const auto input_hash = replay::input_digest(r.identity.source, bytes);
    if (playback) {
        if (input_hash != r.identity.input || failure != r.failure || result != r.result)
            throw replay::RecordError("replay input consumption or outcome differs from the recording");
    } else {
        r.input_size = static_cast<std::uint32_t>(bytes.size());
        r.identity.input = input_hash;
        if (embed) r.embedded_input = bytes;
        r.events = std::move(tape).take_events();
        r.failure = failure;
        r.result = result;
        replay::save_recording(*destination, r);
    }
    if (panic) std::rethrow_exception(panic);
}

} // namespace salus::cli
