#include "aether/executor.hpp"
#include "../src/runtime/scheduling.hpp"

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

namespace {

using namespace aether;

void check(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template <class Fn>
void invalid(Fn fn) {
    try {
        fn();
    } catch (const std::invalid_argument&) {
        return;
    }
    throw std::runtime_error("expected validation failure");
}

void metadata() {
    TaskGraphBuilder builder, other;
    const auto task = builder.add_task([] {});
    const auto foreign = other.add_task([] {});
    invalid([&] { builder.set_task_cost(foreign, {1, TaskPressure::compute}); });
    invalid([&] { builder.set_task_cost(task, {0, TaskPressure::memory}); });
    invalid([&] { builder.set_task_cost(task, {9, TaskPressure::unknown}); });
    invalid([&] { builder.set_task_cost(task, {2, static_cast<TaskPressure>(8)}); });
    builder.set_task_cost(task, {2, TaskPressure::compute});
    invalid([&] { builder.set_task_cost(task, {1, TaskPressure::compute}); });
    invalid([] {
        Executor pool({1, SchedulingPolicy::contention, PlacementMode::unpinned, {}, {true, true, true, 5}});
    });

    // Exercise the estimator's fallback independently of the host's pin support.
    Environment env;
    env.cpus = {{0, 0, 0, "", {0, 1}}, {1, 0, 0, "", {0, 1}}};
    env.caches = {{1, "Data", 32768, 64, {0, 1}, 0, ""}};
    std::array<WorkerPlacement, 2> places{{{0, "pinned", "", 0}, {1, "pinned", "", 1}}};
    auto links = [&] { return detail::pressure_links(env, places, detail::cache_weights(env, places)); };
    check(links()[1].compute == 3 && links()[1].memory == 3, "known sharing disappeared");
    places[1].status = "failed";
    check(links()[1].compute == 0 && links()[1].memory == 0, "failed pin must not imply sharing");
    places[1].status = "pinned";
    places[1].startup_cpu = 0;
    check(links()[1].compute == 0 && links()[1].memory == 0, "disagreeing CPU observation");
    places[1].startup_cpu = 1;
    env.cpus.clear();
    env.caches.clear();
    check(links()[1].compute == 0 && links()[1].memory == 0, "unavailable topology invents sharing");
}

void verified_execution() {
    constexpr std::size_t width = 96;
    std::atomic<unsigned> source{0}, done{0}, independent{0};
    std::array<std::atomic<unsigned>, width> writes{};
    TaskGraphBuilder b;
    const auto start = b.add_task([&] { source.store(1, std::memory_order_relaxed); });
    b.set_task_cost(start, {1, TaskPressure::unknown});
    const auto chain = b.add_task([&] {
        check(source.load(std::memory_order_relaxed) == 1, "early chain");
        source.store(2, std::memory_order_relaxed);
    });
    b.add_dependency(start, chain);
    const auto join = b.add_task([&] {
        for (const auto& count : writes) {
            check(count.load(std::memory_order_relaxed) == 1, "early join or duplicate");
        }
        ++done;
    });
    b.add_task([&] { ++independent; });
    for (std::size_t i = 0; i < width; ++i) {
        const auto task = b.add_task([&, i] {
            check(source.load(std::memory_order_relaxed) == 2, "early fan-out");
            writes[i].fetch_add(1, std::memory_order_relaxed);
        });
        b.set_task_cost(task, {static_cast<unsigned>(1 + i % 8),
                              i % 2 == 0 ? TaskPressure::memory : TaskPressure::compute});
        b.declare_region(task, {i + 1, RegionAccess::read});
        b.add_dependency(chain, task);
        b.add_dependency(task, join);
    }
    const auto graph = std::move(b).build();
    for (auto policy : {SchedulingPolicy::fifo, SchedulingPolicy::locality, SchedulingPolicy::contention,
                        SchedulingPolicy::contention_v2}) {
        for (const auto count : {1U, 4U}) {
            Executor executor({count, policy, PlacementMode::unpinned, {}});
            RunTrace trace;
            for (int repeat = 0; repeat < 5; ++repeat) {
                source = done = independent = 0;
                for (auto& hits : writes) {
                    hits = 0;
                }
                executor.run(graph, trace);
                check(done == 1 && independent == 1 && trace.completed == graph.size() &&
                      trace.claimed == graph.size() && trace.skipped == 0, "all-policy output");
                for (const auto& row : trace.tasks) {
                    check(row.assigned_worker == row.executing_worker && row.assigned_ns <= row.claim_ns &&
                          row.claim_ns <= row.start_ns, "claim trace ordering");
                    if (policy == SchedulingPolicy::contention || policy == SchedulingPolicy::contention_v2) {
                        check(row.pressure_peers == 0 && row.reason == DispatchReason::contention_fallback,
                              "unknown placement should fall back without a pressure signal");
                    }
                }
            }
        }
    }
}

void sharing_choice(SchedulingPolicy policy) {
    const auto env = discover();
    std::vector<int> cpus;
    for (const auto& row : env.cpus) {
        const auto allowed = [&](int cpu) {
            return std::find(env.allowed.begin(), env.allowed.end(), cpu) != env.allowed.end();
        };
        if (!allowed(row.id)) {
            continue;
        }
        const auto sibling = std::find_if(row.siblings.begin(), row.siblings.end(), [&](int cpu) {
            return cpu != row.id && allowed(cpu);
        });
        const auto separate = std::find_if(env.allowed.begin(), env.allowed.end(), [&](int cpu) {
            return cpu != row.id && std::find(row.siblings.begin(), row.siblings.end(), cpu) == row.siblings.end();
        });
        if (sibling != row.siblings.end() && separate != env.allowed.end()) {
            cpus = {row.id, *sibling, *separate};
            break;
        }
    }
    if (cpus.empty()) {
        std::cout << "Sharing choice unavailable: sibling and separate CPU needed\n";
        return;
    }

    for (const auto pressure : {TaskPressure::compute, TaskPressure::memory}) {
        for (const bool sharing : {false, true}) {
            Executor executor({3, policy, PlacementMode::explicit_cpus,
                               cpus, {false, sharing, true, 4}});
            if (std::any_of(executor.worker_placement().begin(), executor.worker_placement().end(),
                            [](const auto& row) { return row.status != "pinned"; })) {
                std::cout << "Sharing choice unavailable: unsuccessful pin\n";
                return;
            }
            const auto weights = detail::cache_weights(env, executor.worker_placement());
            if (pressure == TaskPressure::memory && weights[1] <= weights[2]) {
                continue;
            }
            std::latch peers(2);
            TaskGraphBuilder b;
            const auto first = b.add_task([&] { peers.arrive_and_wait(); });
            const auto second = b.add_task([&] { peers.arrive_and_wait(); });
            b.set_task_cost(first, {8, pressure});
            b.set_task_cost(second, {8, pressure});
            const auto graph = std::move(b).build();
            RunTrace trace;
            executor.run(graph, trace);
            check(trace.tasks[0].assigned_worker == 0, "first claim");
            const auto& row = trace.tasks[1];
            check(row.assigned_worker == (sharing ? 2U : 1U) && row.executing_worker == row.assigned_worker &&
                  row.eligible_workers[0] == 6 && row.ready_queue_size == 1, "sharing ablation must change choice");
            if (!sharing) {
                check(row.estimated_pressure_points > 0 && row.pressure_penalty == 0 && row.pressure_peers == 1,
                      "disabled pressure must remain visible in a trace");
            }
            if (row.start_cpu >= 0) {
                check(row.start_cpu == cpus[row.assigned_worker], "unexpected observed CPU");
            }
            std::cout << (pressure == TaskPressure::compute ? "Compute" : "Memory")
                      << " sharing=" << sharing << " worker=" << row.assigned_worker
                      << " estimate=" << row.estimated_pressure_points << '\n';
        }
    }
}

void queue_choice() {
    const auto env = discover();
    if (env.allowed.empty()) {
        std::cout << "Queue choice unavailable: no allowed CPU\n";
        return;
    }
    TaskGraphBuilder b;
    const auto root = b.add_task([] {});
    b.declare_region(root, {1, RegionAccess::write});
    const auto oldest = b.add_task([] {});
    b.add_dependency(root, oldest);
    for (int i = 0; i < 9; ++i) {
        const auto hot = b.add_task([] {});
        b.set_task_cost(hot, {1, TaskPressure::memory});
        b.declare_region(hot, {1, RegionAccess::read});
        b.add_dependency(root, hot);
    }
    const auto graph = std::move(b).build();
    for (const bool queue : {false, true}) {
        Executor executor({1, SchedulingPolicy::contention, PlacementMode::explicit_cpus,
                           {env.allowed.front()}, {queue, false, true, 4}});
        if (executor.worker_placement()[0].status != "pinned") {
            std::cout << "Queue choice unavailable: unsuccessful pin\n";
            return;
        }
        RunTrace trace;
        executor.run(graph, trace);
        const auto& row = trace.tasks[oldest.index()];
        check(trace.completed == graph.size(), "uneven work must drain");
        if (queue) {
            check(row.dispatch_order == 2 && row.bypassed == 0, "queue term should keep the old head");
        } else {
            const auto& hot = trace.tasks[2];
            check(hot.dispatch_order == 2 && hot.estimated_queue_work == 1 &&
                  hot.queue_penalty == 0 && hot.score == 4, "queue-off eligible warm task");
            check(row.dispatch_order == 6 && row.bypassed == 4 && row.progress_override &&
                  row.reason == DispatchReason::contention_guard, "mandatory progress after four bypasses");
        }
    }
}

void zero_compute_links() {
    const auto env = discover();
    std::vector<int> cpus;
    for (const int first : env.allowed) {
        for (const int second : env.allowed) {
            if (first == second) {
                continue;
            }
            const std::array<WorkerPlacement, 2> assumed{{{first, "pinned", "", first},
                                                          {second, "pinned", "", second}}};
            const auto links = detail::pressure_links(env, assumed, detail::cache_weights(env, assumed));
            if (links[1].compute == 0 && links[1].memory > 0) {
                cpus = {first, second};
                break;
            }
        }
        if (!cpus.empty()) {
            break;
        }
    }
    if (cpus.empty()) {
        std::cout << "Cache-only worker pair unavailable\n";
        return;
    }

    TaskGraphBuilder builder;
    std::array<int, 4> outputs{};
    for (std::size_t i = 0; i < outputs.size(); ++i) {
        const auto task = builder.add_task([&, i] { ++outputs[i]; });
        builder.set_task_cost(task, {2, TaskPressure::compute});
    }
    const auto graph = std::move(builder).build();
    for (const auto policy : {SchedulingPolicy::contention, SchedulingPolicy::contention_v2}) {
        Executor pool({2, policy, PlacementMode::explicit_cpus, cpus});
        for (std::size_t i = 0; i < cpus.size(); ++i) {
            if (pool.worker_placement()[i].status != "pinned" ||
                pool.worker_placement()[i].startup_cpu != cpus[i]) {
                std::cout << "Cache-only worker placement unavailable\n";
                return;
            }
        }
        RunTrace trace;
        outputs.fill(0);
        pool.run(graph, trace);
        check(outputs == std::array{1, 1, 1, 1}, "compute tasks must complete exactly once");
        const auto& second = trace.tasks[1];
        check(second.assigned_worker == 1 && second.dispatch_order == 2 &&
              second.pressure_penalty == 0 && second.queue_offset == 0, "class guard changed dispatch");
        const auto expected = policy == SchedulingPolicy::contention ? DispatchReason::contention_scored :
                                                                       DispatchReason::contention_fallback;
        check(second.reason == expected, "refinement must skip the inert scoring window");
        for (const auto& row : trace.tasks) {
            check(row.start_cpu == cpus[row.assigned_worker] && row.end_cpu == row.start_cpu,
                  "cache-only test used the wrong placement");
        }
    }
    std::cout << "Cache-only class guard exercised on CPUs " << cpus[0] << ',' << cpus[1] << '\n';
}

void failure(SchedulingPolicy policy) {
    using namespace std::chrono_literals;
    TaskGraphBuilder b;
    std::latch both(2), release(1);
    std::atomic<bool> drained{false}, bad_successor{false};
    const auto bad = b.add_task([&] { both.arrive_and_wait(); throw 41; });
    b.add_task([&] { both.arrive_and_wait(); release.wait(); drained = true; });
    for (int i = 0; i < 24; ++i) {
        b.add_task([] {});
    }
    const auto successor = b.add_task([&] { bad_successor = true; });
    b.add_dependency(bad, successor);
    const auto graph = std::move(b).build();
    Executor executor({2, policy, PlacementMode::unpinned, {}});
    RunTrace trace;
    auto caller = std::async(std::launch::async, [&] {
        try {
            executor.run(graph, trace);
        } catch (const TaskExecutionError& ex) {
            check(ex.task_index() == bad.index(), "failed task identity");
            try {
                std::rethrow_exception(ex.cause());
            } catch (int error) {
                return error;
            }
        }
        return 0;
    });
    both.wait();
    const auto blocked = caller.wait_for(25ms);
    release.count_down();
    check(caller.get() == 41 && blocked == std::future_status::timeout && drained && !bad_successor,
          "failure must drain active work and suppress successors");
    check(trace.failed == 1 && trace.skipped >= 1 && trace.claimed == trace.completed + trace.failed &&
          trace.claimed + trace.skipped == graph.size(), "failure counts");
    TaskGraphBuilder again;
    again.add_task([] {});
    executor.run(std::move(again).build(), trace);
    check(trace.completed == 1, "pool must remain reusable after failure");
}

}

int main(int argc, char** argv) {
    try {
        const std::string_view name = argc == 2 ? argv[1] : "";
        if (name == "metadata") {
            metadata();
        } else if (name == "execution") {
            verified_execution();
        } else if (name == "choices") {
            sharing_choice(SchedulingPolicy::contention);
            queue_choice();
        } else if (name == "refinement") {
            zero_compute_links();
            sharing_choice(SchedulingPolicy::contention_v2);
            failure(SchedulingPolicy::contention_v2);
        } else if (name == "failure") {
            failure(SchedulingPolicy::contention);
        } else {
            throw std::invalid_argument("expected a contention test name");
        }
        return 0;
    } catch (const TaskExecutionError& ex) {
        try {
            std::rethrow_exception(ex.cause());
        } catch (const std::exception& cause) {
            std::cerr << "task " << ex.task_index() << ": " << cause.what() << '\n';
        } catch (...) {
            std::cerr << "task " << ex.task_index() << " threw\n";
        }
    } catch (const std::exception& ex) {
        std::cerr << ex.what() << '\n';
    }
    return 1;
}
