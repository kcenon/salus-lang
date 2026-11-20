#pragma once

#include "syntax.hpp"

#include <cstddef>
#include <functional>
#include <vector>

namespace jpeg_ls_review {

// 등급과 입력 바이트 수를 복호화 함수와 함께 보관한다. 비교할 두 풀에 같은 작업과 데이터 규모를 넘기기 위한 형식이다.
struct DecodeJob {
    salus::JobPriority priority;
    std::size_t encoded_bytes;
    std::function<int()> decode;
};

std::vector<int> decode_upstream(const std::vector<DecodeJob>& jobs, const salus::WorkerPriorities& orders);

} // namespace jpeg_ls_review
