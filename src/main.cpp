
#include "aether/build.hpp"
#include "aether/cli.hpp"

#include <chrono>
#include <ctime>
#include <exception>
#include <iomanip>
#include <iostream>
#include <locale>
#include <new>
#include <sstream>
#include <stdexcept>
#include <type_traits>
#include <vector>

namespace {

std::string sizes_label(const std::vector<std::uint64_t>& sizes) {
    std::ostringstream out;
    for (std::size_t i = 0; i < sizes.size(); ++i) {
        if (i != 0) {
            out << ',';
        }
        out << sizes[i];
    }
    return out.str();
}

std::string utc_now() {
    const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::ostringstream out;
    if (const auto* utc = std::gmtime(&now)) {
        out << std::put_time(utc, "%Y-%m-%dT%H:%M:%SZ");
    }
    return out.str();
}

aether::Run measure(const aether::Options& options, const aether::Environment& env,
                    std::span<const std::string_view> arguments) {
    using namespace aether;
    Run run;
    run.metadata = {{"schema_version", "1"}, {"suite_version", AETHER_SUITE_VERSION},
                    {"command", std::string(arguments.front())}, {"started_utc", utc_now()},
                    {"build_type", std::string_view(AETHER_BUILD_TYPE).empty() ? "unspecified" : AETHER_BUILD_TYPE},
                    {"compiler", AETHER_COMPILER}, {"compiler_reported_version", __VERSION__},
                    {"clock", "std::chrono::steady_clock"},
                    {"clock_tick_seconds", std::to_string(Clock::period::num) + "/" +
                                               std::to_string(Clock::period::den)},
                    {"working_buffer_budget_bytes", std::to_string(memory_budget(env.memory_available))}};
    for (std::size_t i = 1; i < arguments.size(); ++i) {
        run.metadata.emplace_back("argument_" + std::to_string(i), arguments[i]);
    }
    auto set = [&](const char* key, std::uint64_t value) {
        run.metadata.emplace_back(key, std::to_string(value));
    };
    std::visit([&](const auto& config) {
        using Config = std::decay_t<decltype(config)>;
        if constexpr (std::is_same_v<Config, LatencyConfig>) {
            run.metadata.emplace_back("working_set_bytes", sizes_label(config.sizes));
            set("minimum_loads", config.min_loads);
            set("seed", config.seed);
            set("samples_per_series", config.samples);
            run.placements.push_back(pin_thread("probe", options.cpu));
            run_latency(run, config);
        } else if constexpr (std::is_same_v<Config, BandwidthConfig>) {
            set("working_set_bytes", config.size);
            set("passes", config.passes);
            set("samples_per_series", config.samples);
            run.metadata.emplace_back("mode", config.read && config.write ? "both" :
                                               config.read ? "read" : "write");
            run.placements.push_back(pin_thread("probe", options.cpu));
            run_bandwidth(run, config);
        } else if constexpr (std::is_same_v<Config, ContentionConfig>) {
            set("probe_working_set_bytes", config.probe_size);
            set("worker_size_bytes_each", config.worker_size);
            set("pairs", config.pairs);
            set("seed", config.seed);
            set("minimum_loads", config.min_loads);
            run.metadata.emplace_back("probe_selection", options.cpu ? "explicit" : "automatic");
            run_contention(run, env, config);
        } else if constexpr (std::is_same_v<Config, Smoke>) {
            run_smoke(run, env);
        }
    }, options.command);
    return run;
}

}

int main(int argc, char** argv) {
    using namespace aether;
    std::locale::global(std::locale::classic());
    std::vector<std::string_view> arguments;
    for (int i = 1; i < argc; ++i) {
        arguments.emplace_back(argv[i]);
    }
    if (arguments.empty() || (arguments.size() == 1 &&
        (arguments[0] == "help" || arguments[0] == "-h" || arguments[0] == "--help")) ||
        (arguments.size() == 2 && (arguments[1] == "--help" || arguments[1] == "-h") &&
         (arguments[0] == "topology" || arguments[0] == "latency" || arguments[0] == "bandwidth" ||
          arguments[0] == "contention" || arguments[0] == "smoke"))) {
        std::cout << help();
        return 0;
    }

    try {
        const auto env = discover();
        const auto options = parse_args(arguments, env);
        if (!options.output.empty() && std::filesystem::exists(options.output)) {
            throw std::invalid_argument("output directory already exists: " + options.output.string());
        }
        if (std::holds_alternative<Topology>(options.command)) {
            print_topology(std::cout, env);
            if (!options.output.empty()) {
                save_results(options.output, env, nullptr);
            }
        } else {
            const auto run = measure(options, env, arguments);
            print_run(std::cout, run);
            if (!options.output.empty()) {
                save_results(options.output, env, &run);
            }
        }
        if (!options.output.empty()) {
            std::cout << "CSV directory: " << options.output.string() << '\n';
        }
        return 0;
    } catch (const std::invalid_argument& error) {
        std::cerr << "aether-bench: " << error.what() << "\nSee aether-bench --help.\n";
        return 2;
    } catch (const std::bad_alloc&) {
        std::cerr << "aether-bench: allocation failed; reduce the working-set size or worker count\n";
    } catch (const std::exception& error) {
        std::cerr << "aether-bench: " << error.what() << '\n';
    }
    return 1;
}
