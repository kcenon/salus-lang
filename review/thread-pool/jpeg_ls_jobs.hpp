#pragma once

#include "syntax.hpp"

#include <cstddef>
#include <functional>
#include <vector>

namespace jpeg_ls_review {

struct DecodeJob {
    salus::JobPriority priority;
    std::size_t encoded_bytes;
    std::function<int()> decode;
};

std::vector<int> decode_upstream(const std::vector<DecodeJob>& jobs, const salus::WorkerPriorities& orders);

} // namespace jpeg_ls_review
