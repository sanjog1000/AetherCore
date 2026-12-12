#include "aether/benchmarks.hpp"
#include "aether/build.hpp"
#include "aether/executor.hpp"
#include "image_pipeline.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <locale>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace {

using namespace aether;
namespace fs = std::filesystem;
constexpr std::array<std::string_view, 4> shapes{"reuse", "compute", "mixed", "adverse"};
constexpr std::array<std::string_view, 6> round3_shapes{"mixed", "adverse", "pressure", "compute", "uneven", "nohint"};

constexpr std::array<std::string_view, 9> round4_shapes{
    "mixed", "adverse", "pressure", "compute", "uneven", "nohint", "pressure-mixed", "adverse-wide", "image"};

struct Variant {
    std::string_view label;
    SchedulingPolicy policy;
    ContentionOptions scoring;
};

std::vector<Variant> variants(bool round3, unsigned bound, bool round4 = false) {
    std::vector<Variant> result{{"fifo", SchedulingPolicy::fifo, {}},
                                {"locality", SchedulingPolicy::locality, {}}};
    if (round3) {
        result.insert(result.end(), {
            {"contention", SchedulingPolicy::contention, {true, true, true, bound}},
            {"queue-only", SchedulingPolicy::contention, {true, false, true, bound}},
            {"sharing-only", SchedulingPolicy::contention, {false, true, true, bound}},
            {"no-reuse", SchedulingPolicy::contention, {true, true, false, bound}},
        });
    }
    if (round4) {
        result.push_back({"contention-v2", SchedulingPolicy::contention_v2, {true, true, true, bound}});
    }
    return result;
}

struct Pool {
    Variant variant;
    std::unique_ptr<Executor> executor;
};

std::span<const std::string_view> selected_shapes(bool round3, bool round4) {
    if (round4) {
        return round4_shapes;
    }
    if (round3) {
        return round3_shapes;
    }
    return shapes;
}

struct Config {
    std::string_view shape;
    std::size_t regions, steps, bytes, loads, compute, pairs;
    std::uint64_t seed;
    bool hints, trace, round3, round4;
    unsigned max_bypasses;
    std::string_view policy;
    std::size_t image_side, band_rows;
    ExecutorOptions placement;
    fs::path output;
};

struct Task {
    std::size_t region = no_trace_index;
    std::size_t loads = 0;
    std::vector<std::size_t> parents;
};

struct SampleRow {
    std::string_view shape;
    std::string_view policy;
    std::size_t tasks, edges, regions, pair, order;
    double seconds;
    std::uint64_t checksum;
};

struct TracedRun {
    std::size_t order;
    std::string_view shape;
    std::size_t pool;
    RunTrace trace;
    std::vector<RegionId> region_ids;
};

void help() {
    std::cout << R"(Usage: aether-locality-bench [options]
  --round3           Compare FIFO, locality, contention and three ablations
  --round4           Include contention-v2 and enable pressure-mixed, adverse-wide and image
  --policy LABEL     Round 4 only: select one variant or all (default)
  --image-side N     Square image width, 8 to 4096. Default 1024
  --band-rows N      Rows per image task band, up to 512 bands. Default 8
  --shape all|reuse|compute|mixed|adverse   Default all for Round 2
  --shape all|mixed|adverse|pressure|compute|uneven|nohint   For --round3
  --max-bypasses N   Round 3 progress limit, 0 to 4. Default 4
  --workers N        Worker count, 1 to 64. Default 4
  --placement auto|none                    Default auto
  --cpus LIST        Explicit distinct CPU IDs. Overrides worker count and placement
  --regions N        Region groups, 2 to 32. Default 4
  --steps N          Tasks or stages per group, 1 to 1024. Default 64
  --bytes N          Bytes per region, multiple of 4 from 4 to 8388608. Default 524288
  --loads N          Dependent loads per memory task. Default 16384
  --compute N        Mixing rounds per independent compute task. Default 256
  --seed N           Unsigned 64-bit seed. Default 42
  --pairs N          Matched trials per shape, 1 to 51. Default 12
  --hints on|off     Region declarations. Default on (compute never declares hints)
  --trace            Instrument a diagnostic run, at most 4 pairs and 4096 tasks per graph
  --out DIR          Save CSV results in a new directory. Required with --trace
)";
}

std::uint64_t number(std::string_view value, std::string_view flag, std::uint64_t min, std::uint64_t max) {
    std::uint64_t result = 0;
    const auto end = value.data() + value.size();
    const auto [next, error] = std::from_chars(value.data(), end, result);
    if (error != std::errc{} || next != end || result < min || result > max) {
        throw std::invalid_argument(std::string(flag) + " expects an integer from " +
                                    std::to_string(min) + " to " + std::to_string(max));
    }
    return result;
}

Config parse(int argc, char** argv) {
    std::map<std::string_view, std::string_view> flags;
    bool trace = false, round3 = false, round4 = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view key = argv[i];
        if (key == "--trace" && !trace) {
            trace = true;
            continue;
        }
        if (key == "--round3" && !round3) {
            round3 = true;
            continue;
        }
        if (key == "--round4" && !round4) {
            round4 = true;
            continue;
        }
        if (key == "--round3" || key == "--round4" || key == "--trace" || i + 1 == argc || std::string_view(argv[i + 1]).starts_with("--") ||
            argv[i + 1][0] == '\0') {
            throw std::invalid_argument("duplicate flag or missing option value: " + std::string(key));
        }
        if (!flags.emplace(key, argv[++i]).second) {
            throw std::invalid_argument("duplicate option: " + std::string(key));
        }
    }
    const auto get = [&](std::string_view key, std::string_view fallback) {
        const auto item = flags.find(key);
        if (item == flags.end()) {
            return fallback;
        }
        const auto value = item->second;
        flags.erase(item);
        return value;
    };
    const auto n = [&](std::string_view key, std::string_view fallback, std::size_t min, std::size_t max) {
        return static_cast<std::size_t>(number(get(key, fallback), key, min, max));
    };
    Config c{get("--shape", "all"), n("--regions", "4", 2, 32), n("--steps", "64", 1, 1024),
             n("--bytes", "524288", 4, 8388608), n("--loads", "16384", 1, 1000000),
             n("--compute", "256", 1, 100000), n("--pairs", "12", 1, 51),
             number(get("--seed", "42"), "--seed", 0, std::numeric_limits<std::uint64_t>::max()),
             true, trace, round3 || round4, round4, 4, "all", 1024, 8, {}, fs::path(get("--out", ""))};
    if (round3 && round4) {
        throw std::invalid_argument("choose either --round3 or --round4");
    }
    if (round4) {
        c.policy = get("--policy", "all");
        const auto available = variants(true, 4, true);
        if (c.policy != "all" && std::none_of(available.begin(), available.end(),
                                              [&](const auto& v) { return v.label == c.policy; })) {
            throw std::invalid_argument("unknown Round 4 policy");
        }
        if (c.shape == "image" || c.shape == "all") {
            c.image_side = n("--image-side", "1024", 8, 4096);
            c.band_rows = n("--band-rows", "8", 1, c.image_side);
        }
    }
    if (c.round3) {
        c.max_bypasses = static_cast<unsigned>(n("--max-bypasses", "4", 0, 4));
    }
    const auto candidates = selected_shapes(c.round3, c.round4);
    const auto hints = get("--hints", "on");
    if ((c.shape != "all" && std::find(candidates.begin(), candidates.end(), c.shape) == candidates.end()) ||
        (hints != "off" && hints != "on") || c.bytes % sizeof(Node) != 0) {
        throw std::invalid_argument("invalid shape, hint mode, or region byte alignment");
    }
    c.hints = hints == "on";
    if (flags.contains("--cpus")) {
        if (flags.contains("--workers") || flags.contains("--placement")) {
            throw std::invalid_argument("--cpus supplies both worker count and placement");
        }
        auto list = get("--cpus", "");
        for (;;) {
            const auto comma = list.find(',');
            if (c.placement.cpus.size() == 64) {
                throw std::invalid_argument("--cpus accepts up to 64 IDs");
            }
            c.placement.cpus.push_back(static_cast<int>(number(list.substr(0, comma), "--cpus", 0,
                                                                std::numeric_limits<int>::max())));
            if (comma == std::string_view::npos) {
                break;
            }
            list.remove_prefix(comma + 1);
        }
        c.placement.workers = c.placement.cpus.size();
        c.placement.placement = PlacementMode::explicit_cpus;
    } else {
        c.placement.workers = n("--workers", "4", 1, 64);
        const auto mode = get("--placement", "auto");
        if (mode != "auto" && mode != "none") {
            throw std::invalid_argument("--placement expects auto or none");
        }
        c.placement.placement = mode == "auto" ? PlacementMode::automatic : PlacementMode::unpinned;
    }
    if (!flags.empty()) {
        throw std::invalid_argument("unknown option: " + std::string(flags.begin()->first));
    }
    while (c.output.has_relative_path() && c.output.filename().empty()) {
        c.output = c.output.parent_path();
    }
    if ((!c.output.empty() && fs::exists(c.output)) || (trace && (c.output.empty() || c.pairs > 4))) {
        throw std::invalid_argument("choose a new output directory; tracing requires --out and up to four pairs");
    }
    return c;
}

std::vector<Task> make_tasks(std::string_view shape, const Config& c) {
    const bool diamonds = shape == "mixed" || shape == "nohint";
    const bool uneven = shape == "uneven";
    const bool wide = shape == "adverse-wide";
    const bool pressure = shape == "pressure" || shape == "pressure-mixed";
    const auto count = c.steps * (diamonds ? 4 * c.regions : pressure ? 3 : wide ? c.regions + 2 :
                                  shape == "adverse" || uneven ? c.regions + 1 : c.regions);
    const auto repeats = shape == "compute" ? c.compute : c.loads;
    if (count > 65536 || count > 250000000 / repeats || (c.trace && count > 4096)) {
        throw std::invalid_argument("graph exceeds task, work, or trace budget");
    }
    std::vector<Task> tasks;
    tasks.reserve(count);
    if (pressure) {
        for (std::size_t step = 0; step < c.steps; ++step) {
            const auto i = tasks.size();
            const auto parents = step == 0 ? std::vector<std::size_t>{} : std::vector{i - 1};
            tasks.push_back({0, c.loads, parents});
            tasks.push_back({shape == "pressure-mixed" ? no_trace_index : 1, c.loads, parents});
            tasks.push_back({0, std::max<std::size_t>(1, c.loads / 64), {i, i + 1}});
        }
        return tasks;
    }
    if (wide) {
        const auto short_loads = std::max<std::size_t>(1, c.loads / 64);
        for (std::size_t step = 0; step < c.steps; ++step) {
            const auto root = tasks.size();
            Task producer{0, short_loads, {}};
            if (step != 0) {
                const auto previous = root - (c.regions + 2);
                producer.parents = {previous + 1, previous + 2};
            }
            tasks.push_back(std::move(producer));
            tasks.push_back({1, short_loads, {root}});
            tasks.push_back({1, short_loads, {root}});
            for (std::size_t j = 1; j < c.regions; ++j) {
                tasks.push_back({0, short_loads, {root}});
            }
        }
        return tasks;
    }
    if (shape == "adverse" || uneven) {
        const auto half = std::max<std::size_t>(1, c.loads / 64);
        for (std::size_t step = 0; step < c.steps; ++step) {
            const auto root = tasks.size();
            Task producer{0, half, {}};
            if (step != 0) {
                producer.parents.push_back(root - c.regions);
            }
            tasks.push_back(std::move(producer));
            tasks.push_back({1, half, {root}});  // Only this child gates the next stage.
            for (std::size_t j = 1; j < c.regions; ++j) {
                tasks.push_back({0, uneven ? c.loads : half, {root}});
            }
        }
        return tasks;
    }
    for (std::size_t step = 0; step < c.steps; ++step) {
        for (std::size_t region = 0; region < c.regions; ++region) {
            if (diamonds) {
                const auto i = tasks.size();
                Task root{region, c.loads, {}};
                if (step != 0) {
                    root.parents.push_back(i - 4 * c.regions + 3);
                }
                tasks.push_back(std::move(root));
                tasks.push_back({region, c.loads, {i}});
                tasks.push_back({region, c.loads, {i}});
                tasks.push_back({region, c.loads, {i + 1, i + 2}});
            } else {
                tasks.push_back({shape == "compute" ? no_trace_index : region, c.loads, {}});
            }
        }
    }
    return tasks;
}

std::uint64_t digest(const std::vector<std::uint64_t>& values) {
    std::uint64_t result = 0xcbf29ce484222325ULL;
    for (const auto value : values) {
        result = (result ^ value) * 0x100000001b3ULL;
    }
    return result;
}

template<class Reset, class Verify>
void measure_graph(const Config& c, std::string_view shape, std::span<const Pool> pools,
                   const TaskGraph& graph, std::size_t region_count, std::uint64_t checksum,
                   const Reset& reset, const Verify& verify,
                   std::vector<SampleRow>& samples, std::vector<TracedRun>& traces) {
    for (const auto& pool : pools) {
        reset();
        pool.executor->run(graph);
        verify();
    }
    for (std::size_t pair = 1; pair <= c.pairs; ++pair) {
        for (std::size_t slot = 0; slot < pools.size(); ++slot) {
            std::size_t mode;
            if (c.round3) {
                const auto rotation = (pair - 1) % pools.size();
                const bool reverse = (pair - 1) / pools.size() % 2 != 0;
                mode = (rotation + (reverse ? pools.size() - slot : slot)) % pools.size();
            } else {
                mode = pair % 2 == 1 ? slot : 1 - slot;
            }
            const auto order = samples.size() + 1;
            TracedRun diagnostic{order, shape, mode, {}, {}};
            reset();
            const auto begin = Clock::now();
            if (c.trace) {
                pools[mode].executor->run(graph, diagnostic.trace);
            } else {
                pools[mode].executor->run(graph);
            }
            const double seconds = std::chrono::duration<double>(Clock::now() - begin).count();
            verify();
            if (!(seconds > 0)) {
                throw std::runtime_error("elapsed time was zero; increase the work");
            }
            samples.push_back({shape, pools[mode].variant.label, graph.size(), graph.edge_count(), region_count, pair,
                               order, seconds, checksum});
            if (c.trace) {
                for (std::size_t i = 0; i < graph.size(); ++i) {
                    const auto hints = graph.regions(i);
                    diagnostic.region_ids.push_back(hints.empty() ? 0 : hints.front().id);
                }
                traces.push_back(std::move(diagnostic));
            }
        }
    }
}

void measure_image(const Config& c, std::span<const Pool> pools,
                   std::vector<SampleRow>& samples, std::vector<TracedRun>& traces) {
    example::ImagePipeline image(c.image_side, c.band_rows, c.seed);
    const auto graph = image.graph();
    const auto verify = [&] {
        if (!image.verified()) {
            throw std::runtime_error("image: pixels or aggregate differ from sequential reference");
        }
    };
    measure_graph(c, "image", pools, graph, 4 * image.bands(), image.checksum(),
                  [&] { image.reset(); }, verify, samples, traces);
}

void measure_shape(const Config& c, const Environment& env, std::string_view shape,
                   std::span<const Pool> pools, std::vector<SampleRow>& samples,
                   std::vector<TracedRun>& traces) {
    const auto tasks = make_tasks(shape, c);
    const auto region_count = shape == "compute" ? 0 : shape == "pressure-mixed" ? 1 :
        (shape == "adverse" || shape == "adverse-wide" || shape == "uneven" || shape == "pressure") ? 2 : c.regions;
    if (region_count * c.bytes > std::min<std::uint64_t>(memory_budget(env.memory_available), 256 * 1024 * 1024)) {
        throw std::invalid_argument("region buffers exceed the available memory budget");
    }
    std::vector<std::vector<Node>> regions;
    for (std::size_t i = 0; i < region_count; ++i) {
        regions.push_back(make_chain(c.bytes / sizeof(Node), c.seed + i));
    }
    std::vector<std::uint64_t> output(tasks.size());
    auto execute = [&](std::size_t index) {
        const auto& task = tasks[index];
        std::uint64_t state = c.seed + index;
        for (const auto parent : task.parents) {
            state = std::rotl(state, 13) ^ output[parent];
        }
        if (task.region == no_trace_index) {
            for (std::size_t i = 0; i < c.compute; ++i) {
                state = std::rotl(state ^ 0xd1b54a32d192ed03ULL, 17) * 0x94d049bb133111ebULL;
            }
        } else {
            const auto& links = regions[task.region];
            auto cursor = static_cast<Node>((c.seed + task.region) % links.size());
            for (std::size_t i = 0; i < task.loads; ++i) {
                cursor = links[cursor];
            }
            state ^= cursor;
        }
        output[index] = state;
    };

    TaskGraphBuilder builder;
    std::vector<TaskId> ids;
    for (std::size_t i = 0; i < tasks.size(); ++i) {
        const auto id = builder.add_task([&, i] { execute(i); });
        ids.push_back(id);
        if (c.hints && shape != "nohint") {
            const auto& task = tasks[i];
            const bool memory = task.region != no_trace_index;
            if (memory) {
                builder.declare_region(id, {task.region + 1, RegionAccess::read});
            }
            if (c.round3) {
                const unsigned work = memory ? (task.loads == c.loads ? 8 : 1) : shape == "pressure-mixed" ? 8 : 2;
                builder.set_task_cost(id, {work, memory ? TaskPressure::memory : TaskPressure::compute});
            }
        }
        for (const auto parent : tasks[i].parents) {
            builder.add_dependency(ids[parent], id);
        }
        if (!c.round4) {
            execute(i);  // Preserve the reference used for the historical modes.
        }
    }
    const auto graph = std::move(builder).build();
    if (c.round4) {
        // Resolve each repeated traversal independently, then evaluate the DAG in
        // construction order outside the timed callbacks.
        std::map<std::pair<std::size_t, std::size_t>, Node> walks;
        const auto rotate = [](std::uint64_t value, unsigned shift) {
            return (value << shift) | (value >> (64 - shift));
        };
        for (std::size_t index = 0; index < tasks.size(); ++index) {
            const auto& task = tasks[index];
            auto value = c.seed + index;
            for (const auto parent : task.parents) {
                value = rotate(value, 13) ^ output[parent];
            }
            if (task.region == no_trace_index) {
                for (std::size_t round = 0; round < c.compute; ++round) {
                    value = rotate(value ^ 0xd1b54a32d192ed03ULL, 17) * 0x94d049bb133111ebULL;
                }
            } else {
                auto [walk, inserted] = walks.try_emplace({task.region, task.loads});
                if (inserted) {
                    const auto& links = regions[task.region];
                    walk->second = static_cast<Node>((c.seed + task.region) % links.size());
                    for (std::size_t step = 0; step < task.loads; ++step) {
                        walk->second = links.at(walk->second);
                    }
                }
                value ^= walk->second;
            }
            output[index] = value;
        }
    }
    const auto expected = output;
    const auto checksum = digest(expected);
    std::vector<std::uint64_t> reset;
    for (const auto value : expected) {
        reset.push_back(~value);
    }
    const auto verify = [&] {
        if (output != expected) {
            throw std::runtime_error(std::string(shape) + ": task output differs from direct topological reference");
        }
    };

    measure_graph(c, shape, pools, graph, region_count, checksum,
                  [&] { std::copy(reset.begin(), reset.end(), output.begin()); }, verify, samples, traces);
}

struct Stats {
    double median, mad, minimum, maximum;
};

double median(const std::vector<double>& sorted) {
    const auto mid = sorted.size() / 2;
    return sorted.size() % 2 ? sorted[mid] : (sorted[mid - 1] + sorted[mid]) / 2;
}

Stats summarize(std::vector<double> values) {
    std::sort(values.begin(), values.end());
    const auto center = median(values);
    const auto bounds = std::pair(values.front(), values.back());
    for (auto& value : values) {
        value = std::abs(value - center);
    }
    std::sort(values.begin(), values.end());
    return {center, median(values), bounds.first, bounds.second};
}

void summaries(std::ostream& out, const Config& c, std::span<const Pool> pools,
               const std::vector<SampleRow>& samples) {
    out << "shape,policy,workers,tasks,edges,regions,samples,median_seconds,mad_seconds,min_seconds,"
           "max_seconds,tasks_per_second_at_median\n";
    for (const auto shape : selected_shapes(c.round3, c.round4)) {
        for (const auto& pool : pools) {
            const auto policy = pool.variant.label;
            std::vector<double> group;
            const SampleRow* row = nullptr;
            for (const auto& candidate : samples) {
                if (candidate.shape == shape && candidate.policy == policy) {
                    group.push_back(candidate.seconds);
                    row = &candidate;
                }
            }
            if (!row) {
                continue;
            }
            const auto count = group.size();
            const auto stat = summarize(std::move(group));
            out << shape << ',' << policy << ',' << c.placement.workers << ',' << row->tasks << ','
                << row->edges << ',' << row->regions << ',' << count << ',' << stat.median << ','
                << stat.mad << ',' << stat.minimum << ',' << stat.maximum << ',' << row->tasks / stat.median << '\n';
        }
    }
}

void paired(std::ostream& out, const std::vector<SampleRow>& samples) {
    out << "shape,pairs,median_fifo_over_locality,mad_ratio,min_ratio,max_ratio,locality_faster_pairs,fifo_faster_pairs\n";
    for (const auto shape : shapes) {
        std::vector<double> ratios;
        for (std::size_t i = 0; i < samples.size(); i += 2) {
            const auto& a = samples[i];
            const auto& b = samples[i + 1];
            if (a.shape == shape) {
                ratios.push_back(a.policy == "fifo" ? a.seconds / b.seconds : b.seconds / a.seconds);
            }
        }
        if (ratios.empty()) {
            continue;
        }
        const auto stat = summarize(ratios);
        const auto local = std::count_if(ratios.begin(), ratios.end(), [](double r) { return r > 1; });
        const auto fifo = std::count_if(ratios.begin(), ratios.end(), [](double r) { return r < 1; });
        out << shape << ',' << ratios.size() << ',' << stat.median << ',' << stat.mad << ','
            << stat.minimum << ',' << stat.maximum << ',' << local << ',' << fifo << '\n';
    }
}

void matched(std::ostream& out, std::span<const Pool> pools, const std::vector<SampleRow>& samples) {
    out << "shape,baseline,variant,blocks,median_speedup,mad,min,max,variant_faster,baseline_faster\n";
    for (const auto shape : round3_shapes) {
        std::map<std::size_t, std::map<std::string_view, double>> blocks;
        for (const auto& sample : samples) {
            if (sample.shape == shape) {
                blocks[sample.pair].emplace(sample.policy, sample.seconds);
            }
        }
        if (blocks.empty()) {
            continue;
        }
        for (const auto reference : {"fifo", "locality", "contention"}) {
            if (!blocks.begin()->second.contains(reference)) {
                continue;
            }
            for (const auto& pool : pools) {
                const auto label = pool.variant.label;
                if (label == reference) {
                    continue;
                }
                std::vector<double> values;
                for (const auto& block : blocks) {
                    values.push_back(block.second.at(reference) / block.second.at(label));
                }
                const auto stat = summarize(values);
                const auto faster = std::count_if(values.begin(), values.end(), [](double r) { return r > 1; });
                const auto slower = std::count_if(values.begin(), values.end(), [](double r) { return r < 1; });
                out << shape << ',' << reference << ',' << label << ',' << values.size() << ','
                    << stat.median << ',' << stat.mad << ',' << stat.minimum << ',' << stat.maximum
                    << ',' << faster << ',' << slower << '\n';
            }
        }
    }
}

std::string_view pressure_name(TaskPressure pressure) {
    switch (pressure) {
        case TaskPressure::compute: return "compute";
        case TaskPressure::memory: return "memory";
        case TaskPressure::unknown: return "unknown";
    }
    return "unknown";
}

std::string eligible_list(const TaskTrace& row) {
    std::string result;
    for (std::size_t i = 0; i < row.eligible_workers.size() * 64; ++i) {
        if ((row.eligible_workers[i / 64] & (std::uint64_t{1} << (i % 64))) != 0) {
            if (!result.empty()) {
                result += '|';
            }
            result += std::to_string(i);
        }
    }
    return result;
}

template <class T>
std::string field(T value, T missing) {
    return value == missing ? "" : std::to_string(value);
}

void trace_rows(std::ostream& out, std::span<const Pool> pools, const std::vector<TracedRun>& runs, bool round3) {
    out << "order,shape,policy,task,region_read,ready_order,ready_by_task,ready_by_worker,dispatch_order,"
           "queue_offset,bypassed,eligible_workers,assigned_worker,executing_worker,score,reason,start_cpu,end_cpu,"
           "ready_ns,assigned_ns,start_ns,end_ns,queue_wait_ns,execution_ns,decision_ns,completion_order,succeeded,threw";
    if (round3) {
        out << ",claim_ns,requested_cpu,ready_queue_size,completed_at_assignment,work_units,task_pressure,"
               "estimated_queue_work,queue_penalty,estimated_pressure_points,pressure_penalty,pressure_peers,"
               "sharing_strength,net_score,progress_override";
    }
    out << '\n';
    for (const auto& run : runs) {
        for (std::size_t index = 0; index < run.trace.tasks.size(); ++index) {
            const auto& row = run.trace.tasks[index];
            out << run.order << ',' << run.shape << ',' << pools[run.pool].variant.label << ',' << index << ','
                << field(run.region_ids[index], RegionId{0}) << ',' << row.ready_order << ','
                << field(row.ready_by_task, no_trace_index) << ',' << field(row.ready_by_worker, no_trace_index)
                << ',' << row.dispatch_order << ',' << row.queue_offset << ',' << row.bypassed << ','
                << eligible_list(row) << ',' << field(row.assigned_worker, no_trace_index) << ','
                << field(row.executing_worker, no_trace_index) << ',' << row.score << ','
                << dispatch_reason_name(row.reason) << ',' << field(row.start_cpu, -1) << ','
                << field(row.end_cpu, -1) << ',' << row.ready_ns << ',' << row.assigned_ns << ','
                << row.start_ns << ',' << row.end_ns << ',' << row.start_ns - row.ready_ns << ','
                << row.end_ns - row.start_ns << ',' << row.decision_ns << ',' << row.completion_order << ','
                << row.succeeded << ',' << row.threw;
            if (round3) {
                const auto& placement = pools[run.pool].executor->worker_placement()[row.assigned_worker];
                out << ',' << row.claim_ns << ',' << field(placement.requested_cpu.value_or(-1), -1)
                    << ',' << row.ready_queue_size << ',' << row.completed_at_assignment
                    << ',' << row.task_cost.work_units << ',' << pressure_name(row.task_cost.pressure)
                    << ',' << row.estimated_queue_work << ',' << row.queue_penalty
                    << ',' << row.estimated_pressure_points << ',' << row.pressure_penalty
                    << ',' << row.pressure_peers << ',' << row.sharing_strength
                    << ',' << row.net_score << ',' << row.progress_override;
            }
            out << '\n';
        }
    }
}

void trace_summary(std::ostream& out, const std::vector<TracedRun>& runs,
                   std::span<const Pool> pools, bool round3) {
    out << "order,shape,policy,submitted,ready,assigned,claimed,completed,failed,skipped,same_worker,shared_cache,"
           "fallback,bypass_dispatches,total_queue_wait_ns,total_execution_ns,total_decision_ns,observed_cpu_mismatches,"
           "different_cpu_endpoints,complete_cpu_observations";
    if (round3) {
        out << ",contention_scored,contention_fallback,progress_overrides,pressure_penalty_tasks,queue_penalty_tasks";
    }
    out << '\n';
    for (const auto& run : runs) {
        const auto& trace = run.trace;
        std::size_t self = 0, shared = 0, fallback = 0, bypass = 0, migrations = 0, mismatches = 0, observations = 0;
        const auto places = pools[run.pool].executor->worker_placement();
        std::size_t scored = 0, contention_fallback = 0, overrides = 0, pressure_tasks = 0, queue_tasks = 0;
        double queue = 0, execution = 0, decision = 0;
        for (const auto& row : trace.tasks) {
            self += row.reason == DispatchReason::same_worker;
            shared += row.reason == DispatchReason::shared_cache;
            fallback += row.reason == DispatchReason::no_hints || row.reason == DispatchReason::no_eligible_pin ||
                        row.reason == DispatchReason::no_recent_match;
            bypass += row.queue_offset > 0;
            scored += row.reason == DispatchReason::contention_scored;
            contention_fallback += row.reason == DispatchReason::contention_fallback;
            overrides += row.progress_override;
            pressure_tasks += row.pressure_penalty != 0;
            queue_tasks += row.queue_penalty != 0;
            if (row.start_cpu >= 0 && row.end_cpu >= 0) {
                ++observations;
                migrations += row.start_cpu != row.end_cpu;
                const auto& p = places[row.executing_worker];
                mismatches += p.status == "pinned" && (row.start_cpu != p.requested_cpu || row.end_cpu != p.requested_cpu);
            }
            queue += row.start_ns - row.ready_ns;
            execution += row.end_ns - row.start_ns;
            decision += row.decision_ns;
        }
        out << run.order << ',' << run.shape << ',' << pools[run.pool].variant.label << ',' << trace.submitted
            << ',' << trace.made_ready << ',' << trace.assigned << ',' << trace.claimed << ',' << trace.completed
            << ',' << trace.failed << ',' << trace.skipped << ',' << self << ',' << shared << ',' << fallback
            << ',' << bypass << ',' << queue << ',' << execution << ',' << decision << ',' << mismatches << ',' << migrations
            << ',' << observations;
        if (round3) {
            out << ',' << scored << ',' << contention_fallback << ',' << overrides
                << ',' << pressure_tasks << ',' << queue_tasks;
        }
        out << '\n';
    }
}

template <class Fn>
void csv(const fs::path& directory, const char* name, Fn write) {
    const auto path = directory / name;
    std::ofstream out(path, std::ios::binary);
    out << std::setprecision(std::numeric_limits<double>::max_digits10);
    write(out);
    out.close();
    if (!out) {
        throw std::runtime_error("could not write " + path.string());
    }
}

std::string utc_now() {
    const auto time = std::time(nullptr);
    std::ostringstream out;
    if (const auto* utc = std::gmtime(&time)) {
        out << std::put_time(utc, "%Y-%m-%dT%H:%M:%SZ");
    }
    return out.str();
}

void check_placement(const Executor& fifo, const Executor& other, bool print) {
    for (std::size_t i = 0; i < fifo.worker_count(); ++i) {
        const auto& f = fifo.worker_placement()[i];
        const auto& l = other.worker_placement()[i];
        if (f.requested_cpu != l.requested_cpu || f.status != l.status) {
            throw std::runtime_error("policy pools differ in placement outcome; comparison aborted");
        }
        if (f.status == "pinned" && ((f.startup_cpu && f.startup_cpu != f.requested_cpu) ||
                                     (l.startup_cpu && l.startup_cpu != l.requested_cpu))) {
            throw std::runtime_error("observed worker CPU differs from its pin; comparison aborted");
        }
        if (print) {
            std::cout << "worker " << i << " affinity " << f.status << " CPU "
                      << (f.requested_cpu ? std::to_string(*f.requested_cpu) : "unspecified") << '\n';
        }
    }
}

void save(const Config& c, const Environment& env, std::span<const Pool> pools,
          const std::vector<SampleRow>& samples, const std::vector<TracedRun>& traces,
          const std::string& started) {
    save_results(c.output, env, nullptr);
    csv(c.output, "placements.csv", [&](auto& out) {
        out << "policy,worker,requested_cpu,status,detail,startup_observed_cpu\n";
        for (const auto& pool : pools) {
            for (std::size_t worker = 0; worker < c.placement.workers; ++worker) {
                const auto& p = pool.executor->worker_placement()[worker];
                out << pool.variant.label << ',' << worker << ',' << field(p.requested_cpu.value_or(-1), -1)
                    << ',' << p.status << ',' << csv_field(p.detail) << ',' << field(p.startup_cpu.value_or(-1), -1) << '\n';
            }
        }
    });
    csv(c.output, "samples.csv", [&](auto& out) {
        out << "order,shape,pair,policy,workers,tasks,edges,regions,elapsed_seconds,tasks_per_second,checksum\n";
        for (const auto& row : samples) {
            out << row.order << ',' << row.shape << ',' << row.pair << ',' << row.policy << ','
                << c.placement.workers << ',' << row.tasks << ',' << row.edges << ',' << row.regions << ','
                << row.seconds << ',' << row.tasks / row.seconds << ',' << row.checksum << '\n';
        }
    });
    csv(c.output, "summary.csv", [&](auto& out) { summaries(out, c, pools, samples); });
    csv(c.output, "paired.csv", [&](auto& out) {
        if (c.round3) {
            matched(out, pools, samples);
        } else {
            paired(out, samples);
        }
    });
    if (c.round3) {
        csv(c.output, "variants.csv", [&](auto& out) {
            out << "variant,policy,queue_delay,sharing,region_reuse,max_bypasses\n";
            for (const auto& pool : pools) {
                const auto& v = pool.variant;
                out << v.label << ',' << policy_name(v.policy);
                if (v.policy == SchedulingPolicy::contention || v.policy == SchedulingPolicy::contention_v2) {
                    out << ',' << v.scoring.queue_delay << ',' << v.scoring.sharing
                        << ',' << v.scoring.region_reuse << ',' << v.scoring.max_bypasses;
                } else {
                    out << ",,,,";
                }
                out << '\n';
            }
        });
    }
    if (c.trace) {
        csv(c.output, "trace.csv", [&](auto& out) { trace_rows(out, pools, traces, c.round3); });
        csv(c.output, "trace_summary.csv", [&](auto& out) { trace_summary(out, traces, pools, c.round3); });
    }
    csv(c.output, "run.csv", [&](auto& out) {
        out << "key,value\nschema_version," << (c.round4 ? 3 : c.round3 ? 2 : 1)
            << "\nproject_version," << AETHER_SUITE_VERSION
            << "\nbuild_type," << AETHER_BUILD_TYPE << "\ncompiler," << csv_field(AETHER_COMPILER)
            << "\nstarted_utc," << started << "\nclock,std::chrono::steady_clock"
            << "\nshape," << c.shape << "\nregion_groups," << c.regions << "\nsteps," << c.steps
            << "\nregion_bytes," << c.bytes << "\nloads," << c.loads << "\ncompute_rounds," << c.compute
            << "\nseed," << c.seed << "\npairs," << c.pairs << "\nworkers," << c.placement.workers
            << "\nplacement," << (c.placement.placement == PlacementMode::explicit_cpus ? "explicit" :
                                    c.placement.placement == PlacementMode::automatic ? "auto" : "none")
            << "\nhints," << (c.hints ? "on" : "off") << "\ntracing," << (c.trace ? "on" : "off")
            << "\npolicy_order," << (c.round4 ? "cyclic rotations with alternating direction every policy count blocks" :
                                        c.round3 ? "cyclic rotations with alternating direction every six blocks" :
                                                  "alternating FIFO first on odd pairs")
            << "\nwarmups_per_policy_per_shape,1"
            << "\ntimed_interval,executor run setup through wait\n";
        if (c.round4) {
            out << "image_side," << c.image_side << "\nband_rows," << c.band_rows << '\n';
        }
    });
}

}

int main(int argc, char** argv) {
    std::locale::global(std::locale::classic());
    if (argc == 2 && (std::string_view(argv[1]) == "--help" || std::string_view(argv[1]) == "-h")) {
        help();
        return 0;
    }
    try {
        const auto c = parse(argc, argv);
        const auto started = utc_now();
        const auto env = discover();
        std::vector<Pool> pools;
        for (const auto& variant : variants(c.round3, c.max_bypasses, c.round4)) {
            if (c.policy != "all" && c.policy != variant.label) {
                continue;
            }
            auto placement = c.placement;
            placement.policy = variant.policy;
            placement.contention = variant.scoring;
            auto executor = std::make_unique<Executor>(std::move(placement));
            if (!pools.empty()) {
                check_placement(*pools.front().executor, *executor, pools.size() == 1);
            }
            pools.push_back({variant, std::move(executor)});
        }
        std::vector<SampleRow> samples;
        std::vector<TracedRun> traces;
        for (const auto shape : selected_shapes(c.round3, c.round4)) {
            if (c.shape == "all" || c.shape == shape) {
                if (shape == "image") {
                    measure_image(c, pools, samples, traces);
                } else {
                    measure_shape(c, env, shape, pools, samples, traces);
                }
            }
        }
        summaries(std::cout, c, pools, samples);
        if (c.round3) {
            matched(std::cout, pools, samples);
        } else {
            paired(std::cout, samples);
        }
        if (!c.output.empty()) {
            save(c, env, pools, samples, traces, started);
            std::cout << "CSV directory " << c.output.string() << '\n';
        }
        std::cout << (c.round4 ? "All timed results matched sequential references.\n" :
                                  "All timed results matched the direct topological reference.\n");
        return 0;
    } catch (const std::invalid_argument& error) {
        std::cerr << "aether-locality-bench: " << error.what() << "\nSee --help.\n";
        return 2;
    } catch (const std::exception& error) {
        std::cerr << "aether-locality-bench: " << error.what() << '\n';
    }
    return 1;
}
