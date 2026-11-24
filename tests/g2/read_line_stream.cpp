#include <iostream>
#include <sstream>
#include <string_view>

extern "C" int salus_test_main(int argc, char** argv);

// 방출한 main의 이름만 바꾸고, 그 진입점을 호출하기 전에 표준 입력 상태를 주입한다.
int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const std::string_view mode = argv[1];
    std::ios::iostate state = std::ios::goodbit;
    if (mode == "bad") state = std::ios::badbit;
    else if (mode == "fail") state = std::ios::failbit;
    else if (mode == "bad-eof") state = std::ios::badbit | std::ios::eofbit;
    else if (mode == "empty-eof") state = std::ios::failbit | std::ios::eofbit;
    else if (mode != "tail") return 2;

    std::istringstream input(mode == "empty-eof" ? "" : "tail");
    auto* original = std::cin.rdbuf(input.rdbuf());
    std::cin.setstate(state);
    char* program[] = {argv[0], nullptr};
    const int status = salus_test_main(1, program);
    std::cin.rdbuf(original);
    return status;
}
