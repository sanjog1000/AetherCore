
#include "aether/cli.hpp"

#include <cmath>
#include <cstdlib>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {

void check(bool condition, std::string_view message) {
    if (!condition) {
        throw std::runtime_error(std::string(message));
    }
}

template <typename Fn>
void rejects(Fn fn, std::string_view fragment) {
    try {
        fn();
    } catch (const std::invalid_argument& error) {
        check(std::string_view(error.what()).find(fragment) != std::string_view::npos,
              error.what());
        return;
    }
    throw std::runtime_error("expected invalid argument: " + std::string(fragment));
}

void test_chain() {
    using namespace aether;
    for (const auto count : {1U, 2U, 3U, 16U, 257U, 10000U}) {
        const auto links = make_chain(count, 42);
        check(links == make_chain(count, 42), "same seed must reproduce the cycle");
        check(links.size() == count, "chain length");
        std::vector<bool> visited(count);
        Node node = 0;
        for (unsigned step = 0; step < count; ++step) {
            check(node < count && !visited[node], "chain must visit each node exactly once");
            visited[node] = true;
            node = links[node];
        }
        check(node == 0, "final node must link back to start");
    }
    check(make_chain(257, 42) != make_chain(257, 43), "changing the seed changes the traversal");
    rejects([] { make_chain(0, 42); }, "1 to UINT32_MAX");
    rejects([] { make_chain(std::uint64_t{1} + std::numeric_limits<Node>::max(), 42); },
            "1 to UINT32_MAX");
}

void test_args() {
    using namespace aether;
    Environment env;
    env.allowed = {2, 5, 7, 9};
    env.memory_available = 256ULL * 1024 * 1024;
    env.cpus = {{2, 0, 0, "", {2, 5}}, {5, 0, 0, "", {2, 5}},
                {7, 0, 1, "", {7}}, {9, 0, 2, "", {9}}};
    env.caches = {{3, "Unified", 1024, 64, {2, 5, 7}, 2, "0"},
                  {3, "Unified", 1024, 64, {9}, 9, "1"}};

    auto parse = [&](std::initializer_list<std::string_view> args) {
        return parse_args(args, env);
    };

    const auto latency = parse({"latency", "--min-size", "16B", "--max-size", "120",
                                "--factor", "3", "--samples", "1", "--cpu", "5"});
    check(latency.cpu == 5, "parse explicit CPU");
    check(std::get<LatencyConfig>(latency.command).sizes == std::vector<std::uint64_t>{16, 48, 120},
          "range must include its upper endpoint");

    const auto contention = std::get<ContentionConfig>(parse({"contention"}).command);
    check(contention.probe_cpu == 2 && contention.worker_cpus == std::vector{7},
          "automatic choice prefers an observed LLC peer on a separate core");
    check(placement_relationship(env, 2, 5) == "same_reported_core", "SMT sibling detection");
    check(placement_relationship(env, 2, 9) == "different_observed_last_level_caches",
          "distinct LLC detection");
    check(std::get<ContentionConfig>(parse({"contention", "--workers", "2,7"}).command).probe_cpu == 5,
          "automatic probe excludes explicit competitor CPUs");

    rejects([&] { parse({"bad"}); }, "unknown command");
    rejects([&] { parse({"latency", "--samples"}); }, "missing value");
    rejects([&] { parse({"latency", "--samples", "1", "--samples", "2"}); }, "duplicate option");
    rejects([&] { parse({"latency", "--samples", "0"}); }, "expects an integer");
    rejects([&] { parse({"latency", "--min-size", "16", "--max-size", "4"}); }, "no larger");
    rejects([&] { parse({"latency", "--min-size", "7B"}); }, "multiple of 4");
    rejects([&] { parse({"latency", "--seed", "18446744073709551616"}); }, "expects an integer");
    rejects([&] { parse({"latency", "--cpu", "0"}); }, "outside the allowed set");
    rejects([&] { parse({"bandwidth", "--mode", "copy"}); }, "read, write, or both");
    rejects([&] { parse({"bandwidth", "--size", "1GiB"}); }, "memory budget");
    rejects([&] { parse({"bandwidth", "--size", "8", "--passes", "18446744073709551615"}); },
            "expects an integer");
    rejects([&] { parse({"contention", "--cpu", "7", "--workers", "7"}); }, "must be distinct");
    rejects([&] { parse({"contention", "--workers", "7,7"}); }, "distinct CPU IDs");
    rejects([&] { parse({"contention", "--workers", "7,"}); }, "expects an integer");
    rejects([&] { parse({"contention", "--workers", "7,9", "--worker-size", "32MiB"}); },
            "memory budget");
    env.allowed = {2};
    rejects([&] { parse({"contention"}); }, "at least two CPUs");
    env.memory_available = 0;
    rejects([&] { parse({"latency"}); }, "memory budget");
}

void test_measurements() {
    using namespace aether;
    Run run;
    Series series{"test", "dependent_load", Metric::latency, 16, {}};
    for (double elapsed : {2e-8, 4e-8, 8e-8, 20e-8}) {
        run.add_sample(series, {elapsed, 2, 0});
    }
    const auto stats = summarize(series.samples, series.metric);
    check(std::abs(stats.median - 30) < 1e-10, "even-sized median in ns/access");
    check(std::abs(stats.mad - 15) < 1e-10, "median absolute deviation");
    check(series.samples.back().order == 4, "preserve sample order");
    check(value({0.5, 2, 16}, Metric::bandwidth) == 32, "bytes per second");
    check(csv_field("x,\"y\"\n") == "\"x,\"\"y\"\"\n\"", "CSV comma, quote, newline escaping");

    std::vector<std::uint64_t> words(32769, 0);
    std::stop_source source;
    check(competitor_sweep(words, 7, source.get_token()) && words.front() == 7 &&
              words.back() == 7, "streaming worker includes the last partial chunk");
    source.request_stop();
    check(!competitor_sweep(words, 3, source.get_token()) && words.front() == 7,
          "streaming worker respects stop");
}

}

int main() {
    try {
        test_chain();
        test_args();
        test_measurements();
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
