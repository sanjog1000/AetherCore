
#pragma once

#include "aether/results.hpp"

#include <cstdint>
#include <span>
#include <stop_token>
#include <vector>

namespace aether {

using Node = std::uint32_t;

struct LatencyConfig {
    std::vector<std::uint64_t> sizes;
    std::uint64_t min_loads;
    std::uint64_t seed;
    std::size_t samples;
};

struct BandwidthConfig {
    std::uint64_t size;
    std::uint64_t passes;
    std::size_t samples;
    bool read;
    bool write;
};

struct ContentionConfig {
    std::uint64_t probe_size;
    std::uint64_t worker_size;
    std::uint64_t min_loads;
    std::uint64_t seed;
    std::size_t pairs;
    int probe_cpu;
    std::vector<int> worker_cpus;
};

std::vector<Node> make_chain(std::uint64_t node_count, std::uint64_t seed);
struct Chase {
    std::span<const Node> links;
    std::uint64_t loads;
    Node cursor = 0;

    void warm_up();
    Sample measure();
};

void run_latency(Run& run, const LatencyConfig& config);
void run_bandwidth(Run& run, const BandwidthConfig& config);
void run_contention(Run& run, const Environment& env, const ContentionConfig& config);

// Returns true after reading and writing every word, or false on stop.
bool competitor_sweep(std::span<std::uint64_t> words, std::uint64_t pattern,
                      std::stop_token stop);

}
