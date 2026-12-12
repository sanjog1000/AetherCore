
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace aether {

using Metadata = std::vector<std::pair<std::string, std::string>>;

struct Cpu {
    int id;
    std::optional<int> package;
    std::optional<int> core;
    std::string core_class;
    std::vector<int> siblings;
};

struct Cache {
    int level;
    std::string type;
    std::optional<std::uint64_t> bytes;
    std::optional<unsigned> line_bytes;
    std::vector<int> shared;
    int reporter;
    std::string instance_id;
};

struct Environment {
    Metadata metadata;
    std::vector<int> allowed;
    std::vector<Cpu> cpus;
    std::vector<Cache> caches;
    std::optional<std::uint64_t> memory_available;
};

struct Placement {
    std::string role;
    std::optional<int> requested;
    std::string status;
    std::string detail;
};

Environment discover();
Placement pin_thread(std::string role, std::optional<int> cpu);
std::string cpu_list(const std::vector<int>& cpus);
std::string placement_relationship(const Environment& env, int probe, int competitor);
std::vector<int> competitor_candidates(const Environment& env, int probe);

}
