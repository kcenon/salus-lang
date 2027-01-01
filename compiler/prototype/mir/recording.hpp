#pragma once

#include "replay_fingerprint.hpp"
#include "schedule_tape.hpp"
#include "syntax.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <streambuf>
#include <string>
#include <vector>

namespace salus::replay {

inline constexpr std::size_t source_store_id_size = 32;
// 소비한 입력 앞부분의 바이트 수와, 다음 입력을 받기 전에 시작한 읽기 수다.
struct InputBoundary {
    std::uint32_t offset;
    std::uint64_t reads;
};

// 기록은 일반적인 인터프리터 실행 하나를 기술한다.
// 재생에 필요한 스케줄과 소스·입력 지문을 보관한다. 실행 도중 편집하거나 중단한 기록은 완주한 실행과 구분한다.
//
// v1(SALREC01)은 소스 하나의 실행이다. v2(SALREC02)는 로컬 모듈을 연결한 프로그램의 실행(run --record, 또는
// MIR 디버그 세션 debug --record)이며, 로더가 읽은 파일의 목록(sources)을 더한다. 디버그 세션에서는 시작할 때 읽은 이
// 파일 묶음이 판 1이고, 적용한 리로드마다 새 판을 교체 지점(reloads)으로 더한다. sources가 비어
// 있으면 v1이다. 어느 쪽도 소스 원문은 담지 않는다. v2의 중단(interrupted)은 끝나기 전에 멈춘 MIR 디버그 세션뿐이며
// 그때는 결과(result·failure)가 없다. v2의 핫 리로드 지점(여러 판 기록)은 기록하는 MIR 디버그 세션이 함수 본문을 바꾼
// 지점마다 그 판의 결합 식별값과 파일별 해시를 더한다. 교체 지점이 있거나 중단한 기록은 v1과 같이 결정적으로 재생하지
// 않는다(replayable). 순번을 담은 여러 판 기록(sequenced)은 판별 원문 저장소로, 끝난 자리를 담은 중단 기록(end)은 그 자리까지 재생한다. 여러 판 기록 이전 판의 v2 판독기는 리로드 표지(16)를 거부하므로 여러 판 기록을 열지 않는다. 그 판독기도
// 중단 표지(32)는 결과 없는 MIR 기록(4)에서 받으며, 두 표지를 모두 거부하는 것은 중단 기록을 처음 쓴 판보다 이전의 판독기다.
// 빌드한 네이티브 실행 파일의 기록(native)도 같은 v1·v2 형식이며, 이전 판독기는 그 표지를 거부한다.
// 단일 소스(v1)의 기록하는 디버그 세션도 b699fef 다음 판부터 같은 순번 표지(128, 교체 지점 92바이트)와 끝난 자리(결과 바이트 3)를
// 담아 같은 방식으로 재생한다. 그 전의 판독기는 v1의 두 값을 거부한다.
struct Recording {
    // 연결한 프로그램을 이루는 파일 하나다. 로더의 파일 번호(Position::file) 순서로 저장한다.
    // module은 모듈 뿌리에 대한 논리 이름(`import dose.rate;`의 dose.rate)이고 시작 소스(0번)에서는 비어 있다.
    // 절대 경로를 쓰지 않으므로 같은 트리를 옮기거나 시작 소스의 이름을 바꿔도 같은 프로그램으로 인식한다.
    struct Source {
        std::string module;
        std::string digest; // 읽은 원래 바이트의 source_digest(소문자 16진 64자리)다.
        bool operator==(const Source&) const = default;
    };
    std::string source_path; // 기본으로 다시 읽을 시작 소스의 절대 경로다.
    Fingerprint identity;    // source는 modules::digest(연결한 모든 파일)다. 파일이 하나면 source_digest와 같다.
    std::vector<Source> sources;
    unsigned version() const { return sources.empty() ? 1 : 2; }
    // 재생할 시작 소스의 해시다. 연결한 프로그램에서는 identity.source가 모든 파일을 묶은 값이다.
    const std::string& entry_digest() const { return sources.empty() ? identity.source : sources.front().digest; }
    bool child_first = false;
    bool newest_first = false;
    bool mir = false;
    // salus build(또는 emit-llvm과 런타임을 직접 링크)로 만든 실행 파일이 스스로 남긴 기록이다(표지 64).
    // 실행 파일에 넣은 빌드 틀(아래 encode_native_template)에서 경로·지문·파일 목록을 가져오고, 소비한 입력·
    // 실제 스케줄·결과는 실행 중에 관찰한다. mir·리로드·중단 표지와 함께 쓰지 않으며 기본 재생 엔진은 MIR이다.
    // 이 표지를 모르는 이전 판독기는 플래그 범위 검사에서 거부한다.
    bool native = false;
    std::uint32_t input_size = 0;
    std::optional<std::string> embedded_input;
    std::vector<InputBoundary> input_boundaries;
    std::optional<std::string> source_store_id; // 인증 원문 저장소의 32바이트 원본 ID다.
    std::vector<coop::TapeEvent> events;
    // 실행이 성공하면 비어 있고, 그렇지 않으면 E_RUNTIME의 파일 번호, 줄과 열(유니코드 스칼라 값 단위, 진단과 같다)이다.
    // v1에서 file은 항상 0이다. v2는 같은 행·열에서 실패한 서로 다른 모듈을 file로 구별한다.
    struct Failure {
        std::uint32_t file, line, column;
        bool operator==(const Failure&) const = default;
    };
    // 편집한 판의 교체 지점이다. v1은 (태스크, 프레임 리비전, 행·열), v2는 파일 번호와 게시한 판의 식별값·파일별 해시를
    // 더한다(ReloadPoint). v2의 파일 수·논리 이름·순서는 판 1(sources)과 같다. 리로드가 파일 묶음을 바꾸면 거부하기 때문이다.
    std::vector<ReloadPoint> reloads;
    bool interrupted = false;
    bool replayable() const { return reloads.empty() && !interrupted; }
    // 교체 지점마다 리로드를 적용한 정지의 실행 순번(ReloadPoint::sequence)을 담은 여러 판 기록이다(표지 128). 이 판 이후의
    // CLI가 쓰는 여러 판 기록(MIR, 리로드 표지 16)은 늘 이 표지를 갖고, 그 밖의 기록에는 쓰지 않는다. v2는 3363f6b부터, 단일
    // 소스 v1은 b699fef 다음 판부터다. 그래서 적용한 리로드가 없는 기록·인터프리터·네이티브 기록의 바이트는
    // 이전 판과 같다. 이전 판의 판독기는 그 판의 표지 128을 모르므로 이 기록을 invalid or unsupported recording으로 거부한다.
    // 이전 판이 쓴 순번 없는 여러 판 기록은 이 값이 거짓이다.
    bool sequenced = false;
    // 중단 기록이 끝난 자리다(결과 바이트 3). 이 판 이후의 CLI가 쓰는 중단 기록(v2는 b699fef부터, 단일 소스 v1은 그다음
    // 판부터)은 늘 담고, 그 자리까지 결정적으로 재생한다(ended_replayable). 이전 판의 판독기는 그 판의 결과 바이트 3을
    // 거부하므로 이 기록을 invalid or unsupported recording으로 열지 않는다. 이전 판이 쓴 중단 기록에는 없다.
    std::optional<SessionEnd> end;
    // 끝난 자리까지 재생할 수 있는 중단 기록이다. 교체 지점이 있으면 순번 표지(128)도 있고 판별 원문 저장소로 재생한다.
    bool ended_replayable() const { return interrupted && end.has_value(); }
    // 순번을 담은 여러 판 기록이다. 판마다의 원문을 공급받으면(replay --sources-from) 결정적으로 재생한다(중단 기록은 끝난
    // 자리까지). replayable()은 "추가 원문 없이 재생할 수 있음"의 뜻 그대로이므로 이 기록에서도 거짓이다.
    bool revision_replayable() const { return sequenced && !reloads.empty() && (!interrupted || end.has_value()); }
    std::optional<Failure> failure;
    std::optional<std::int32_t> result; // unit과 패닉에서는 비어 있다.
    std::optional<bool> main_result;   // Result<void>가 돌아오면 Ok가 true, Err가 false다.

    EntryOutcome entry_outcome() const {
        if (main_result) return {EntryKind::Checked, *main_result ? 0 : 1};
        if (result) return {EntryKind::I32, *result};
        return {};
    }
    void set_entry_outcome(EntryOutcome outcome) {
        result.reset();
        main_result.reset();
        if (outcome.kind == EntryKind::I32) result = outcome.value;
        if (outcome.kind == EntryKind::Checked) main_result = outcome.value == 0;
    }
};

class RecordError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

constexpr std::size_t max_record_input = 16 * 1024 * 1024;
constexpr std::size_t max_input_boundaries = 65535;
constexpr std::size_t max_record_file = 40 * 1024 * 1024;

// 터미널에서 EOF를 기다리지 않고 getline이 실제로 소비한 바이트를 캡처한다.
// 프로그램이 읽는 입력 스트림을 감싸 소비한 바이트를 수집한다. 미리 입력 전체를 읽으면 대화형 실행의 대기 동작이 바뀐다.
class CaptureInput : public std::streambuf {
public:
    explicit CaptureInput(std::streambuf* source) : source_(source) {}
    const std::string& bytes() const;
private:
    int_type underflow() override;
    int_type uflow() override;
    std::streambuf* source_;
    std::string bytes_;
    bool overflow_ = false;
};

// recording.version()에 맞는 평문 페이로드다. 리로드도 중단도 없는 v1 기록(run --record와 디버그 세션)은 이전 판과 같은
// 바이트를 만든다. 리로드하거나 중단한 v1 디버그 기록은 b699fef 다음 판부터 순번 표지(128)·끝난 자리(결과 3)를 담으므로 다르다.
std::string encode_recording(const Recording& recording);
// version은 파일 머리(SALREC01 또는 SALREC02)가 정한다. 페이로드가 다른 판의 형식이면 거부한다.
Recording decode_recording(std::string_view payload, unsigned version = 1);

// 네이티브 실행 파일이 기록할 때 쓰는 빌드 틀이다. 빌드가 연결한 파일 묶음의 경로·지문·파일 목록과 진입 함수의
// 결과 종류를 담고, 입력·사건·결과는 비어 있다. 소스 원문은 담지 않는다. 생성한 LLVM 모듈의 상수이므로 실행할 때
// 컴파일러나 소스가 없어도 된다. 머리(SALNAT01)·판(1 또는 2)·결과 종류 뒤에 encode_recording 페이로드가 온다.
struct NativeTemplate {
    Recording recording; // native만 참이고 입력·사건·결과가 없다.
    EntryKind entry_kind = EntryKind::Unit;
};
std::string encode_native_template(const Recording& recording, EntryKind entry_kind);
// 형식에 맞지 않으면 RecordError("invalid native recording template")다.
NativeTemplate decode_native_template(std::string_view bytes);
// 새 기록의 목적지가 아직 없고(심볼릭 링크도 아님) 그 디렉터리에 쓸 수 있는지만 본다. 키는 만들지 않는다.
void prepare_destination(const std::filesystem::path& destination);
// prepare_destination에 더해 사용자의 기록 키를 준비한다(없으면 만든다). 프로그램 효과보다 먼저 부른다.
void prepare_recording(const std::filesystem::path& destination);
void save_recording(const std::filesystem::path& destination, const Recording& recording);
// 정리 명령은 실제로 읽은 기록과 키의 장치 번호와 inode를 보관한다.
struct FileIdentity {
    std::uintmax_t device, inode;
    bool operator==(const FileIdentity&) const = default;
};

struct RecordingFiles {
    FileIdentity recording, key;
};

Recording load_recording(const std::filesystem::path& path, RecordingFiles* files = nullptr);

// 판별 원문 저장소(debug --keep-sources DIR, replay --sources-from DIR)다. 파일 하나가 원문 하나이며 이름은 그 바이트의
// source_digest(소문자 16진 64자리, 확장자 없음)다. 기록 파일과 따로 두며 기록에는 원문을 담지 않는다. 이름이 내용을
// 정하므로 손으로 만든 저장소(cp FILE DIR/$(shasum -a 256 FILE | cut -d' ' -f1))도 같다.
//
// 기록하는 세션의 저장소(debug --keep-sources DIR)다. 만들 때 디렉터리를 준비하고(없으면 0700으로 만들고, 부모는 있어야
// 한다) 마지막 이름의 심볼릭 링크를 따르지 않고 디렉터리로 한 번 연다(O_DIRECTORY | O_NOFOLLOW). 심볼릭 링크이거나
// 디렉터리가 아니거나 쓸 수 없으면 RecordError다. 프로그램 효과와 키 준비보다 먼저 만든다. 세션 동안 그 디스크립터를
// 쥐고 임시 파일 생성·게시·기존 항목 확인을 모두 그 디렉터리 기준(openat·linkat·unlinkat)으로 하므로, 세션 중 DIR 경로가
// 다른 디렉터리나 링크로 바뀌어도 원문은 처음 연 디렉터리에 들어간다.
// 기록을 게시하거나 포기할 때까지 기록기가 디렉터리의 공유 잠금을 유지한다.
struct SourceAuthentication;

class SourceStore {
public:
    explicit SourceStore(const std::filesystem::path& directory, bool authenticate = false);
    SourceStore(const SourceStore&) = delete;
    SourceStore& operator=(const SourceStore&) = delete;
    ~SourceStore();
    // bytes를 <source_digest(bytes)>로 게시한다. 같은 디렉터리의 비공개 임시 파일에 쓰고 디스크에 내린 뒤 덮어쓰지 않는
    // 링크로 게시한다. 같은 이름이 이미 있으면 링크를 따르지 않고 열어(O_NOFOLLOW) 정규 파일이고 내용의 해시가 이름과
    // 같을 때만 통과한다(같은 바이트를 다시 쓰지 않는다). 심볼릭 링크나 정규 파일이 아닌 항목은 저장한 것으로 치지 않는다.
    // 실패하면 RecordError다.
    void keep(std::string_view bytes) const;
    bool authenticated() const { return bool(authentication_); }
    void save(const std::filesystem::path& path, Recording& recording) const;

private:
    int directory_ = -1;
    std::shared_ptr<SourceAuthentication> authentication_;
};

class SourceReader {
public:
    SourceReader(const std::filesystem::path& directory, bool required, const std::optional<std::string>& expected);
    SourceReader(const SourceReader&) = delete;
    SourceReader& operator=(const SourceReader&) = delete;
    ~SourceReader();
    bool authenticated() const { return bool(authentication_); }
    std::optional<std::string> read(const std::string& digest) const;
    void save(const std::filesystem::path& path, Recording& recording) const;
private:
    std::filesystem::path path_;
    int directory_ = -1;
    std::shared_ptr<SourceAuthentication> authentication_;
};
// path의 정규 파일 바이트 전체다. 링크는 따른다. FIFO 같은 특수 파일에서 막히지 않도록 O_NONBLOCK으로 열고 종류를 먼저
// 본다. 열 수 없거나 정규 파일이 아니면(FIFO·디렉터리·소켓 등) 기다리지 않고 nullopt다.
std::optional<std::string> regular_file(const std::filesystem::path& path);

// 기록을 replay --sources-from DIR로 재생할 때 저장소에서 읽을 수 있는 원문의 해시다(salus sources의 "필요한 항목",
// 정렬하고 중복을 없앤다). 판 1의 모든 파일(시작 소스 포함, 원래 경로의 파일이 없어지면 저장소에서 읽는다)과 교체 지점마다
// 그 판의 모든 파일이다. 여러 판 기록이 아니어서 재생이 저장소를 읽지 않는 기록(완주·중단, 리로드 없음)도 판 1의 해시를
// 필요한 것으로 본다. 교체 지점의 해시를 담지 않은 이전 판의 단일 소스 여러 판 기록은 판 2 이후를 정할 수 없으므로 nullopt다.
std::optional<std::vector<std::string>> needed_sources(const Recording& recording);

// 원문 저장소의 항목 하나를 정리 명령(salus sources)이 본 결과다. Source만 이 저장소가 만든 원문으로 보며(이름이 소문자 16진
// 64자리이고 링크가 아닌 정규 파일이며 내용의 source_digest가 이름과 같다), 나머지는 지우지 않고 그 이유로 보고한다.
struct StoreEntry {
    enum class Kind { Source, Name, Link, Directory, Special, Content, Unreadable, KeptRecording, RecordingKey,
                      AuthenticationMarker, Authentication };
    std::string name;
    Kind kind;
};

// 정리 명령의 저장소다. 디렉터리를 만들지 않고 SourceStore와 같이 마지막 이름의 심볼릭 링크를 따르지 않고 한 번 열어
// (O_DIRECTORY | O_NOFOLLOW) 그 디스크립터 기준으로만 읽고 지운다. 심볼릭 링크이거나 디렉터리가 아니면
// RecordError("sources requires a directory that is not a symbolic link"), 열 수 없으면
// RecordError("cannot open the source store directory")다.
// 정리는 검색 전부터 제거를 마칠 때까지 디렉터리를 배타 잠금한다. 미리 보기에서는 잠그지 않는다.
class StoreDirectory {
public:
    StoreDirectory(const std::filesystem::path& directory, std::vector<RecordingFiles> protected_files, bool prune,
                   bool required = false, const std::optional<std::string>& expected = {});
    StoreDirectory(const StoreDirectory&) = delete;
    StoreDirectory& operator=(const StoreDirectory&) = delete;
    ~StoreDirectory();
    // 디렉터리의 모든 항목('.'과 '..' 제외)을 이름 순으로 판정한다. 읽지 못하면 RecordError다.
    std::vector<StoreEntry> entries() const;
    // 재생과 같이 링크를 따라 읽을 수 있고 해시가 맞는지 본다.
    bool has_source(const std::string& digest) const;
    bool authenticated() const { return bool(authentication_); }
    enum class Removal { Removed, Failed, Unsupported };
    // 덮어쓰지 않고 임시 이름으로 옮긴 뒤 검증해 지운다. 정리할 수 없었던 임시 이름은 isolated에 남긴다.
    Removal remove(const std::string& name, std::string& isolated) const;

private:
    StoreEntry::Kind classify(const std::string& name) const;
    std::optional<StoreEntry::Kind> protected_kind(FileIdentity file) const;
    std::vector<RecordingFiles> protected_files_;
    int directory_ = -1;
    std::shared_ptr<SourceAuthentication> authentication_;
};

// 기록 키에서 도메인 분리한 32바이트 가명화 하위 키를 유도한다(CL-47).
std::array<std::uint8_t, 32> recording_pseudonym_key();
// 길이·문자 부류(A-Z/a-z/0-9) 및 6자리 이상 숫자 Luhn Mod-10 검사 자릿수를 보존하며 결정적 가명화를 수행한다(CL-47).
std::string pseudonymize_phi_bytes(std::string_view input, const std::array<std::uint8_t, 32>& subkey);

} // namespace salus::replay
