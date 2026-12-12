#pragma once

#include "aether/locality.hpp"

#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <span>
#include <vector>

namespace aether {

class Executor;
class TaskGraphBuilder;

// A handle belongs to the builder that issued it. A default handle is invalid.
class TaskId {
public:
    TaskId() = default;
    std::size_t index() const noexcept { return index_; }

private:
    struct Identity {};
    friend class TaskGraphBuilder;

    TaskId(const std::shared_ptr<const Identity>& owner, std::size_t index)
        : owner_(owner), index_(index) {}

    std::weak_ptr<const Identity> owner_;
    std::size_t index_ = 0;
};

// A validated, immutable graph definition. Keep it and any referenced captures
// alive through Executor::run. The same graph supports sequential reuse.
class TaskGraph {
public:
    TaskGraph(const TaskGraph&) = delete;
    TaskGraph& operator=(const TaskGraph&) = delete;

    std::size_t size() const noexcept { return nodes_.size(); }
    std::size_t edge_count() const noexcept { return edge_count_; }
    std::span<const RegionUse> regions(std::size_t task_index) const { return nodes_.at(task_index).regions; }

private:
    friend class TaskGraphBuilder;
    friend class Executor;

    struct Node {
        std::function<void()> callable;
        std::vector<std::size_t> dependents;
        std::size_t predecessors = 0;
        std::vector<RegionUse> regions;
        TaskCostHint cost;
    };

    TaskGraph(std::vector<Node> nodes, std::size_t edge_count) noexcept;

    const std::vector<Node> nodes_;
    const std::size_t edge_count_;
    mutable std::atomic_flag in_use_{};
};

// One definition phase. Builder methods require external serialization.
// A successful build consumes the builder and invalidates its handles as
// dependency arguments. Their insertion indices remain useful for diagnostics.
class TaskGraphBuilder {
public:
    TaskGraphBuilder() = default;
    TaskGraphBuilder(const TaskGraphBuilder&) = delete;
    TaskGraphBuilder& operator=(const TaskGraphBuilder&) = delete;

    static constexpr std::size_t max_regions_per_task = 8;

    TaskId add_task(std::function<void()> callable);
    // Metadata only. Use graph edges to order accesses that conflict.
    void declare_region(const TaskId& task, RegionUse use);
    void set_task_cost(const TaskId& task, TaskCostHint hint);

    // Rejects invalid handles and self-edges immediately. Duplicate edges and
    // cycles are rejected by validate() and build().
    void add_dependency(const TaskId& prerequisite, const TaskId& dependent);
    void validate() const;
    TaskGraph build() &&;

private:
    void require_open() const;
    std::size_t checked_index(const TaskId& id) const;

    std::shared_ptr<const TaskId::Identity> identity_ = std::make_shared<TaskId::Identity>();
    std::vector<TaskGraph::Node> nodes_;
    std::size_t edge_count_ = 0;
};

}
