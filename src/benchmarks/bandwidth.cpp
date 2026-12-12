
#include "aether/benchmarks.hpp"

#include <algorithm>
#include <numeric>
#include <utility>

namespace aether {
namespace {

void read_pass(std::span<const std::uint64_t> words) {
    expose(words.data());
    observe(std::accumulate(words.begin(), words.end(), std::uint64_t{0}));
}

void write_pass(std::span<std::uint64_t> words, std::uint64_t pattern) {
    std::fill(words.begin(), words.end(), pattern);
    expose(words.data());
}

template <typename Pass>
void measure_stream(Run& run, const BandwidthConfig& config, const char* operation, Pass pass) {
    pass(0);
    Series series{"standalone", operation, Metric::bandwidth, config.size, {}};
    for (std::size_t sample = 0; sample < config.samples; ++sample) {
        const auto start = Clock::now();
        for (std::uint64_t sweep = 0; sweep < config.passes; ++sweep) {
            pass(sweep + 1);
        }
        const auto end = Clock::now();
        run.add_sample(series, {std::chrono::duration<double>(end - start).count(),
                                config.passes, config.size * config.passes});
    }
    run.series.push_back(std::move(series));
}

}

void run_bandwidth(Run& run, const BandwidthConfig& config) {
    std::vector<std::uint64_t> words(static_cast<std::size_t>(config.size / sizeof(std::uint64_t)),
                                     0x123456789abcdef0ULL);
    if (config.read) {
        measure_stream(run, config, "read", [&](std::uint64_t) { read_pass(words); });
    }
    if (config.write) {
        measure_stream(run, config, "write", [&](std::uint64_t pattern) {
            write_pass(words, pattern);
        });
    }
}

bool competitor_sweep(std::span<std::uint64_t> words, std::uint64_t pattern,
                      std::stop_token stop) {
    constexpr std::size_t chunk_words = (256 * 1024) / sizeof(std::uint64_t);
    for (std::size_t offset = 0; offset < words.size(); offset += chunk_words) {
        if (stop.stop_requested()) {
            return false;
        }
        auto chunk = words.subspan(offset, std::min(chunk_words, words.size() - offset));
        read_pass(chunk);
        write_pass(chunk, pattern);
    }
    return true;
}

}
