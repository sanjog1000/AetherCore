
#include "aether/cli.hpp"

#include <algorithm>
#include <charconv>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>

namespace aether {
namespace {

constexpr std::uint64_t kib = 1024;
constexpr std::uint64_t mib = 1024 * kib;
constexpr std::uint64_t gib = 1024 * mib;
constexpr std::size_t max_workers = 8;

using Flags = std::map<std::string_view, std::string_view>;

[[noreturn]] void invalid(std::string message) {
    throw std::invalid_argument(std::move(message));
}

std::uint64_t integer(std::string_view text, std::string_view flag,
                      std::uint64_t minimum = 0,
                      std::uint64_t maximum = std::numeric_limits<std::uint64_t>::max()) {
    std::uint64_t result = 0;
    const auto end = text.data() + text.size();
    const auto [next, ec] = std::from_chars(text.data(), end, result);
    if (ec != std::errc{} || next != end || result < minimum || result > maximum) {
        invalid(std::string(flag) + " expects an integer from " + std::to_string(minimum) +
                " to " + std::to_string(maximum));
    }
    return result;
}

std::uint64_t size_bytes(std::string_view label, std::string_view flag, std::uint64_t alignment) {
    auto multiplier = std::uint64_t{1};
    for (const auto& [suffix, scale] : {std::pair{"GiB", gib}, {"MiB", mib}, {"KiB", kib}, {"B", std::uint64_t{1}}}) {
        if (label.ends_with(suffix)) {
            label.remove_suffix(std::string_view(suffix).size());
            multiplier = scale;
            break;
        }
    }
    const auto bytes = integer(label, flag, 1, std::numeric_limits<std::uint64_t>::max() / multiplier) *
                       multiplier;
    if (bytes % alignment != 0) {
        invalid(std::string(flag) + " must be a multiple of " + std::to_string(alignment) + " bytes");
    }
    return bytes;
}

std::string_view get(const Flags& flags, std::string_view flag, std::string_view fallback) {
    const auto item = flags.find(flag);
    return item == flags.end() ? fallback : item->second;
}

std::uint64_t size_or(const Flags& flags, std::string_view flag, std::uint64_t fallback,
                      std::uint64_t alignment) {
    const auto item = flags.find(flag);
    return item == flags.end() ? fallback - fallback % alignment :
                                size_bytes(item->second, flag, alignment);
}

void validate_size(std::uint64_t bytes, std::uint64_t budget, bool chase) {
    if (bytes == 0 || bytes > budget || bytes > std::numeric_limits<std::size_t>::max()) {
        invalid("working buffers exceed the available memory budget (" + std::to_string(budget) +
                " bytes) or leave no room for a working set");
    }
    if (chase && bytes / sizeof(Node) > std::numeric_limits<Node>::max()) {
        invalid("pointer chain exceeds UINT32_MAX nodes");
    }
}

int cpu_id(std::string_view text, std::string_view flag, const Environment& env) {
    const auto id = static_cast<int>(integer(text, flag, 0, std::numeric_limits<int>::max()));
    if (env.allowed.empty()) {
        invalid("allowed CPU set is unavailable; cannot validate " + std::string(flag));
    }
    if (std::find(env.allowed.begin(), env.allowed.end(), id) == env.allowed.end()) {
        invalid("CPU " + std::to_string(id) + " is outside the allowed set " + cpu_list(env.allowed));
    }
    return id;
}

std::vector<int> worker_ids(std::string_view list, const Environment& env) {
    std::vector<int> cpus;
    std::set<int> seen;
    for (;;) {
        const auto comma = list.find(',');
        const auto id = cpu_id(list.substr(0, comma), "--workers", env);
        if (!seen.insert(id).second || cpus.size() == max_workers) {
            invalid("--workers expects at most 8 distinct CPU IDs");
        }
        cpus.push_back(id);
        if (comma == std::string_view::npos) {
            return cpus;
        }
        list.remove_prefix(comma + 1);
    }
}

LatencyConfig latency_config(const Flags& flags, std::uint64_t budget) {
    const auto upper = size_or(flags, "--max-size", std::min(8 * mib, budget), sizeof(Node));
    const auto lower = size_or(flags, "--min-size", std::min(4 * kib, upper), sizeof(Node));
    if (lower > upper) {
        invalid("--min-size must be no larger than --max-size");
    }
    validate_size(upper, budget, true);
    const auto factor = integer(get(flags, "--factor", "2"), "--factor", 2, 16);
    LatencyConfig config{{}, integer(get(flags, "--loads", "1000000"), "--loads", 1),
                         integer(get(flags, "--seed", "42"), "--seed"),
                         static_cast<std::size_t>(integer(get(flags, "--samples", "5"), "--samples", 1, 101))};
    for (auto bytes = lower; bytes < upper;) {
        config.sizes.push_back(bytes);
        bytes = bytes <= upper / factor ? bytes * factor : upper;
    }
    config.sizes.push_back(upper);
    return config;
}

BandwidthConfig bandwidth_config(const Flags& flags, std::uint64_t budget) {
    const auto size = size_or(flags, "--size", std::min(16 * mib, budget), sizeof(std::uint64_t));
    validate_size(size, budget, false);
    const auto mode = get(flags, "--mode", "both");
    if (mode != "both" && mode != "read" && mode != "write") {
        invalid("--mode expects read, write, or both");
    }
    const auto default_passes = std::max<std::uint64_t>(4, (64 * mib + std::min(size, 64 * mib) - 1) /
                                                            std::min(size, 64 * mib));
    const auto passes = integer(get(flags, "--passes", std::to_string(default_passes)), "--passes", 1,
                                std::numeric_limits<std::uint64_t>::max() / size);
    return {size, passes,
            static_cast<std::size_t>(integer(get(flags, "--samples", "5"), "--samples", 1, 101)),
            mode != "write", mode != "read"};
}

ContentionConfig contention_config(const Flags& flags, const Environment& env,
                                   std::optional<int> probe, std::uint64_t budget) {
    if (env.allowed.size() < 2) {
        invalid("contention needs at least two CPUs in the allowed CPU set");
    }
    std::vector<int> workers;
    if (flags.contains("--workers")) {
        workers = worker_ids(flags.at("--workers"), env);
    }
    if (!probe) {
        const auto available = std::find_if(env.allowed.begin(), env.allowed.end(), [&](int cpu) {
            return std::find(workers.begin(), workers.end(), cpu) == workers.end();
        });
        if (available == env.allowed.end()) {
            invalid("every allowed CPU was assigned to a competitor; select a distinct probe CPU");
        }
        probe = *available;
    }
    if (workers.empty()) {
        workers.push_back(competitor_candidates(env, *probe).front());
    }
    if (std::find(workers.begin(), workers.end(), *probe) != workers.end()) {
        invalid("probe and competitor CPUs must be distinct");
    }

    const auto probe_size = size_or(flags, "--size", std::min(4 * mib, budget / 4), sizeof(Node));
    validate_size(probe_size, budget, true);
    const auto per_worker_budget = (budget - probe_size) / workers.size();
    const auto worker_size = size_or(flags, "--worker-size", std::min(16 * mib, per_worker_budget),
                                     sizeof(std::uint64_t));
    validate_size(worker_size, per_worker_budget, false);
    return {probe_size, worker_size, integer(get(flags, "--loads", "1000000"), "--loads", 1),
            integer(get(flags, "--seed", "42"), "--seed"),
            static_cast<std::size_t>(integer(get(flags, "--pairs", "5"), "--pairs", 1, 101)),
            *probe, std::move(workers)};
}

}

Options parse_args(std::span<const std::string_view> args, const Environment& env) {
    if (args.empty()) {
        invalid("select a command");
    }
    const auto command = args.front();
    std::set<std::string_view> permitted{"--out"};
    if (command == "latency") {
        permitted.insert({"--cpu", "--min-size", "--max-size", "--factor", "--loads", "--seed", "--samples"});
    } else if (command == "bandwidth") {
        permitted.insert({"--cpu", "--size", "--mode", "--passes", "--samples"});
    } else if (command == "contention") {
        permitted.insert({"--cpu", "--workers", "--size", "--worker-size", "--loads", "--seed", "--pairs"});
    } else if (command != "topology" && command != "smoke") {
        invalid("unknown command: " + std::string(command));
    }

    Flags flags;
    for (std::size_t i = 1; i < args.size(); i += 2) {
        const auto flag = args[i];
        if (!permitted.contains(flag)) {
            invalid("unknown option for " + std::string(command) + ": " + std::string(flag));
        }
        if (i + 1 == args.size() || args[i + 1].empty() || args[i + 1].starts_with("--")) {
            invalid("missing value for " + std::string(flag));
        }
        if (!flags.emplace(flag, args[i + 1]).second) {
            invalid("duplicate option: " + std::string(flag));
        }
    }

    Options result{Topology{}, {}, std::filesystem::path(get(flags, "--out", ""))};
    while (result.output.has_relative_path() && result.output.filename().empty()) {
        result.output = result.output.parent_path();
    }
    if (flags.contains("--cpu")) {
        result.cpu = cpu_id(flags.at("--cpu"), "--cpu", env);
    }
    const auto budget = memory_budget(env.memory_available);
    if (command == "latency") {
        result.command = latency_config(flags, budget);
    } else if (command == "bandwidth") {
        result.command = bandwidth_config(flags, budget);
    } else if (command == "contention") {
        result.command = contention_config(flags, env, result.cpu, budget);
    } else if (command == "smoke") {
        result.command = Smoke{};
    }
    return result;
}

void run_smoke(Run& run, const Environment& env) {
    constexpr auto smoke_budget = 4 * kib + 256 * kib;
    if (memory_budget(env.memory_available) < smoke_budget) {
        invalid("smoke needs a working-buffer budget of at least 266240 bytes");
    }
    run.metadata.emplace_back("latency_working_set_bytes", "4096,65536");
    run.metadata.emplace_back("bandwidth_working_set_bytes", "262144");
    run.metadata.emplace_back("bandwidth_passes", "32");
    run.metadata.emplace_back("minimum_loads", "100000");
    run.metadata.emplace_back("samples_per_series", "3");
    run.metadata.emplace_back("seed", "42");
    run.placements.push_back({"standalone", {}, "not_requested", {}});
    run_latency(run, {{4 * kib, 64 * kib}, 100000, 42, 3});
    run_bandwidth(run, {256 * kib, 32, 3, true, true});
    if (env.allowed.size() >= 2) {
        const auto probe = env.allowed.front();
        run.metadata.emplace_back("contention", "ran");
        run.metadata.emplace_back("contention_probe_bytes", "4096");
        run.metadata.emplace_back("contention_worker_bytes_each", "262144");
        run.metadata.emplace_back("contention_pairs", "2");
        run_contention(run, env, {4 * kib, 256 * kib, 100000, 42, 2, probe,
                                  {competitor_candidates(env, probe).front()}});
    } else {
        run.metadata.emplace_back("contention", "skipped: fewer than two known allowed CPUs");
    }
}

std::string_view help() {
    return R"(Usage: aether-bench <command> [options]

  topology     Report CPU, cache, OS, and affinity information.
  latency      Random dependent loads across a working-set range.
  bandwidth    Sequential loads and stores over one working set.
  contention   Paired latency samples with and without memory competitors.
  smoke        Small latency, bandwidth, and (when possible) contention run.

All commands accept --out DIR to save CSV files in a new directory.
Sizes are integer bytes or use B, KiB, MiB, GiB suffixes.
--cpu ID pins the measurement thread for latency, bandwidth, or contention.

latency options
  --min-size SIZE   Default 4KiB (bounded by max).
  --max-size SIZE   Default up to 8MiB.
  --factor N        Size multiplier, 2 through 16. Default 2.
  --loads N         Minimum dependent loads per sample. Default 1000000.
  --seed N          Unsigned 64-bit chain seed. Default 42.
  --samples N       Samples per size, 1 through 101. Default 5.

bandwidth options
  --size SIZE       Default up to 16MiB.
  --mode MODE       read, write, or both. Default both.
  --passes N        Full sweeps per sample. Default >=4 and >=64MiB per sample.
  --samples N       Samples per mode, 1 through 101. Default 5.

contention options
  --cpu ID          Probe CPU. Default first allowed non-worker CPU.
  --workers LIST    Comma-separated CPU IDs (1 to 8). Default one topology candidate.
  --size SIZE       Probe working set. Default up to 4MiB.
  --worker-size SIZE  Working set per competitor. Default up to 16MiB.
  --loads N         Minimum dependent loads per sample. Default 1000000.
  --seed N          Unsigned 64-bit chain seed. Default 42.
  --pairs N         Samples per phase, 1 through 101. Default 5.

Examples
  aether-bench topology
  aether-bench smoke --out results/smoke
  aether-bench latency --min-size 4KiB --max-size 32MiB --samples 9
  aether-bench bandwidth --size 64MiB --mode write --passes 8
  aether-bench contention --size 1MiB --worker-size 16MiB --pairs 7
)";
}

}
