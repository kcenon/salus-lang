#include "cli_recording.hpp"

#include "analysis.hpp"
#include "cli_file.hpp"
#include "mir.hpp"

#include <exception>
#include <functional>
#include <iostream>
#include <optional>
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

std::string native_template(const std::vector<modules::File>& files, const RunOptions& options, bool returns_i32) {
    replay::Recording r;
    r.source_path = std::filesystem::absolute(files.front().path).string();
    r.identity.source = modules::digest(files);
    r.identity.input = replay::input_digest(r.identity.source, ""); // 실행 파일이 소비한 입력으로 바꾼다.
    if (files.size() > 1)
        for (const auto& file : files) r.sources.push_back({file.module, replay::source_digest(file.text)});
    r.child_first = options.child_first;
    r.newest_first = options.newest_first;
    r.native = true;
    return replay::encode_native_template(r, returns_i32);
}

// 소스와 실행 중 소비한 입력, 태스크 선택을 같은 실행의 증거로 묶는다. 재생 경로도 여기서 같은 입력 조건을 거친다.
void recorded_run(const Program& program, const std::vector<modules::File>& files,
                  const std::optional<std::string>& destination, replay::Recording* playback,
                  const std::optional<std::string>& input_file, bool embed, bool mir,
                  bool debug, bool editor, std::ostream* hits, RunOptions options) {
    const auto& path = files.front().path;
    replay::Recording fresh;
    auto& r = playback ? *playback : fresh;
    std::ifstream fixture;
    std::istringstream replay_input;
    std::istream* input = &std::cin;
    // 기록하는 편집기 세션은 표준 입력을 직접 읽어, 입력을 기다리는 동안 편집기의 중지(명령 채널 EOF)도 본다(mir.hpp).
    std::optional<mir::EditorInput> controlled;
    coop::ScheduleTape tape;
    // 새 기록은 목적지 검사, 세션 성립, 게시의 세 단계다. 성립 전에 끝난 세션은 기록하지 않는다. 연결한 프로그램의
    // 편집기 세션은 클라이언트가 소스 목록 판 1을 승인해야 성립하므로, 그때(프로그램 효과보다 먼저) 키를 준비한다.
    // 승인하지 않는 이전 클라이언트에는 기록 파일도 키도 만들지 않는다. 그 밖의 세션은 이전처럼 시작 전에 준비한다.
    const bool negotiated = !playback && debug && editor && files.size() > 1;
    bool established = !negotiated;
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
        } else if (debug && editor) controlled.emplace();
        if (negotiated) replay::prepare_destination(*destination);
        else replay::prepare_recording(*destination);
        r.source_path = std::filesystem::absolute(path).string();
        // 파일이 하나면 modules::digest는 source_digest와 같으므로 v1 기록의 지문은 이전 판과 같다.
        r.identity.source = modules::digest(files);
        if (files.size() > 1)
            for (const auto& file : files) r.sources.push_back({file.module, replay::source_digest(file.text)});
        r.child_first = options.child_first;
        r.newest_first = options.newest_first;
        r.mir = mir;
    }

    replay::CaptureInput capture(controlled ? &*controlled : input->rdbuf());
    std::istream observed(&capture);
    observed.tie(&std::cout); // 프로그램이 입력을 기다리며 블록되기 전에 대화형 프롬프트가 보인다.
    // 입력을 기다리다 끝난 세션의 예외를 getline이 입력 오류로 바꾸지 않고 그대로 내보낸다. 소비한 바이트는 이미 캡처했다.
    if (controlled) observed.exceptions(std::ios::badbit);
    options.input = &observed;
    options.tape = &tape;
    std::optional<int> result;
    std::optional<replay::Recording::Failure> failure;
    std::exception_ptr panic;
    // 재생이 자연히 끝나면(정상 반환 또는 E_RUNTIME 패닉) 남은 스케줄 사건, 실제로 소비한 입력과 결과(반환값 또는
    // 패닉의 파일 번호·행·열)를 기록과 대조한다. 디버거 재생은 이 대조를 완료 알림보다 먼저 하므로, 다르면 터미널에
    // [program finished]를 쓰지 않고 종료 코드 2로 끝난다. 사용자가 중간에 끝낸 세션은 대조하지 않는다.
    bool settled = false;
    const auto settle = [&] {
        settled = true;
        tape.finish();
        if (replay::input_digest(r.identity.source, capture.bytes()) != r.identity.input || failure != r.failure ||
            result != r.result)
            throw replay::RecordError("replay input consumption or outcome differs from the recording");
    };
    const auto establish = [&] {
        replay::prepare_recording(*destination);
        established = true;
    };
    try {
        if (mir) {
            auto module = lower_linked(program, files, debug);
            if (options.task_trace) module.tasks = true;
            if (debug) {
                if (!mir::debug(module, program, files, editor, std::cout, std::cerr, hits, options, &result,
                                playback != nullptr, playback ? nullptr : &r.reloads,
                                playback ? std::function<void()>(settle) : std::function<void()>{},
                                negotiated ? std::function<void()>(establish) : std::function<void()>{},
                                controlled ? &*controlled : nullptr)) {
                    // 재생은 읽기 전용이다. 끝내지 않은 나머지 사건과 결과는 확인하지 않았고 기록도 바꾸지 않는다.
                    if (playback) return;
                    if (!established) {
                        // 프로그램을 시작하지 않았으므로 효과·입력이 없다. 이전 디버그 세션의 종료와 같이 0으로 끝낸다.
                        std::cerr << "salus: no recording was saved: the editor closed the debug session before "
                                     "accepting linked source table 1\n";
                        return;
                    }
                    // 끝나기 전에 멈춘 세션이다. 관찰한 사건과 소비한 입력의 앞부분만 남기고 결과는 쓰지 않는다.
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

    if (playback) {
        if (!settled) settle();
    } else {
        tape.finish();
        const auto& bytes = capture.bytes();
        r.input_size = static_cast<std::uint32_t>(bytes.size());
        r.identity.input = replay::input_digest(r.identity.source, bytes);
        if (embed) r.embedded_input = bytes;
        r.events = std::move(tape).take_events();
        r.failure = failure;
        r.result = result;
        replay::save_recording(*destination, r);
    }
    if (panic) std::rethrow_exception(panic);
}

} // namespace salus::cli
