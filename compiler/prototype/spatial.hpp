#pragma once

// 방출된 LLVM과 공유한다. 입력은 밀리미터 단위의 좌표 차이다.
// 세 축 차이의 거리 계산을 한 함수에서 수행해 인터프리터와 LLVM 실행 코드가 같은 반올림 결과를 얻도록 한다.
extern "C" double salus_hypot3(double dx, double dy, double dz) noexcept;
