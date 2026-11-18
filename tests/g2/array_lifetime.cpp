#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <new>
#include <string_view>

// Exercise the emitted function repeatedly in one process. Returning to the
// starting count detects a lost reference even on platforms without LeakSanitizer.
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

int main(int argc, char** argv) {
    const int expected = argc == 2 && std::string_view(argv[1]) == "--expect-panic" ? 1 : 0;
    for (int i = 0; i < 20; ++i) {
        const auto before = outstanding.load();
        const auto start = allocations.load();
        if (salus_program() != expected || outstanding != before || allocations == start) return 1;
    }
    return 0;
}
