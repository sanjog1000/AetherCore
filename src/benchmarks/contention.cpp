
#include "aether/benchmarks.hpp"

#include <algorithm>
#include <exception>
#include <latch>
#include <stdexcept>
#include <thread>
#include <utility>

namespace aether {

void run_contention(Run& run, const Environment& env, const ContentionConfig& config) {
    run.placements.push_back(pin_thread("probe", config.probe_cpu));
    const auto links = make_chain(config.probe_size / sizeof(Node), config.seed);
    Chase chase{links, std::max<std::uint64_t>(config.min_loads, links.size())};
    Series baseline{"baseline", "dependent_load", Metric::latency, config.probe_size, {}};
    Series loaded{"contended", "dependent_load", Metric::latency, config.probe_size, {}};

    const auto worker_count = config.worker_cpus.size();
    for (std::size_t i = 0; i < worker_count; ++i) {
        run.metadata.emplace_back("competitor_" + std::to_string(i + 1) + "_relationship",
                                  placement_relationship(env, config.probe_cpu, config.worker_cpus[i]));
    }

    auto solo_sample = [&] {
        chase.warm_up();
        run.add_sample(baseline, chase.measure());
    };

    auto loaded_sample = [&](std::size_t pair) {
        std::latch first_sweeps(static_cast<std::ptrdiff_t>(worker_count));
        std::vector<std::exception_ptr> errors(worker_count);
        std::vector<Placement> placements(worker_count);
        std::vector<std::jthread> workers;
        workers.reserve(worker_count);

        for (std::size_t i = 0; i < worker_count; ++i) {
            workers.emplace_back([&, i](std::stop_token stop) {
                std::vector<std::uint64_t> words;
                try {
                    placements[i] = pin_thread("competitor_" + std::to_string(i + 1) +
                                                  "_pair_" + std::to_string(pair),
                                              config.worker_cpus[i]);
                    words.resize(static_cast<std::size_t>(config.worker_size / sizeof(std::uint64_t)),
                                 0xfedcba9876543210ULL);
                    competitor_sweep(words, 1, stop);
                } catch (...) {
                    errors[i] = std::current_exception();
                }
                first_sweeps.count_down();
                if (errors[i]) {
                    return;
                }

                for (std::uint64_t pattern = 2; competitor_sweep(words, pattern, stop); ++pattern) {
                }
            });
        }

        first_sweeps.wait();
        for (const auto& error : errors) {
            if (error) {
                std::rethrow_exception(error);
            }
        }
        chase.warm_up();
        const auto sample = chase.measure();
        // Request stop for everyone before joining any one of them.
        for (auto& worker : workers) {
            worker.request_stop();
        }
        workers.clear();
        run.add_sample(loaded, sample);
        for (auto& placement : placements) {
            run.placements.push_back(std::move(placement));
        }
    };

    for (std::size_t pair = 1; pair <= config.pairs; ++pair) {
        if (pair % 2 == 1) {
            solo_sample();
            loaded_sample(pair);
        } else {
            loaded_sample(pair);
            solo_sample();
        }
    }
    run.series.push_back(std::move(baseline));
    run.series.push_back(std::move(loaded));
}

}
