// --trace-mir 적중의 네이티브 C ABI를 보관된 런타임 아카이브로 직접 부른다. 이전에 방출된 LLVM이 쓰는
// salus_hit와 salus_tasks_main[_sources] 진입 래퍼는 행·열만 받는 이전 줄을 그대로 쓰고, 다중 파일 모듈의
// salus_hit_at과 salus_tasks_main_located는 파일 번호와 경로가 있는 JSON 줄을 쓰는지 확인한다.
// 경로에는 구분자로 오해하기 쉬운 문자, 제어 문자, 유효하지 않은 UTF-8 바이트를 넣는다.
#include <cstdint>
#include <cstdio>

extern "C" {
using Entry = std::int32_t (*)();
using Hit = void (*)(const char*, std::int32_t, std::int32_t);
using HitAt = void (*)(const char*, const char*, std::int32_t, std::int32_t, std::int32_t);
using Result = void (*)(std::int32_t);

void salus_hit(const char*, std::int32_t, std::int32_t);
void salus_hit_at(const char*, const char*, std::int32_t, std::int32_t, std::int32_t);
int salus_tasks_main(int, const char* const*, Entry, const char*, std::int32_t, std::int32_t, std::int32_t,
                     std::int32_t, Hit, Result);
int salus_tasks_main_sources(int, const char* const*, Entry, const char* const*, std::int32_t, std::int32_t,
                             std::int32_t, std::int32_t, std::int32_t, Hit, Result, const char*, const char*);
int salus_tasks_main_located(int, const char* const*, Entry, const char* const*, std::int32_t, std::int32_t,
                             std::int32_t, std::int32_t, std::int32_t, HitAt, Result, const char*, const char*);
void salus_sleep_until(std::int32_t, std::int32_t, std::int32_t);
void salus_sleep_until_at(std::int32_t, std::int32_t, std::int32_t, std::int32_t);
}

namespace {

const char* const argv[] = {"hit-abi", nullptr};
const char* const pooled[] = {"hit-abi", "--job-workers", "2", nullptr};
const char* const two[] = {"app.sal", "lib/b.sal"};
std::int32_t file = 0; // 다음 사례의 연산이 쓰는 파일 번호다.

void print(std::int32_t value) { std::printf("result %d\n", value); }

std::int32_t old_sleep() { salus_sleep_until(1, 6, 7); return 0; }
std::int32_t sleep_in_file() { salus_sleep_until_at(1, file, 8, 9); return 0; }

} // namespace

int main() {
    salus_hit("mir.call", 3, 4);
    salus_hit_at("mir.call", "dir \"q\" a:b\\c\n\t\x7f \xe2\x9c\x93/x.sal", 1, 2, 3);
    salus_hit_at("mir.return", "bad\xff\xfe.sal", 2, 5, 6);
    salus_hit_at("mir.bind", "", -1, 1, 1); // 음수 번호는 생성되지 않지만 시작 소스로 본다.
    std::fflush(stdout);
    // 이전 ABI 두 가지: 행·열만 받는 훅이므로 다중 파일 표가 있어도 이전 줄이다.
    salus_tasks_main(1, argv, old_sleep, "entry.sal", 1, 1, 0, 0, salus_hit, print);
    file = 1;
    salus_tasks_main_sources(1, argv, sleep_in_file, two, 2, 1, 1, 0, 0, salus_hit, print, nullptr, nullptr);
    // 위치 인식 래퍼는 스케줄러 적중에도 그 연산의 파일 번호와 경로를 쓴다. 표 밖의 번호는 시작 소스다.
    salus_tasks_main_located(1, argv, sleep_in_file, two, 2, 1, 1, 0, 0, salus_hit_at, print, nullptr, nullptr);
    file = 5;
    salus_tasks_main_located(1, argv, sleep_in_file, two, 2, 1, 1, 0, 0, salus_hit_at, print, nullptr, nullptr);
    // 적중 추적은 계속 참조 실행기만 쓴다. 훅이 없으면 같은 옵션을 받아들인다.
    std::fflush(stdout);
    std::printf("pooled %d\n", salus_tasks_main_located(3, pooled, sleep_in_file, two, 2, 1, 1, 0, 0, salus_hit_at,
                                                         print, nullptr, nullptr));
    std::printf("untraced %d\n", salus_tasks_main_located(3, pooled, sleep_in_file, two, 2, 1, 1, 0, 0, nullptr,
                                                           print, nullptr, nullptr));
    return 0;
}
