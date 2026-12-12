
#include "aether/measurement.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <vector>

namespace aether {
namespace {

double median(std::span<const double> sorted) {
    const auto mid = sorted.size() / 2;
    return sorted.size() % 2 ? sorted[mid] : (sorted[mid - 1] + sorted[mid]) / 2;
}

}

double value(const Sample& sample, Metric metric) {
    if (!(sample.seconds > 0) || sample.operations == 0) {
        throw std::runtime_error("invalid sample elapsed time or operation count");
    }
    if (metric == Metric::latency) {
        return sample.seconds * 1e9 / static_cast<double>(sample.operations);
    }
    return static_cast<double>(sample.bytes_processed) / sample.seconds;
}

Statistics summarize(std::span<const Sample> samples, Metric metric) {
    if (samples.empty()) {
        throw std::invalid_argument("cannot summarize zero samples");
    }
    std::vector<double> values;
    values.reserve(samples.size());
    for (const auto& sample : samples) {
        values.push_back(value(sample, metric));
    }
    std::sort(values.begin(), values.end());
    const auto center = median(values);
    const auto low = values.front();
    const auto high = values.back();
    for (auto& point : values) {
        point = std::abs(point - center);
    }
    std::sort(values.begin(), values.end());
    return {center, median(values), low, high};
}

std::uint64_t memory_budget(std::optional<std::uint64_t> available) {
    constexpr std::uint64_t mib = 1024 * 1024;
    return available.value_or(128 * mib) / 4;
}

}
