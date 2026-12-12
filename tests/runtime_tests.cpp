#include "aether/executor.hpp"

#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <exception>
#include <future>
#include <iostream>
#include <latch>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using aether::Executor;
using aether::TaskExecutionError;
using aether::TaskGraphBuilder;

void check(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template <class Error, class Action>
void rejects(Action action, const char* message) {
    try {
        action();
    } catch (const Error&) {
        return;
    }
    throw std::runtime_error(message);
}

void graph_validation() {
    rejects<std::invalid_argument>([] { Executor bad(0); }, "accepted zero workers");
    rejects<std::invalid_argument>([] { Executor bad(Executor::max_workers + 1); }, "accepted too many workers");

    Executor executor(1);
    check(executor.worker_count() == 1, "wrong pool size");
    TaskGraphBuilder empty_builder;
    const auto empty = std::move(empty_builder).build();
    check(empty.size() == 0 && empty.edge_count() == 0, "empty graph counts");
    executor.run(empty);

    TaskGraphBuilder single_builder;
    int runs = 0;
    const auto only = single_builder.add_task([&] { ++runs; });
    check(only.index() == 0, "wrong insertion index");
    single_builder.validate();
    const auto single = std::move(single_builder).build();
    rejects<std::logic_error>([&] { single_builder.add_task([] {}); }, "consumed builder accepted a task");
    executor.run(single);
    executor.run(single);
    check(runs == 2, "one-task graph failed sequential reuse");

    TaskGraphBuilder builder;
    TaskGraphBuilder foreign_builder;
    const auto first = builder.add_task([] {});
    const auto second = builder.add_task([] {});
    const auto foreign = foreign_builder.add_task([] {});
    rejects<std::invalid_argument>([&] { builder.add_task({}); }, "accepted an empty callable");
    rejects<std::invalid_argument>([&] { builder.add_dependency(first, first); }, "accepted a self edge");
    rejects<std::invalid_argument>([&] { builder.add_dependency(first, {}); }, "accepted a default handle");
    rejects<std::invalid_argument>([&] { builder.add_dependency(foreign, second); }, "accepted a foreign handle");
    builder.add_dependency(first, second);
    builder.add_dependency(first, second);
    rejects<std::invalid_argument>([&] { builder.validate(); }, "accepted duplicate edges");
    rejects<std::invalid_argument>([&] { std::move(builder).build(); }, "built with duplicate edges");

    TaskGraphBuilder cyclic;
    cyclic.add_task([] {});  // A valid isolated root must not hide the cycle.
    const auto a = cyclic.add_task([] {});
    const auto b = cyclic.add_task([] {});
    const auto c = cyclic.add_task([] {});
    cyclic.add_dependency(a, b);
    cyclic.add_dependency(b, c);
    cyclic.add_dependency(c, a);
    rejects<std::invalid_argument>([&] { std::move(cyclic).build(); }, "built a cyclic graph");
}

void fifo_and_chain() {
    std::vector<int> order;
    TaskGraphBuilder builder;
    auto record = [&](int value) { return builder.add_task([&, value] { order.push_back(value); }); };
    const auto source = record(0);
    record(1);
    record(2);
    const auto left = record(3);
    const auto right = record(4);
    const auto join = record(5);

    builder.add_dependency(source, right);
    builder.add_dependency(source, left);
    builder.add_dependency(left, join);
    builder.add_dependency(right, join);
    const auto graph = std::move(builder).build();
    check(graph.size() == 6 && graph.edge_count() == 4, "diamond graph counts");
    Executor one(1);
    one.run(graph);
    check(order == std::vector{0, 1, 2, 4, 3, 5}, "initial FIFO or dependency declaration order");

    // Relaxed atomics keep this test race-free even if a dependency is
    // broken. Visibility between correct tasks comes from the executor.
    std::array<std::atomic<int>, 64> payload{};
    TaskGraphBuilder chain;
    auto previous = chain.add_task([&] { payload.front().store(1, std::memory_order_relaxed); });
    for (std::size_t i = 1; i < payload.size(); ++i) {
        auto next = chain.add_task([&, i] {
            const auto parent = payload[i - 1].load(std::memory_order_relaxed);
            check(parent == static_cast<int>(i), "predecessor write was not visible");
            payload[i].store(parent + 1, std::memory_order_relaxed);
        });
        chain.add_dependency(previous, next);
        previous = std::move(next);
    }
    const auto linear = std::move(chain).build();
    Executor several(4);
    several.run(linear);
    check(payload.back().load(std::memory_order_relaxed) == 64, "chain result");
}

void fan_out_and_join() {
    constexpr std::size_t width = 1024;
    std::vector<std::atomic<unsigned>> hits(width);
    std::atomic<bool> source_finished{false};
    std::atomic<unsigned> joined{0};
    TaskGraphBuilder builder;
    const auto source = builder.add_task([&] { source_finished.store(true, std::memory_order_relaxed); });
    const auto join = builder.add_task([&] {
        for (const auto& hit : hits) {
            check(hit.load(std::memory_order_relaxed) == 1, "join started early or task ran twice");
        }
        joined.fetch_add(1, std::memory_order_relaxed);
    });
    for (std::size_t i = 0; i < width; ++i) {
        const auto branch = builder.add_task([&, i] {
            check(source_finished.load(std::memory_order_relaxed), "fan-out task started before its source");
            hits[i].fetch_add(1, std::memory_order_relaxed);
        });
        builder.add_dependency(source, branch);
        builder.add_dependency(branch, join);
    }
    const auto graph = std::move(builder).build();
    Executor executor(8);
    for (unsigned run = 1; run <= 20; ++run) {
        source_finished.store(false, std::memory_order_relaxed);
        for (auto& hit : hits) {
            hit.store(0, std::memory_order_relaxed);
        }
        executor.run(graph);
        check(joined.load(std::memory_order_relaxed) == run, "join did not run exactly once");
        for (const auto& hit : hits) {
            check(hit.load(std::memory_order_relaxed) == 1, "branch did not run exactly once");
        }
    }
}

void failure_and_reuse() {
    Executor executor(1);
    TaskGraphBuilder builder;
    int attempts = 0, independent = 0, downstream = 0;
    const auto throws = builder.add_task([&] {
        if (++attempts == 1) {
            throw std::runtime_error("test failure");
        }
    });
    builder.add_task([&] { ++independent; });
    const auto successor = builder.add_task([&] { ++downstream; });
    builder.add_dependency(throws, successor);
    const auto graph = std::move(builder).build();
    bool caught = false;
    try {
        executor.run(graph);
    } catch (const TaskExecutionError& error) {
        caught = true;
        check(error.task_index() == throws.index(), "wrong failing task index");
        try {
            std::rethrow_exception(error.cause());
        } catch (const std::runtime_error& original) {
            check(std::string_view(original.what()) == "test failure", "original exception was lost");
        }
    }
    check(caught, "run swallowed the exception");
    check(attempts == 1 && independent == 0 && downstream == 0,
          "failure did not cancel queued or downstream tasks");
    executor.run(graph);
    check(attempts == 2 && independent == 1 && downstream == 1, "pool or graph could not be reused after failure");
}

bool reports_busy(Executor& executor, const aether::TaskGraph& graph) {
    try {
        executor.run(graph);
    } catch (const std::logic_error&) {
        return true;
    } catch (...) {
        return false;
    }
    return false;
}

void concurrent_failure_and_shutdown() {
    using namespace std::chrono_literals;
    std::latch both_started(2);
    std::latch finish_running(1);
    std::atomic<bool> sibling_finished{false};
    std::atomic<bool> dependent_started{false};
    TaskGraphBuilder builder;
    const auto failing = builder.add_task([&] {
        both_started.arrive_and_wait();
        throw 17;
    });
    builder.add_task([&] {
        both_started.arrive_and_wait();
        finish_running.wait();
        sibling_finished.store(true, std::memory_order_relaxed);
    });
    const auto dependent = builder.add_task([&] { dependent_started.store(true, std::memory_order_relaxed); });
    builder.add_dependency(failing, dependent);
    const auto graph = std::move(builder).build();
    TaskGraphBuilder empty_builder;
    const auto empty = std::move(empty_builder).build();

    Executor executor(2);
    Executor other(1);
    auto caller = std::async(std::launch::async, [&] {
        try {
            executor.run(graph);
        } catch (const TaskExecutionError& error) {
            check(error.task_index() == failing.index(), "wrong first exception");
            try {
                std::rethrow_exception(error.cause());
            } catch (int value) {
                return value;
            }
        }
        throw std::runtime_error("missing non-standard task exception");
    });

    both_started.wait();
    const bool busy_executor = reports_busy(executor, empty);
    const bool busy_graph = reports_busy(other, graph);
    const auto blocked = caller.wait_for(25ms);
    finish_running.count_down();
    check(caller.get() == 17, "failed to preserve non-standard cause");
    check(busy_executor && busy_graph, "concurrent admission was not rejected");
    check(blocked == std::future_status::timeout, "run returned with a task gated and unfinished");
    check(sibling_finished.load(std::memory_order_relaxed), "in-flight task was not drained");
    check(!dependent_started.load(std::memory_order_relaxed), "a failed predecessor released its successor");
    executor.run(empty);
    other.run(empty);

    for (int i = 0; i < 16; ++i) {
        Executor idle(4);  // Destruction can race with initial worker startup.
    }
}

void simultaneous_completions() {
    using aether::SchedulingPolicy;
    constexpr std::size_t width = 4;
    constexpr std::size_t rounds = 16;
    std::barrier rendezvous(static_cast<std::ptrdiff_t>(width));
    std::array<std::atomic<std::size_t>, width> payload{};
    std::atomic<std::size_t> joins{0};
    std::size_t epoch = 0;
    bool fail = false;

    TaskGraphBuilder builder;
    std::array<aether::TaskId, width> branches;
    for (std::size_t i = 0; i < width; ++i) {
        branches[i] = builder.add_task([&, i] {
            rendezvous.arrive_and_wait();
            // The write happens after the barrier. Publication to the join
            // must therefore come from the executor's dependency handling.
            check(payload[i].exchange(epoch, std::memory_order_relaxed) == 0,
                  "branch ran more than once");
            if (fail && i < 2) {
                throw i;
            }
        });
    }
    const auto join = builder.add_task([&] {
        for (const auto& value : payload) {
            check(value.load(std::memory_order_relaxed) == epoch, "join missed a predecessor write");
        }
        joins.fetch_add(1, std::memory_order_relaxed);
    });
    for (const auto& branch : branches) {
        builder.add_dependency(branch, join);
    }
    const auto graph = std::move(builder).build();

    for (const auto policy : {SchedulingPolicy::fifo, SchedulingPolicy::locality,
                              SchedulingPolicy::contention, SchedulingPolicy::contention_v2}) {
        Executor executor({width, policy, aether::PlacementMode::unpinned, {}});
        aether::RunTrace trace;
        for (std::size_t trial = 0; trial < rounds; ++trial) {
            epoch = trial + 1;
            fail = trial % 2 == 0;
            for (auto& value : payload) {
                value.store(0, std::memory_order_relaxed);
            }
            joins.store(0, std::memory_order_relaxed);
            bool caught = false;
            try {
                executor.run(graph, trace);
            } catch (const TaskExecutionError& error) {
                caught = true;
                check(fail && error.task_index() < 2, "wrong failing branch");
                try {
                    std::rethrow_exception(error.cause());
                } catch (std::size_t branch) {
                    check(error.task_index() == branch, "failure cause and index diverged");
                }
            }
            check(caught == fail, "simultaneous failure was not reported correctly");
            for (const auto& value : payload) {
                check(value.load(std::memory_order_relaxed) == epoch, "claimed branch was not drained");
            }
            const auto& joined = trace.tasks[join.index()];
            if (fail) {
                check(trace.claimed == width && trace.failed == 2 && trace.completed == width - 2 &&
                      trace.skipped == 1 && joined.ready_order == 0 &&
                      joins.load(std::memory_order_relaxed) == 0, "failure published a successor");
            } else {
                check(trace.completed == width + 1 && trace.skipped == 0 &&
                      joins.load(std::memory_order_relaxed) == 1, "reused run did not join exactly once");
                check(joined.ready_by_task < width &&
                      trace.tasks[joined.ready_by_task].completion_order == width,
                      "join became ready before the final predecessor completion");
            }
        }
        std::cout << aether::policy_name(policy) << ' ' << rounds
                  << " synchronized failure and success runs passed\n";
    }
}

}

int main(int argc, char** argv) {
    try {
        const std::string_view test = argc == 2 ? argv[1] : "";
        if (test == "graph") {
            graph_validation();
        } else if (test == "fifo") {
            fifo_and_chain();
        } else if (test == "parallel") {
            fan_out_and_join();
        } else if (test == "failure") {
            failure_and_reuse();
            concurrent_failure_and_shutdown();
        } else if (test == "simultaneous") {
            simultaneous_completions();
        } else {
            throw std::invalid_argument("expected graph, fifo, parallel, failure or simultaneous");
        }
        return 0;
    } catch (const TaskExecutionError& error) {
        try {
            std::rethrow_exception(error.cause());
        } catch (const std::exception& cause) {
            std::cerr << "task " << error.task_index() << ": " << cause.what() << '\n';
        } catch (...) {
            std::cerr << "task " << error.task_index() << " threw a non-standard exception\n";
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
    }
    return 1;
}
