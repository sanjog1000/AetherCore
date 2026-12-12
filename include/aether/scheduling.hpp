#pragma once

#include "aether/locality.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace aether {

enum class SchedulingPolicy { fifo, locality, contention, contention_v2 };
enum class PlacementMode { unpinned, automatic, explicit_cpus };

struct ContentionOptions {
    bool queue_delay = true;
    bool sharing = true;
    bool region_reuse = true;
    unsigned max_bypasses = 4;
};

struct ExecutorOptions {
    std::size_t workers = 1;
    SchedulingPolicy policy = SchedulingPolicy::fifo;
    PlacementMode placement = PlacementMode::unpinned;
    std::vector<int> cpus;
    ContentionOptions contention{};
};

struct WorkerPlacement {
    std::optional<int> requested_cpu;
    std::string status;
    std::string detail;
    std::optional<int> startup_cpu;
};

enum class DispatchReason { fifo, no_hints, no_eligible_pin, no_recent_match, same_worker, shared_cache,
                            contention_fallback, contention_scored, contention_guard };
std::string_view policy_name(SchedulingPolicy policy) noexcept;
std::string_view dispatch_reason_name(DispatchReason reason) noexcept;

inline constexpr std::size_t no_trace_index = std::numeric_limits<std::size_t>::max();

struct TaskTrace {
    std::size_t hint_count = 0;
    std::size_t ready_order = 0;
    std::size_t dispatch_order = 0;
    std::size_t completion_order = 0;
    std::size_t queue_offset = 0;
    std::size_t ready_by_task = no_trace_index;
    std::size_t ready_by_worker = no_trace_index;
    std::array<std::uint64_t, 4> eligible_workers{};
    std::size_t assigned_worker = no_trace_index;
    std::size_t executing_worker = no_trace_index;
    DispatchReason reason = DispatchReason::fifo;
    unsigned score = 0;
    unsigned bypassed = 0;
    std::size_t ready_queue_size = 0;
    std::size_t completed_at_assignment = 0;
    TaskCostHint task_cost{};
    unsigned estimated_queue_work = 0;
    unsigned queue_penalty = 0;
    unsigned pressure_penalty = 0;
    unsigned estimated_pressure_points = 0;
    unsigned pressure_peers = 0;
    unsigned sharing_strength = 0;
    int net_score = 0;
    bool progress_override = false;
    bool succeeded = false;
    bool threw = false;
    int start_cpu = -1;
    int end_cpu = -1;
    std::int64_t ready_ns = -1;
    std::int64_t assigned_ns = -1;
    std::int64_t claim_ns = -1;
    std::int64_t start_ns = -1;
    std::int64_t end_ns = -1;
    std::int64_t decision_ns = -1;
};

struct RunTrace {
    std::vector<TaskTrace> tasks;  // Indexed by TaskId::index().
    std::size_t submitted = 0;
    std::size_t made_ready = 0;
    std::size_t assigned = 0;
    std::size_t claimed = 0;
    std::size_t completed = 0;     // Successfully returned from the callable.
    std::size_t failed = 0;
    std::size_t skipped = 0;      // Submitted but not claimed when the run ended.
};

}
