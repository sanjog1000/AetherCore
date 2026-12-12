
#include "aether/benchmarks.hpp"

#include <algorithm>
#include <limits>
#include <random>
#include <stdexcept>
#include <utility>

namespace aether {
namespace {

Node follow(std::span<const Node> links, Node cursor, std::uint64_t loads) {
    expose(links.data());
    for (std::uint64_t step = 0; step < loads; ++step) {
        cursor = links[cursor];
    }
    observe(cursor);
    return cursor;
}

}

std::vector<Node> make_chain(std::uint64_t node_count, std::uint64_t seed) {
    if (node_count == 0 || node_count > std::numeric_limits<Node>::max()) {
        throw std::invalid_argument("pointer chain must contain 1 to UINT32_MAX nodes");
    }

    // Insert each new node after a uniformly selected existing node. Every
    // insertion preserves one cycle and needs no separate permutation array.
    std::vector<Node> links(static_cast<std::size_t>(node_count), 0);
    std::mt19937_64 random(seed);
    for (std::uint64_t next = 1; next < node_count; ++next) {
        // Rejection sampling keeps the mapping reproducible across libraries.
        const std::uint64_t threshold = (std::uint64_t{0} - next) % next;
        auto draw = random();
        while (draw < threshold) {
            draw = random();
        }
        const auto previous = static_cast<Node>(draw % next);
        links[static_cast<std::size_t>(next)] =
            std::exchange(links[previous], static_cast<Node>(next));
    }
    return links;
}

void Chase::warm_up() {
    cursor = follow(links, cursor, links.size());
}

Sample Chase::measure() {
    const auto start = Clock::now();
    cursor = follow(links, cursor, loads);
    const auto end = Clock::now();
    return {std::chrono::duration<double>(end - start).count(), loads, 0};
}

void run_latency(Run& run, const LatencyConfig& config) {
    for (const auto bytes : config.sizes) {
        const auto links = make_chain(bytes / sizeof(Node), config.seed);
        Chase chase{links, std::max<std::uint64_t>(config.min_loads, links.size())};
        chase.warm_up();
        Series series{"standalone", "dependent_load", Metric::latency, bytes, {}};
        for (std::size_t sample = 0; sample < config.samples; ++sample) {
            run.add_sample(series, chase.measure());
        }
        run.series.push_back(std::move(series));
    }
}

}
