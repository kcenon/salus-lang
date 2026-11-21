#pragma once

#include "mir.hpp"
#include "modules.hpp"
#include "recording.hpp"
#include "syntax.hpp"

#include <vector>

namespace salus::cli {

// 로더가 연결한 프로그램을 MIR로 낮춘다. 파일이 둘 이상이면 원본 경로 표를 채워 --trace-mir 적중과
// 런타임 진단이 각 파일을 가리키게 한다. 일반 실행과 기록·재생 실행이 같은 표를 쓴다.
mir::Module lower_linked(const Program& program, const std::vector<modules::File>& files, bool debug);

// 로더가 import 선언을 따라 읽은 파일이 기록한 프로그램과 같은지 본다. 파일 수, 번호별 논리 이름과 원래
// 바이트의 해시, 전체 지문을 모두 비교한다. 하나라도 다르면 RecordError("replay source has changed")다.
// 기록의 목록은 비교에만 쓰며, 그 이름으로 파일을 찾아 읽지 않는다.
void check_replay_sources(const replay::Recording& recording, const std::vector<modules::File>& files);

// salus build·emit-llvm이 실행 파일에 넣는 기록 틀(replay::encode_native_template)이다. salus run --record가 실행 전에
// 채우는 값(시작 소스의 절대 경로, 로더가 읽은 파일 묶음의 지문과 파일별 논리 이름·해시, 빌드한 기본 스케줄)과 같고
// 소스 원문은 없다. 실행 파일은 이 틀에 실제로 소비한 입력·스케줄·결과를 더해 같은 형식의 기록을 게시한다.
std::string native_template(const std::vector<modules::File>& files, const RunOptions& options, bool returns_i32);

// destination과 playback 중 정확히 하나가 제공된다. 디버거 연결이 끊기면 정상적으로 반환한다.
// 실행에 넘긴 소스·입력과 선택한 엔진의 스케줄을 한 기록에 묶는다. 입력 원문을 포함하는 옵션은 지문 기록과 따로 전달한다.
// files는 로더가 이미 읽은 바이트다. 기록은 이 바이트의 해시만 저장하고 실행도 같은 프로그램으로 한다.
// 파일이 둘 이상이면 v2 기록이다. debug이면 새 기록과 재생 모두 로더가 읽은 파일 묶음을 판 1로 여는 MIR 디버거이고,
// 재생은 읽기 전용 고정 스냅숏이다. 새 기록의 reload는 적용한 판마다 교체 지점을 r.reloads에 남긴다. 새 기록은 목적지 검사 → 세션 성립(키 준비) → 게시의 순서이며, 연결한 프로그램의
// 편집기 세션은 소스 목록 판 1 승인이 성립이다. 성립 전에 끝나면 아무것도 쓰지 않고, 성립한 뒤 끝나기 전에 멈추면
// 결과 없는 중단 기록을, 자연히 끝나면(정상 반환이나 E_RUNTIME 패닉) 완주 기록을 게시한다.
// 재생의 대조가 실패하면 RecordError나 coop::ScheduleMismatch를 던진다.
void recorded_run(const Program& program, const std::vector<modules::File>& files,
                  const std::optional<std::string>& destination, replay::Recording* playback,
                  const std::optional<std::string>& input_file, bool embed, bool mir,
                  bool debug, bool editor, std::ostream* hits, RunOptions options);

} // namespace salus::cli
