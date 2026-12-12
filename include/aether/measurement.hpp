
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace aether {

using Clock = std::chrono::steady_clock;
static_assert(Clock::is_steady);

enum class Metric { latency, bandwidth };

struct Sample {
    double seconds;
    std::uint64_t operations;
    std::uint64_t bytes_processed;
    std::size_t order = 0;
};

struct Statistics {
    double median;
    double mad;
    double minimum;
    double maximum;
};

double value(const Sample& sample, Metric metric);
Statistics summarize(std::span<const Sample> samples, Metric metric);
std::uint64_t memory_budget(std::optional<std::uint64_t> available);

// GNU-family compiler barriers. These emit no hardware fence.
inline void observe(std::uint64_t value) {
    asm volatile("" : : "r"(value) : "memory");
}

inline void expose(const void* address) {
    asm volatile("" : : "r"(address) : "memory");
}

}
