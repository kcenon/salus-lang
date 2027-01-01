#pragma once

#include "mir.hpp"
#include "modules.hpp"
#include "recording.hpp"
#include "syntax.hpp"

#include <filesystem>
#include <optional>
#include <vector>

namespace salus::cli {

// 로더가 연결한 프로그램을 MIR로 낮춘다. 파일이 둘 이상이면 원본 경로 표를 채워 --trace-mir 적중과
// 런타임 진단이 각 파일을 가리키게 한다. 일반 실행과 기록·재생 실행이 같은 표를 쓴다.
mir::Module lower_linked(const Program& program, const std::vector<modules::File>& files, bool debug,
                         std::optional<char> safety_class = std::nullopt, bool allow_precise_io = false);

// 로더가 import 선언을 따라 읽은 파일이 기록한 프로그램과 같은지 본다. 파일 수, 번호별 논리 이름과 원래
// 바이트의 해시, 전체 지문을 모두 비교한다. 하나라도 다르면 RecordError("replay source has changed")다.
// 기록의 목록은 비교에만 쓰며, 그 이름으로 파일을 찾아 읽지 않는다.
void check_replay_sources(const replay::Recording& recording, const std::vector<modules::File>& files);

// salus build·emit-llvm이 실행 파일에 넣는 기록 틀(replay::encode_native_template)이다. salus run --record가 실행 전에
// 채우는 값(시작 소스의 절대 경로, 로더가 읽은 파일 묶음의 지문과 파일별 논리 이름·해시, 빌드한 기본 스케줄)과 같고
// 소스 원문은 없다. 실행 파일은 이 틀에 실제로 소비한 입력·스케줄·결과를 더해 같은 형식의 기록을 게시한다.
std::string native_template(const std::vector<modules::File>& files, const RunOptions& options, EntryKind kind);

// destination과 playback 중 하나가 제공된다. 둘 다면 끝난 자리를 담은 중단 기록의 디버거 재생(replay --debug --record)이며,
// 끝난 자리에서 이어 간 세션 전체를 destination에 새 기록으로 게시한다(이어 가지 않으면 게시하지 않고 한 줄로 알린다).
// 디버거 연결이 끊기면 정상적으로 반환한다.
// 실행에 넘긴 소스·입력과 선택한 엔진의 스케줄을 한 기록에 묶는다. 입력 원문을 포함하는 옵션은 지문 기록과 따로 전달한다.
// files는 로더가 이미 읽은 바이트다. 기록은 이 바이트의 해시만 저장하고 실행도 같은 프로그램으로 한다.
// 파일이 둘 이상이면 v2 기록이다. debug이면 새 기록과 재생 모두 로더가 읽은 파일 묶음을 판 1로 여는 MIR 디버거이고,
// 재생은 읽기 전용 고정 스냅숏이다. 새 기록의 reload는 적용한 판마다 교체 지점을 r.reloads에 남긴다. 새 기록은 목적지 검사 → 세션 성립(키 준비) → 게시의 순서이며, 연결한 프로그램의
// 편집기 세션은 소스 목록 판 1 승인이 성립이다. 성립 전에 끝나면 아무것도 쓰지 않고, 성립한 뒤 끝나기 전에 멈추면
// 결과 없는 중단 기록을, 자연히 끝나면(정상 반환이나 E_RUNTIME 패닉) 완주 기록을 게시한다.
// 재생의 대조가 실패하면 RecordError나 coop::ScheduleMismatch를 던진다.
// keep(debug --record --keep-sources DIR)은 판별 원문 저장소다(단일 소스와 연결한 프로그램). 목적지 검사 뒤, 키 준비 전에 DIR을
// 검사·생성해 한 번 열고(replay::SourceStore) 세션 동안 그 디렉터리에, 세션이 성립할 때 판 1의 모든 파일을, 적용한 리로드마다
// 그 판에서 바뀐 파일을 쓴다. 판 1을 쓰지 못하면 프로그램 효과 전에 RecordError다. 실행 중 쓰지 못하면 리로드와 실행은 그대로 두고 세션 끝에
// 기록을 게시한 뒤 RecordError로 알린다(종료 코드 2).
// sources_from(replay --sources-from DIR)은 순번을 담은 여러 판 기록(playback->revision_replayable(), 끝난 자리를 담은 중단
// 기록 포함)의 재생이다. 끝난 자리를 담은 중단 기록(playback->end)은 그 자리까지 디버그 세션의 VM 경로로 재생한다.
// 판 2 이후의 모든 파일을 revision_source로 읽고, 판 1의 검사·디버그 로워링과 판 2 이후의 준비를 마친 뒤에 외부 입력을
// 읽는다. 어느 판이든 다시 만들지 못하면 mir::rebuild_failure의 문구로 RecordError다. 디버그 로워링한 MIR을 디버거(debug)
// 또는 무음 세션(!debug)에서 실행해 교체 지점의 순번에 이른 정지에서 기록한 판을 적용한다. 갈라지면 RecordError다.
// replay --debug --record의 미저장 알림 상태다. main.cpp가 기록 종류와 옵션 조합을 승인한 뒤 armed를 세우고, 그 명령이
// 끝날 때 settled가 아니면 "새 기록을 남기지 않았다"는 한 줄을 표준 오류의 마지막 줄로 쓴다. recorded_run은 목적지 검사에
// 실패했을 때(그 문구가 이유를 말한다)와 끝난 자리에서 이어 갔을 때(그 뒤의 결과는 게시나 그 실패의 문구가 말한다)
// settled를 세운다.
struct ResumedRecordNotice {
    bool armed = false;
    bool settled = false;
};

int recorded_run(const Program& program, const std::vector<modules::File>& files,
                  const std::optional<std::string>& destination, replay::Recording* playback,
                  const std::optional<std::string>& input_file, bool embed, bool mir,
                  bool debug, bool editor, std::ostream* hits, RunOptions options,
                  const std::optional<std::filesystem::path>& keep = {},
                  const replay::SourceReader* sources_from = nullptr,
                  ResumedRecordNotice* notice = nullptr, bool authenticate = false,
                  std::optional<char> safety_class = std::nullopt,
                  bool pseudonymize_phi = false);

// replay --sources-from에서 판 revision의 file번 파일 원문이다. 일반 경로 path가 읽을 수 있는 정규 파일이고(FIFO 등 특수
// 파일은 기다리지 않고 건너뛴다, replay::regular_file) 그 바이트가 digest와 같으면 그것을,
// 아니면 저장소 store의 DIR/<digest>를 읽어 해시를 다시 확인한다. 둘 다 아니면 판 번호와 파일 번호만 말하는 RecordError다
// (해시·경로·모듈 이름은 쓰지 않는다).
std::string revision_source(const replay::SourceReader& store, unsigned revision, std::size_t file,
                            const std::string& digest, const std::string& path);

} // namespace salus::cli
