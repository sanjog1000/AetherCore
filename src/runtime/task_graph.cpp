#include "aether/task_graph.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

namespace aether {

TaskGraph::TaskGraph(std::vector<Node> nodes, std::size_t edge_count) noexcept
    : nodes_(std::move(nodes)), edge_count_(edge_count) {}

void TaskGraphBuilder::require_open() const {
    if (!identity_) {
        throw std::logic_error("task graph builder has already been consumed");
    }
}

std::size_t TaskGraphBuilder::checked_index(const TaskId& id) const {
    if (id.owner_.lock() != identity_ || id.index_ >= nodes_.size()) {
        throw std::invalid_argument("task handle does not belong to this graph builder");
    }
    return id.index_;
}

TaskId TaskGraphBuilder::add_task(std::function<void()> callable) {
    require_open();
    if (!callable) {
        throw std::invalid_argument("task callable must be non-empty");
    }
    const auto index = nodes_.size();
    nodes_.push_back({std::move(callable), {}, 0, {}, {}});
    return TaskId(identity_, index);
}

void TaskGraphBuilder::declare_region(const TaskId& task, RegionUse use) {
    require_open();
    auto& regions = nodes_[checked_index(task)].regions;
    if (use.id == 0 || (use.access != RegionAccess::read && use.access != RegionAccess::write &&
                        use.access != RegionAccess::read_write)) {
        throw std::invalid_argument("invalid region ID or access mode");
    }
    if (std::any_of(regions.begin(), regions.end(), [&](const RegionUse& entry) { return entry.id == use.id; })) {
        throw std::invalid_argument("duplicate region declaration; use read_write for both");
    }
    if (regions.size() == max_regions_per_task) {
        throw std::length_error("too many region declarations on one task");
    }
    regions.push_back(use);
}

void TaskGraphBuilder::set_task_cost(const TaskId& task, TaskCostHint hint) {
    require_open();
    auto& cost = nodes_[checked_index(task)].cost;
    if (hint.work_units < 1 || hint.work_units > 8 ||
        (hint.pressure != TaskPressure::unknown && hint.pressure != TaskPressure::compute &&
         hint.pressure != TaskPressure::memory)) {
        throw std::invalid_argument("invalid task cost hint; work units must be from 1 to 8");
    }
    if (cost.work_units != 0) {
        throw std::invalid_argument("duplicate task cost hint");
    }
    cost = hint;
}

void TaskGraphBuilder::add_dependency(const TaskId& prerequisite, const TaskId& dependent) {
    require_open();
    const auto from = checked_index(prerequisite);
    const auto to = checked_index(dependent);
    if (from == to) {
        throw std::invalid_argument("a task cannot depend on itself");
    }
    if (edge_count_ == std::numeric_limits<std::size_t>::max()) {
        throw std::length_error("task graph edge count is too large");
    }

    nodes_[from].dependents.push_back(to);
    ++nodes_[to].predecessors;
    ++edge_count_;
}

void TaskGraphBuilder::validate() const {
    require_open();
    const auto size = nodes_.size();
    std::vector<std::size_t> seen_from(size, size);
    std::vector<std::size_t> pending;
    std::vector<std::size_t> ready;
    pending.reserve(size);
    ready.reserve(size);

    for (std::size_t index = 0; index < size; ++index) {
        const auto& node = nodes_[index];
        for (const auto dependent : node.dependents) {
            if (seen_from[dependent] == index) {
                throw std::invalid_argument("task graph contains a duplicate dependency");
            }
            seen_from[dependent] = index;
        }
        pending.push_back(node.predecessors);
        if (node.predecessors == 0) {
            ready.push_back(index);
        }
    }

    for (std::size_t head = 0; head < ready.size(); ++head) {
        for (const auto dependent : nodes_[ready[head]].dependents) {
            if (--pending[dependent] == 0) {
                ready.push_back(dependent);
            }
        }
    }
    if (ready.size() != size) {
        throw std::invalid_argument("task graph contains a cycle");
    }
}

TaskGraph TaskGraphBuilder::build() && {
    validate();
    identity_.reset();
    return TaskGraph(std::move(nodes_), edge_count_);
}

}
