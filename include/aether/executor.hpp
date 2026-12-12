#pragma once

#include "aether/scheduling.hpp"
#include "aether/task_graph.hpp"

#include <cstddef>
#include <exception>
#include <memory>

namespace aether {

class TaskExecutionError : public std::exception {
public:
    TaskExecutionError(std::size_t task_index, std::exception_ptr cause) noexcept;

    const char* what() const noexcept override;
    std::size_t task_index() const noexcept { return task_index_; }
    const std::exception_ptr& cause() const noexcept { return cause_; }

private:
    std::size_t task_index_;
    std::exception_ptr cause_;
};

// Fixed worker pool. Construction starts workers, destruction joins them.
// Keep the executor alive for the full duration of every run.
class Executor {
public:
    static constexpr std::size_t max_workers = 256;

    explicit Executor(std::size_t worker_count);
    explicit Executor(ExecutorOptions options);
    ~Executor();
    Executor(const Executor&) = delete;
    Executor& operator=(const Executor&) = delete;

    std::size_t worker_count() const noexcept;
    std::span<const WorkerPlacement> worker_placement() const noexcept;

    // Synchronous. Throws TaskExecutionError after draining started tasks on
    // failure. Throws std::logic_error if the graph or executor is already
    // executing a run. Callables should not invoke executors recursively.
    void run(const TaskGraph& graph);
    void run(const TaskGraph& graph, RunTrace& trace);

private:
    void run_impl(const TaskGraph& graph, RunTrace* trace);
    struct State;
    std::unique_ptr<State> state_;
};

}
