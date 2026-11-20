#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <new>
#include <string_view>

// 생성된 함수를 한 프로세스에서 반복 실행한다. 시작 개수로 되돌아오는지 확인하면
// LeakSanitizer가 없는 플랫폼에서도 잃어버린 참조를 감지한다.
static std::atomic<std::size_t> allocations = 0;
static std::atomic<std::size_t> outstanding = 0;

void* operator new(std::size_t bytes) {
    void* p = std::malloc(bytes ? bytes : 1);
    if (!p) throw std::bad_alloc{};
    ++allocations;
    ++outstanding;
    return p;
}

void operator delete(void* p) noexcept {
    if (p) --outstanding;
    std::free(p);
}

void operator delete(void* p, std::size_t) noexcept { ::operator delete(p); }

extern "C" int salus_program();

// 같은 프로세스에서 생성된 프로그램을 반복 실행한다. 정상·패닉 후의 미해제 할당 수가 실행 전 값으로 돌아오는지 비교한다.
int main(int argc, char** argv) {
    const int expected = argc == 2 && std::string_view(argv[1]) == "--expect-panic" ? 1 : 0;
    for (int i = 0; i < 20; ++i) {
        const auto before = outstanding.load();
        const auto start = allocations.load();
        if (salus_program() != expected || outstanding != before || allocations == start) return 1;
    }
    return 0;
}
