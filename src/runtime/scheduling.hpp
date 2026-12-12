#pragma once

#include "aether/environment.hpp"
#include "aether/locality.hpp"
#include "aether/scheduling.hpp"

#include <array>
#include <span>

namespace aether::detail {

std::vector<std::optional<int>> plan_cpus(const ExecutorOptions&, const Environment&);
std::optional<int> observed_cpu() noexcept;
std::vector<unsigned char> cache_weights(const Environment&, std::span<const WorkerPlacement>);

struct PressureLink {
    unsigned char compute = 0;
    unsigned char memory = 0;
};

std::vector<PressureLink> pressure_links(const Environment&, std::span<const WorkerPlacement>,
                                         std::span<const unsigned char> cache_weights);

struct PressureExposure {
    std::array<unsigned, 3> compute{};
    std::array<unsigned, 3> memory{};

    void update(TaskPressure type, PressureLink link, bool reserve) noexcept;
};

struct PressureScore {
    unsigned points = 0;
    unsigned peers = 0;
    unsigned strength = 0;
};

PressureScore pressure_score(const PressureExposure&, TaskPressure) noexcept;

inline constexpr std::size_t lookahead = 8;
inline constexpr unsigned max_bypasses = 4;

struct Score {
    unsigned points = 0;
    bool same_worker = false;
};

class History {
public:
    void completed(std::size_t worker, std::span<const RegionUse> regions, bool trusted);
    Score score(std::size_t worker, std::span<const RegionUse> regions,
                std::span<const unsigned char> weights, std::size_t workers) const;
    bool has_records() const noexcept { return recorded_; }

private:
    struct Entry {
        RegionId id = 0;
        std::size_t worker = 0;
        std::size_t at = 0;
    };
    static constexpr std::size_t capacity = 1024;
    static constexpr std::size_t horizon = 512;

    static std::size_t slot(RegionId id) noexcept;
    std::array<Entry, capacity> entries_{};
    std::size_t completed_ = 0;
    bool recorded_ = false;
};

}
