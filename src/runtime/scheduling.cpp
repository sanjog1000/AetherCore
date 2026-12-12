#include "scheduling.hpp"

#include <algorithm>
#include <set>
#include <stdexcept>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__linux__)
#include <sched.h>
#endif

namespace aether {

std::string_view policy_name(SchedulingPolicy policy) noexcept {
    switch (policy) {
        case SchedulingPolicy::fifo: return "fifo";
        case SchedulingPolicy::locality: return "locality";
        case SchedulingPolicy::contention: return "contention";
        case SchedulingPolicy::contention_v2: return "contention-v2";
    }
    return "unknown";
}

std::string_view dispatch_reason_name(DispatchReason reason) noexcept {
    switch (reason) {
        case DispatchReason::fifo: return "fifo";
        case DispatchReason::no_hints: return "no_hints";
        case DispatchReason::no_eligible_pin: return "no_eligible_pin";
        case DispatchReason::no_recent_match: return "no_recent_match";
        case DispatchReason::same_worker: return "same_worker";
        case DispatchReason::shared_cache: return "shared_cache";
        case DispatchReason::contention_fallback: return "contention_fallback";
        case DispatchReason::contention_scored: return "contention_scored";
        case DispatchReason::contention_guard: return "contention_guard";
    }
    return "unknown";
}

namespace detail {
namespace {

bool contains(const std::vector<int>& list, int cpu) {
    return std::find(list.begin(), list.end(), cpu) != list.end();
}

const Cpu* cpu_row(const Environment& env, int id) {
    for (const auto& cpu : env.cpus) {
        if (cpu.id == id) {
            return &cpu;
        }
    }
    return nullptr;
}

bool trusted(const WorkerPlacement& p) {
    return p.requested_cpu && p.status == "pinned" &&
           (!p.startup_cpu || p.startup_cpu == p.requested_cpu);
}

}

std::vector<std::optional<int>> plan_cpus(const ExecutorOptions& options, const Environment& env) {
    std::vector<std::optional<int>> result(options.workers);
    if (options.placement == PlacementMode::explicit_cpus) {
        if (options.cpus.size() != options.workers) {
            throw std::invalid_argument("explicit placement needs one CPU per worker");
        }
        std::set<int> seen;
        for (std::size_t i = 0; i < options.workers; ++i) {
            const auto cpu = options.cpus[i];
            if (cpu < 0 || !seen.insert(cpu).second) {
                throw std::invalid_argument("explicit CPUs must be nonnegative and distinct");
            }
            if (!env.allowed.empty() && !contains(env.allowed, cpu)) {
                throw std::invalid_argument("CPU " + std::to_string(cpu) + " is outside the current allowed set");
            }
            result[i] = cpu;
        }
        return result;
    }
    if (!options.cpus.empty()) {
        throw std::invalid_argument("CPU IDs require explicit placement");
    }
    if (options.placement == PlacementMode::automatic) {
        std::vector<int> first, siblings;
        for (const auto cpu : env.allowed) {
            const auto* row = cpu_row(env, cpu);
            const bool has_sibling = row && std::any_of(first.begin(), first.end(), [&](int selected) {
                return contains(row->siblings, selected);
            });
            (has_sibling ? siblings : first).push_back(cpu);
        }
        first.insert(first.end(), siblings.begin(), siblings.end());
        for (std::size_t i = 0; i < std::min(first.size(), options.workers); ++i) {
            result[i] = first[i];
        }
    }
    return result;
}

std::optional<int> observed_cpu() noexcept {
#if defined(_WIN32)
    if (GetActiveProcessorGroupCount() == 1) {
        return static_cast<int>(GetCurrentProcessorNumber());
    }
#elif defined(__linux__)
    if (const int cpu = sched_getcpu(); cpu >= 0) {
        return cpu;
    }
#endif
    return std::nullopt;
}

std::vector<unsigned char> cache_weights(const Environment& env, std::span<const WorkerPlacement> places) {
    const auto count = places.size();
    std::vector<unsigned char> weights(count * count);
    for (std::size_t i = 0; i < count; ++i) {
        if (!trusted(places[i])) {
            continue;
        }
        weights[i * count + i] = 4;
        const auto a = *places[i].requested_cpu;
        for (std::size_t j = 0; j < i; ++j) {
            if (!trusted(places[j])) {
                continue;
            }
            const auto b = *places[j].requested_cpu;
            unsigned char weight = 0;
            for (const auto& cache : env.caches) {
                if (cache.level > 0 && (cache.type == "Data" || cache.type == "Unified") &&
                    contains(cache.shared, a) && contains(cache.shared, b)) {
                    const unsigned char shared = cache.level == 1 ? 3 : cache.level == 2 ? 2 : 1;
                    weight = std::max(weight, shared);
                }
            }
            weights[i * count + j] = weights[j * count + i] = weight;
        }
    }
    return weights;
}

std::vector<PressureLink> pressure_links(const Environment& env, std::span<const WorkerPlacement> places,
                                         std::span<const unsigned char> weights) {
    const auto count = places.size();
    std::vector<PressureLink> links(count * count);
    for (std::size_t i = 0; i < count; ++i) {
        if (!trusted(places[i])) {
            continue;
        }
        const int a = *places[i].requested_cpu;
        const auto* row = cpu_row(env, a);
        for (std::size_t j = 0; j < i; ++j) {
            if (!trusted(places[j])) {
                continue;
            }
            const int b = *places[j].requested_cpu;
            const auto* peer = cpu_row(env, b);
            const bool siblings = (row && contains(row->siblings, b)) ||
                                  (peer && contains(peer->siblings, a));
            links[i * count + j] = links[j * count + i] =
                {static_cast<unsigned char>(siblings ? 3 : 0), weights[i * count + j]};
        }
    }
    return links;
}

void PressureExposure::update(TaskPressure type, PressureLink link, bool reserve) noexcept {
    if (type == TaskPressure::unknown) {
        return;
    }
    const bool is_compute = type == TaskPressure::compute;
    const auto strength = is_compute ? link.compute : link.memory;
    if (strength != 0) {
        auto& count = (is_compute ? compute : memory)[strength - 1];
        if (reserve) {
            ++count;
        } else {
            --count;
        }
    }
}

PressureScore pressure_score(const PressureExposure& exposure, TaskPressure type) noexcept {
    PressureScore score;
    if (type == TaskPressure::unknown) {
        return score;
    }
    const auto& counts = type == TaskPressure::compute ? exposure.compute : exposure.memory;
    for (unsigned i = 0; i < counts.size(); ++i) {
        const auto count = counts[i];
        score.points += 2 * (i + 1) * count;
        score.peers += count;
        if (count != 0) {
            score.strength = i + 1;
        }
    }
    score.points = std::min(score.points, 32U);
    return score;
}

std::size_t History::slot(RegionId id) noexcept {
    id ^= id >> 33;
    id *= 0xff51afd7ed558ccdULL;
    return id % capacity;
}

void History::completed(std::size_t worker, std::span<const RegionUse> regions, bool trusted) {
    ++completed_;
    for (const auto& region : regions) {
        auto& entry = entries_[slot(region.id)];
        if (trusted) {
            entry = {region.id, worker, completed_};
            recorded_ = true;
        } else if (entry.id == region.id) {
            entry = {};
        }
    }
}

Score History::score(std::size_t worker, std::span<const RegionUse> regions,
                     std::span<const unsigned char> weights, std::size_t workers) const {
    Score result;
    for (const auto& region : regions) {
        const auto& entry = entries_[slot(region.id)];
        if (entry.id == region.id && completed_ - entry.at < horizon) {
            const auto weight = weights[worker * workers + entry.worker];
            result.points += weight;
            result.same_worker = result.same_worker || weight == 4;
        }
    }
    return result;
}

}
}
