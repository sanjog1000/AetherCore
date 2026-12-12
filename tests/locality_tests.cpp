#include "aether/environment.hpp"
#include "aether/executor.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <latch>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

using namespace aether;

void check(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template <class Error, class Fn>
void rejects(Fn fn) {
    try {
        fn();
    } catch (const Error&) {
        return;
    }
    throw std::runtime_error("expected rejection");
}

bool eligible(const TaskTrace& row, std::size_t worker) {
    return (row.eligible_workers[worker / 64] & (std::uint64_t{1} << (worker % 64))) != 0;
}

void verify_trace(const RunTrace& trace) {
    check(trace.submitted == trace.claimed && trace.claimed == trace.completed, "trace totals");
    check(trace.submitted == trace.made_ready && trace.assigned == trace.claimed, "readiness totals");
    check(trace.failed == 0 && trace.skipped == 0, "unexpected unsuccessful task");
    std::vector<bool> dispatches(trace.submitted + 1);
    for (const auto& row : trace.tasks) {
        check(row.succeeded && row.assigned_worker == row.executing_worker, "assignment vs execution");
        check(row.assigned_worker < Executor::max_workers && eligible(row, row.assigned_worker), "ineligible claim");
        check(row.dispatch_order > 0 && row.dispatch_order <= trace.submitted &&
              !dispatches[row.dispatch_order], "duplicate or invalid dispatch");
        dispatches[row.dispatch_order] = true;
        check(row.ready_ns >= 0 && row.ready_ns <= row.assigned_ns &&
              row.assigned_ns <= row.start_ns && row.start_ns <= row.end_ns, "trace times");
        if (row.ready_by_task != no_trace_index) {
            const auto& source = trace.tasks.at(row.ready_by_task);
            check(source.end_ns <= row.ready_ns && source.executing_worker == row.ready_by_worker &&
                  source.completion_order < row.completion_order, "readiness source");
        }
    }
}

void metadata() {
    TaskGraphBuilder builder, foreign;
    const auto task = builder.add_task([] {});
    const auto wrong = foreign.add_task([] {});
    rejects<std::invalid_argument>([&] { builder.declare_region(wrong, {1, RegionAccess::read}); });
    rejects<std::invalid_argument>([&] { builder.declare_region(task, {0, RegionAccess::read}); });
    rejects<std::invalid_argument>([&] { builder.declare_region(task, {1, static_cast<RegionAccess>(42)}); });
    builder.declare_region(task, {1, RegionAccess::read_write});
    rejects<std::invalid_argument>([&] { builder.declare_region(task, {1, RegionAccess::write}); });
    for (RegionId i = 2; i <= TaskGraphBuilder::max_regions_per_task; ++i) {
        builder.declare_region(task, {i, RegionAccess::read});
    }
    rejects<std::length_error>([&] { builder.declare_region(task, {100, RegionAccess::read}); });
    const auto graph = std::move(builder).build();
    check(graph.regions(0).size() == TaskGraphBuilder::max_regions_per_task, "immutable hint count");
    rejects<std::logic_error>([&] { builder.declare_region(task, {2, RegionAccess::read}); });
    rejects<std::invalid_argument>([] { Executor pool({2, SchedulingPolicy::locality, PlacementMode::explicit_cpus, {0}}); });
    rejects<std::invalid_argument>([] { Executor pool({2, SchedulingPolicy::locality, PlacementMode::explicit_cpus, {0, 0}}); });
    rejects<std::invalid_argument>([] { Executor pool({1, SchedulingPolicy::locality, PlacementMode::explicit_cpus, {-1}}); });
    rejects<std::invalid_argument>([] { Executor pool({1, SchedulingPolicy::fifo, PlacementMode::automatic, {1}}); });
}

void both_policies() {
    constexpr std::size_t branches = 128;
    std::array<std::atomic<unsigned>, branches> hits{};
    std::atomic<unsigned> root{0}, tail{0}, unrelated{0};
    TaskGraphBuilder builder;
    const auto source = builder.add_task([&] { root.store(7, std::memory_order_relaxed); });
    builder.declare_region(source, {1, RegionAccess::write});
    const auto join = builder.add_task([&] {
        for (const auto& hit : hits) {
            check(hit.load(std::memory_order_relaxed) == 1, "fan-in ran too early or branch ran twice");
        }
        tail.store(42, std::memory_order_relaxed);
    });
    builder.add_task([&] { unrelated.fetch_add(1, std::memory_order_relaxed); });
    for (std::size_t i = 0; i < branches; ++i) {
        const auto branch = builder.add_task([&, i] {
            check(root.load(std::memory_order_relaxed) == 7, "branch ran before source");
            hits[i].fetch_add(1, std::memory_order_relaxed);
        });
        builder.declare_region(branch, {1, RegionAccess::read});
        builder.declare_region(branch, {2 + i, RegionAccess::read_write});
        builder.add_dependency(source, branch);
        builder.add_dependency(branch, join);
    }
    const auto graph = std::move(builder).build();
    for (const auto policy : {SchedulingPolicy::fifo, SchedulingPolicy::locality}) {
        Executor pool({4, policy, PlacementMode::unpinned, {}});
        RunTrace trace;
        for (int repeat = 0; repeat < 8; ++repeat) {
            root = tail = unrelated = 0;
            for (auto& hit : hits) {
                hit = 0;
            }
            pool.run(graph, trace);
            verify_trace(trace);
            check(tail == 42 && unrelated == 1, "both policies must produce the same verified result");
            if (policy == SchedulingPolicy::locality) {
                check(trace.tasks[0].reason == DispatchReason::no_eligible_pin, "unpinned fallback");
                check(trace.tasks[2].reason == DispatchReason::no_hints, "hintless fallback");
            }
        }
    }
}

void observed_choice() {
    const auto env = discover();
    if (env.allowed.size() < 2) {
        std::cout << "Physical placement check skipped: two allowed CPUs unavailable\n";
        return;
    }
    Executor pool({2, SchedulingPolicy::locality, PlacementMode::explicit_cpus,
                   {env.allowed[0], env.allowed[1]}});
    if (std::any_of(pool.worker_placement().begin(), pool.worker_placement().end(),
                    [](const WorkerPlacement& p) { return p.status != "pinned"; })) {
        std::cout << "Physical placement check skipped: a pin request failed\n";
        return;
    }
    for (RegionId id : {1, 2}) {
        TaskGraphBuilder builder;
        const auto a = builder.add_task([] {});
        const auto b = builder.add_task([] {});
        const auto join = builder.add_task([] {});
        builder.declare_region(a, {1, RegionAccess::write});
        builder.declare_region(b, {2, RegionAccess::write});
        builder.declare_region(join, {id, RegionAccess::read});
        builder.add_dependency(a, join);
        builder.add_dependency(b, join);
        const auto graph = std::move(builder).build();
        RunTrace trace;
        for (int repeat = 0; repeat < 3; ++repeat) {
            pool.run(graph, trace);
            verify_trace(trace);
            check(trace.tasks[0].score == 0 && trace.tasks[1].score == 0, "history leaked across graph runs");
            const auto& row = trace.tasks[join.index()];
            check(row.assigned_worker == id - 1 && row.score == 4 &&
                  row.reason == DispatchReason::same_worker && eligible(row, 0) && eligible(row, 1),
                  "changing the hint must change the controlled dispatch");
            if (row.start_cpu >= 0 && row.end_cpu >= 0) {
                check(row.start_cpu == env.allowed[id - 1] && row.end_cpu == row.start_cpu,
                      "observed CPU differs from explicit plan");
            }
        }
    }

    // Find a writer CPU with a nearer cache peer and a farther worker
    // using only positively reported sharing records.
    const auto weight = [&](int a, int b) {
        int result = 0;
        for (const auto& cache : env.caches) {
            if (cache.level > 0 && (cache.type == "Data" || cache.type == "Unified") &&
                std::find(cache.shared.begin(), cache.shared.end(), a) != cache.shared.end() &&
                std::find(cache.shared.begin(), cache.shared.end(), b) != cache.shared.end()) {
                result = std::max(result, cache.level == 1 ? 3 : cache.level == 2 ? 2 : 1);
            }
        }
        return result;
    };
    for (const auto writer : env.allowed) {
        for (const auto near_cpu : env.allowed) {
            if (near_cpu == writer || weight(writer, near_cpu) < 2) {
                continue;
            }
            const auto far_cpu = std::find_if(env.allowed.begin(), env.allowed.end(), [&](int cpu) {
                return cpu != writer && cpu != near_cpu && weight(writer, cpu) < weight(writer, near_cpu);
            });
            if (far_cpu == env.allowed.end()) {
                continue;
            }
            Executor cache_pool({3, SchedulingPolicy::locality, PlacementMode::explicit_cpus,
                                 {*far_cpu, writer, near_cpu}});
            if (std::any_of(cache_pool.worker_placement().begin(), cache_pool.worker_placement().end(),
                            [](const WorkerPlacement& p) { return p.status != "pinned"; })) {
                std::cout << "Shared-cache test skipped: a pin request failed\n";
                return;
            }
            TaskGraphBuilder builder;
            const auto cold = builder.add_task([] {});
            const auto source = builder.add_task([] {});
            const auto other = builder.add_task([] {});
            std::latch helper_finished(1);
            const auto preferred = builder.add_task([&] { helper_finished.wait(); });
            const auto helper = builder.add_task([&] { helper_finished.count_down(); });
            builder.declare_region(source, {1, RegionAccess::write});
            builder.declare_region(preferred, {1, RegionAccess::read});
            builder.declare_region(helper, {1, RegionAccess::read});
            for (const auto& root : {cold, source, other}) {
                builder.add_dependency(root, preferred);
                builder.add_dependency(root, helper);
            }
            const auto graph = std::move(builder).build();
            RunTrace trace;
            cache_pool.run(graph, trace);
            verify_trace(trace);
            const auto& row = trace.tasks[helper.index()];
            check(trace.tasks[preferred.index()].assigned_worker == 1 &&
                  row.assigned_worker == 2 && row.reason == DispatchReason::shared_cache &&
                  row.score == static_cast<unsigned>(weight(writer, near_cpu)) &&
                  eligible(row, 0) && !eligible(row, 1) && eligible(row, 2),
                  "busy writer should leave the nearer observed cache peer eligible");
            std::cout << "Shared-cache test mapping " << *far_cpu << ',' << writer << ',' << near_cpu
                      << ": helper assigned worker 2, score " << row.score << '\n';
            return;
        }
    }
    std::cout << "Shared-cache test skipped: distinct cache weights unavailable\n";
}

void bounded_queue() {
    const auto env = discover();
    if (env.allowed.empty()) {
        std::cout << "Bypass check skipped: no allowed CPU reported\n";
        return;
    }
    Executor pool({1, SchedulingPolicy::locality, PlacementMode::explicit_cpus, {env.allowed.front()}});
    TaskGraphBuilder builder;
    const auto producer = builder.add_task([] {});
    builder.declare_region(producer, {9, RegionAccess::write});
    for (int i = 0; i < 9; ++i) {
        const auto task = builder.add_task([] {});
        if (i != 0) {
            builder.declare_region(task, {9, RegionAccess::read});
        }
        builder.add_dependency(producer, task);
    }
    const auto graph = std::move(builder).build();
    RunTrace trace;
    pool.run(graph, trace);
    verify_trace(trace);
    const auto& oldest = trace.tasks[1];
    check(oldest.bypassed <= 4, "starvation bound");
    if (pool.worker_placement()[0].status == "pinned") {
        check(trace.tasks[2].queue_offset == 1 && oldest.bypassed == 4 &&
              oldest.dispatch_order == 6, "warm tasks should bypass the oldest exactly four times");
    }
}

void failure() {
    using namespace std::chrono_literals;
    for (const auto policy : {SchedulingPolicy::fifo, SchedulingPolicy::locality}) {
        std::latch both(2), release(1);
        std::atomic<bool> finished{false}, dependent_started{false};
        TaskGraphBuilder builder;
        const auto bad = builder.add_task([&] { both.arrive_and_wait(); throw 37; });
        builder.add_task([&] {
            both.arrive_and_wait();
            release.wait();
            finished.store(true, std::memory_order_relaxed);
        });
        for (int i = 0; i < 24; ++i) {
            builder.add_task([] {});  // Ready backlog while both workers execute.
        }
        const auto dependent = builder.add_task([&] { dependent_started.store(true, std::memory_order_relaxed); });
        builder.add_dependency(bad, dependent);
        const auto graph = std::move(builder).build();
        Executor pool({2, policy, PlacementMode::unpinned, {}});
        RunTrace trace;
        auto caller = std::async(std::launch::async, [&] {
            try {
                pool.run(graph, trace);
            } catch (const TaskExecutionError& error) {
                check(error.task_index() == bad.index(), "failure identity");
                try {
                    std::rethrow_exception(error.cause());
                } catch (int value) {
                    return value;
                }
            }
            throw std::runtime_error("missing original failure");
        });
        both.wait();
        const auto pending = caller.wait_for(25ms);
        release.count_down();
        check(caller.get() == 37, "failure cause");
        check(pending == std::future_status::timeout && finished, "caller did not drain the in-flight task");
        check(!dependent_started && trace.failed == 1 && trace.skipped >= 1 &&
              trace.submitted == trace.skipped + trace.claimed && trace.claimed == trace.completed + trace.failed,
              "failure and skipped counters");
        TaskGraphBuilder recovery;
        recovery.add_task([] {});
        const auto one = std::move(recovery).build();
        pool.run(one, trace);
        verify_trace(trace);
    }
}

void restricted_affinity() {
#if defined(_WIN32)
    const auto process = GetCurrentProcess();
    DWORD_PTR allowed = 0, active = 0;
    if (GetActiveProcessorGroupCount() != 1 || !GetProcessAffinityMask(process, &allowed, &active) ||
        (allowed & (allowed - 1)) == 0) {
        std::cout << "Restricted-mask check skipped: a single group with two CPUs is required\n";
        return;
    }
    const auto first_bit = allowed & (DWORD_PTR{0} - allowed);
    const auto excluded = allowed & ~first_bit;
    int excluded_cpu = 0;
    while ((excluded & (DWORD_PTR{1} << excluded_cpu)) == 0) {
        ++excluded_cpu;
    }
    if (!SetProcessAffinityMask(process, first_bit)) {
        std::cout << "Restricted-mask check skipped: Windows error " << GetLastError() << '\n';
        return;
    }
    struct Restore {
        HANDLE process;
        DWORD_PTR mask;
        ~Restore() { SetProcessAffinityMask(process, mask); }
    } restore{process, allowed};

    rejects<std::invalid_argument>([&] {
        Executor rejected({1, SchedulingPolicy::locality, PlacementMode::explicit_cpus, {excluded_cpu}});
    });
    Executor pool({2, SchedulingPolicy::locality, PlacementMode::automatic, {}});
    check(pool.worker_placement()[0].requested_cpu && !pool.worker_placement()[1].requested_cpu,
          "automatic placement must use only CPUs visible in the restricted mask");
    TaskGraphBuilder builder;
    builder.add_task([] {});
    builder.add_task([] {});
    const auto graph = std::move(builder).build();
    RunTrace trace;
    pool.run(graph, trace);
    verify_trace(trace);
    std::cout << "Restricted-mask check executed with one allowed CPU and two workers\n";
#else
    std::cout << "Restricted-mask check available on Windows\n";
#endif
}

}

int main(int argc, char** argv) {
    try {
        const std::string_view test = argc == 2 ? argv[1] : "";
        if (test == "metadata") {
            metadata();
        } else if (test == "execution") {
            both_policies();
        } else if (test == "choices") {
            observed_choice();
            bounded_queue();
        } else if (test == "failure") {
            failure();
        } else if (test == "restricted") {
            restricted_affinity();
        } else {
            throw std::invalid_argument("expected a locality test name");
        }
        return 0;
    } catch (const TaskExecutionError& error) {
        try {
            std::rethrow_exception(error.cause());
        } catch (const std::exception& cause) {
            std::cerr << "task " << error.task_index() << ": " << cause.what() << '\n';
        } catch (...) {
            std::cerr << "task " << error.task_index() << " threw\n";
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
    }
    return 1;
}
