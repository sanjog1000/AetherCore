
#pragma once

#include "aether/benchmarks.hpp"

#include <filesystem>
#include <optional>
#include <span>
#include <string_view>
#include <variant>

namespace aether {

struct Topology {};
struct Smoke {};
using Command = std::variant<Topology, LatencyConfig, BandwidthConfig, ContentionConfig, Smoke>;

struct Options {
    Command command;
    std::optional<int> cpu;
    std::filesystem::path output;
};

Options parse_args(std::span<const std::string_view> args, const Environment& env);
std::string_view help();
void run_smoke(Run& run, const Environment& env);

}
