#include "aether/build.hpp"
#include "aether/environment.hpp"
#include "aether/executor.hpp"
#include "aether/measurement.hpp"
#include "aether/results.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <locale>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

constexpr std::array<std::string_view, 4> shapes{"chain", "independent", "diamond", "compute"};
constexpr std::size_t no_predecessor = std::numeric_limits<std::size_t>::max();
using Dependencies = std::array<std::size_t, 2>;

struct Options {
    std::string_view shape;
    std::size_t tasks;
    std::size_t samples;
    std::size_t iterations;
    std::vector<std::size_t> workers;
    std::filesystem::path output;
};

struct Series {
    std::string_view shape;
    std::size_t workers;
    std::size_t tasks;
    std::size_t edges;
    std::size_t iterations;
    std::uint64_t checksum;
    std::vector<double> samples;

    const char* mode() const { return workers == 0 ? "direct" : "fifo"; }
};

void print_help() {
    std::cout << R"(Usage: aether-executor-bench [options]
  --shape all|chain|independent|diamond|compute   Default all
  --tasks N           Tasks per graph, 4 to 65536. Default 4096
                      Diamond needs a multiple of four
  --workers LIST      1 to 16 distinct pool sizes from 1 to 256. Default 1,2,4
  --samples N         Measured runs per configuration, 1 to 101. Default 7
  --iterations N      Compute rounds per task, 1 to 100000. Default 2048
                      A compute graph may use at most 200 million total rounds
  --out DIR           Write raw samples, summaries, and metadata to a new directory
Each shape includes a direct single-thread reference. Graph construction,
validation, pool startup, warm-up, and result checks occur outside timing.
)";
}

std::size_t number(std::string_view text, std::string_view flag,
                   std::size_t minimum, std::size_t maximum) {
    std::size_t value = 0;
    const auto* end = text.data() + text.size();
    const auto [next, error] = std::from_chars(text.data(), end, value);
    if (error != std::errc{} || next != end || value < minimum || value > maximum) {
        throw std::invalid_argument(std::string(flag) + " expects an integer from " +
                                    std::to_string(minimum) + " to " + std::to_string(maximum));
    }
    return value;
}

std::vector<std::size_t> worker_counts(std::string_view list) {
    std::vector<std::size_t> counts;
    for (;;) {
        const auto comma = list.find(',');
        const auto count = number(list.substr(0, comma), "--workers", 1, aether::Executor::max_workers);
        if (counts.size() == 16 || std::find(counts.begin(), counts.end(), count) != counts.end()) {
            throw std::invalid_argument("--workers expects at most 16 distinct pool sizes");
        }
        counts.push_back(count);
        if (comma == std::string_view::npos) {
            return counts;
        }
        list.remove_prefix(comma + 1);
    }
}

Options parse_options(int argc, char** argv) {
    std::map<std::string_view, std::string_view> flags{
        {"--shape", "all"}, {"--tasks", "4096"}, {"--samples", "7"},
        {"--iterations", "2048"}, {"--workers", "1,2,4"}, {"--out", ""}};
    std::vector<std::string_view> seen;
    for (int i = 1; i < argc; i += 2) {
        const std::string_view key = argv[i];
        const auto option = flags.find(key);
        if (option == flags.end()) {
            throw std::invalid_argument("unknown option: " + std::string(key));
        }
        if (i + 1 >= argc || std::string_view(argv[i + 1]).starts_with("--") || argv[i + 1][0] == '\0') {
            throw std::invalid_argument("missing value for " + std::string(key));
        }
        if (std::find(seen.begin(), seen.end(), key) != seen.end()) {
            throw std::invalid_argument("duplicate option: " + std::string(key));
        }
        seen.push_back(key);
        option->second = argv[i + 1];
    }

    Options options{flags.at("--shape"), number(flags.at("--tasks"), "--tasks", 4, 65536),
                    number(flags.at("--samples"), "--samples", 1, 101),
                    number(flags.at("--iterations"), "--iterations", 1, 100000),
                    worker_counts(flags.at("--workers")), std::filesystem::path(flags.at("--out"))};
    if (options.shape != "all" && std::find(shapes.begin(), shapes.end(), options.shape) == shapes.end()) {
        throw std::invalid_argument("--shape expects all, chain, independent, diamond, or compute");
    }
    if ((options.shape == "all" || options.shape == "diamond") && options.tasks % 4 != 0) {
        throw std::invalid_argument("diamond requires a multiple of four tasks");
    }
    if ((options.shape == "all" || options.shape == "compute") &&
        options.iterations > 200000000 / options.tasks) {
        throw std::invalid_argument("compute tasks times iterations must be at most 200 million");
    }
    while (options.output.has_relative_path() && options.output.filename().empty()) {
        options.output = options.output.parent_path();
    }
    if (!options.output.empty() && std::filesystem::exists(options.output)) {
        throw std::invalid_argument("output directory already exists: " + options.output.string());
    }
    return options;
}

std::vector<Dependencies> dependencies(std::string_view shape, std::size_t tasks) {
    std::vector<Dependencies> inputs(tasks, {no_predecessor, no_predecessor});
    if (shape == "chain") {
        for (std::size_t i = 1; i < tasks; ++i) {
            inputs[i][0] = i - 1;
        }
    } else if (shape == "diamond") {
        for (std::size_t i = 0; i < tasks; i += 4) {
            if (i != 0) {
                inputs[i][0] = i - 1;
            }
            inputs[i + 1][0] = i;
            inputs[i + 2][0] = i;
            inputs[i + 3] = {i + 1, i + 2};
        }
    }
    return inputs;
}

std::uint64_t checksum(const std::vector<std::uint64_t>& values) {
    std::uint64_t result = 0xcbf29ce484222325ULL;
    for (const auto value : values) {
        result = (result ^ value) * 0x100000001b3ULL;
    }
    return result;
}

void measure_shape(std::vector<Series>& results, std::string_view shape, const Options& options) {
    const auto inputs = dependencies(shape, options.tasks);
    std::vector<std::uint64_t> values(options.tasks);
    const auto rounds = shape == "compute" ? options.iterations : std::size_t{1};

    aether::TaskGraphBuilder builder;
    std::vector<aether::TaskId> ids;
    std::vector<std::function<void()>> tasks;
    ids.reserve(options.tasks);
    tasks.reserve(options.tasks);
    for (std::size_t i = 0; i < options.tasks; ++i) {
        tasks.emplace_back([&, i, rounds] {
            std::uint64_t state = 0x9e3779b97f4a7c15ULL + i;
            for (const auto predecessor : inputs[i]) {
                if (predecessor != no_predecessor) {
                    state = std::rotl(state, 13) ^ values[predecessor];
                }
            }
            for (std::size_t round = 0; round < rounds; ++round) {
                state = std::rotl(state ^ 0xd1b54a32d192ed03ULL, 17) * 0x94d049bb133111ebULL;
            }
            values[i] = state;
        });
        ids.push_back(builder.add_task(tasks.back()));
    }
    for (std::size_t i = 0; i < options.tasks; ++i) {
        for (const auto predecessor : inputs[i]) {
            if (predecessor != no_predecessor) {
                builder.add_dependency(ids[predecessor], ids[i]);
            }
        }
    }
    const auto graph = std::move(builder).build();

    auto direct = [&] {
        for (const auto& task : tasks) {
            task();
        }
    };
    direct();
    const auto expected = values;
    const auto digest = checksum(expected);
    std::vector<std::uint64_t> initial;
    initial.reserve(expected.size());
    for (const auto value : expected) {
        initial.push_back(~value);
    }
    auto verify = [&] {
        if (values != expected) {
            throw std::runtime_error(std::string(shape) + " produced a result different from the direct reference");
        }
    };
    auto measure = [&](std::size_t workers, auto execute) {
        Series series{shape, workers, graph.size(), graph.edge_count(), rounds, digest, {}};
        series.samples.reserve(options.samples);
        std::copy(initial.begin(), initial.end(), values.begin());
        execute();  // Warm the configuration and check it before timing.
        verify();
        for (std::size_t sample = 0; sample < options.samples; ++sample) {
            std::copy(initial.begin(), initial.end(), values.begin());
            const auto start = aether::Clock::now();
            execute();
            const auto elapsed = std::chrono::duration<double>(aether::Clock::now() - start).count();
            verify();
            if (!(elapsed > 0)) {
                throw std::runtime_error("elapsed time rounded to zero; increase the workload");
            }
            series.samples.push_back(elapsed);
        }
        results.push_back(std::move(series));
    };

    measure(0, direct);
    for (const auto workers : options.workers) {
        aether::Executor executor(workers);
        measure(workers, [&] { executor.run(graph); });
    }
}

double median(std::vector<double> values) {
    std::sort(values.begin(), values.end());
    const auto mid = values.size() / 2;
    return values.size() % 2 ? values[mid] : (values[mid - 1] + values[mid]) / 2;
}

void write_results(std::ostream& out, const std::vector<Series>& results, bool summaries) {
    out << std::setprecision(std::numeric_limits<double>::max_digits10)
        << "shape,mode,workers,tasks,edges,iterations_per_task,";
    if (summaries) {
        out << "sample_count,median_elapsed_seconds,mad_elapsed_seconds,min_elapsed_seconds,"
               "max_elapsed_seconds,tasks_per_second_at_median_elapsed,checksum\n";
    } else {
        out << "sample,elapsed_seconds,tasks_per_second,checksum\n";
    }
    for (const auto& series : results) {
        const auto prefix = [&] {
            out << series.shape << ',' << series.mode() << ',' << series.workers << ','
                << series.tasks << ',' << series.edges << ',' << series.iterations << ',';
        };
        if (summaries) {
            const auto center = median(series.samples);
            auto deviations = series.samples;
            for (auto& point : deviations) {
                point = std::abs(point - center);
            }
            const auto [low, high] = std::minmax_element(series.samples.begin(), series.samples.end());
            prefix();
            out << series.samples.size() << ',' << center << ',' << median(std::move(deviations))
                << ',' << *low << ',' << *high << ',' << series.tasks / center << ',' << series.checksum << '\n';
        } else {
            for (std::size_t i = 0; i < series.samples.size(); ++i) {
                const auto elapsed = series.samples[i];
                prefix();
                out << i + 1 << ',' << elapsed << ',' << series.tasks / elapsed << ',' << series.checksum << '\n';
            }
        }
    }
}

template <typename Write>
void csv_file(const std::filesystem::path& directory, std::string_view filename, Write write) {
    const auto path = directory / filename;
    std::ofstream out(path, std::ios::binary);
    if (!out) {
        throw std::runtime_error("cannot open " + path.string());
    }
    write(out);
    out.close();
    if (!out) {
        throw std::runtime_error("could not finish writing " + path.string());
    }
}

void save(const Options& options, const aether::Environment& env, const std::vector<Series>& results,
          const std::string& started) {
    aether::save_results(options.output, env, nullptr);
    csv_file(options.output, "samples.csv", [&](auto& out) { write_results(out, results, false); });
    csv_file(options.output, "summary.csv", [&](auto& out) { write_results(out, results, true); });
    csv_file(options.output, "run.csv", [&](auto& out) {
        const std::string_view build_type = AETHER_BUILD_TYPE;
        out << "key,value\nschema_version,1\nproject_version," << AETHER_SUITE_VERSION
            << "\ncommand,aether-executor-bench\nstarted_utc," << started
            << "\nbuild_type," << (build_type.empty() ? "unspecified" : build_type)
            << "\ncompiler," << aether::csv_field(AETHER_COMPILER)
            << "\ncompiler_reported_version," << aether::csv_field(__VERSION__)
            << "\nclock,std::chrono::steady_clock"
            << "\nshape," << options.shape << "\ntasks," << options.tasks
            << "\nsamples_per_series," << options.samples
            << "\ncompute_iterations_per_task," << options.iterations
            << "\nthreads_affinity,not_requested"
            << "\ndirect_reference,topological callable loop on caller thread"
            << "\ngraph_build_validation_and_pool_lifetime,outside_timing"
            << "\nverification_and_reset,outside_timing"
            << "\nexecutor_run_setup_and_wait,inside_timing\nworker_counts,\"";
        for (std::size_t i = 0; i < options.workers.size(); ++i) {
            if (i != 0) {
                out << ',';
            }
            out << options.workers[i];
        }
        out << "\"\n";
    });
}

std::string utc_now() {
    const auto now = std::time(nullptr);
    std::ostringstream out;
    if (const auto* utc = std::gmtime(&now)) {
        out << std::put_time(utc, "%Y-%m-%dT%H:%M:%SZ");
    }
    return out.str();
}

}

int main(int argc, char** argv) {
    std::locale::global(std::locale::classic());
    if (argc == 2 && (std::string_view(argv[1]) == "--help" || std::string_view(argv[1]) == "-h")) {
        print_help();
        return 0;
    }
    try {
        const auto options = parse_options(argc, argv);
        const auto env = aether::discover();
        const auto started = utc_now();
        std::vector<Series> results;
        for (const auto shape : shapes) {
            if (options.shape == "all" || options.shape == shape) {
                measure_shape(results, shape, options);
            }
        }
        if (!options.output.empty()) {
            save(options, env, results, started);
            std::cout << "CSV directory: " << options.output.string() << '\n';
        }
        write_results(std::cout, results, true);
        std::cout << "All timed results matched the direct reference.\n";
        return 0;
    } catch (const aether::TaskExecutionError& error) {
        std::cerr << "aether-executor-bench: task " << error.task_index() << ": " << error.what() << '\n';
        try {
            std::rethrow_exception(error.cause());
        } catch (const std::exception& cause) {
            std::cerr << cause.what() << '\n';
        } catch (...) {
            std::cerr << "task threw a non-standard exception\n";
        }
    } catch (const std::invalid_argument& error) {
        std::cerr << "aether-executor-bench: " << error.what() << "\nSee --help.\n";
        return 2;
    } catch (const std::bad_alloc&) {
        std::cerr << "aether-executor-bench: allocation failed; reduce the task count or worker count\n";
    } catch (const std::exception& error) {
        std::cerr << "aether-executor-bench: " << error.what() << '\n';
    }
    return 1;
}
