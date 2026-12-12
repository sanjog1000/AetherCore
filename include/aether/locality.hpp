#pragma once

#include <cstdint>

namespace aether {

// Application-scoped name for a data region. Zero is reserved.
using RegionId = std::uint64_t;
enum class RegionAccess { read, write, read_write };

enum class TaskPressure { unknown, compute, memory };

// Ordinal caller estimate. Work 0 denotes an absent hint.
struct TaskCostHint {
    unsigned work_units = 0;
    TaskPressure pressure = TaskPressure::unknown;
};

struct RegionUse {
    RegionId id;
    RegionAccess access;
};

}
