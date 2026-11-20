#pragma once

#include "recording.hpp"
#include "syntax.hpp"

namespace salus::cli {

// destination과 playback 중 정확히 하나가 제공된다. 디버거 연결이 끊기면 정상적으로 반환한다.
// 실행에 넘긴 소스·입력과 선택한 엔진의 스케줄을 한 기록에 묶는다. 입력 원문을 포함하는 옵션은 지문 기록과 따로 전달한다.
void recorded_run(const Program& program, const std::string& source, const std::string& path,
                  const std::optional<std::string>& destination, replay::Recording* playback,
                  const std::optional<std::string>& input_file, bool embed, bool mir,
                  bool debug, bool editor, std::ostream* hits, RunOptions options);

} // namespace salus::cli
