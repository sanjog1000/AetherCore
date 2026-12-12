
#include "aether/environment.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <system_error>

#if defined(__i386__) || defined(__x86_64__)
#include <cpuid.h>
#endif

#if defined(__linux__)
#include <sched.h>
#include <sys/utsname.h>
#include <unistd.h>
#elif defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winternl.h>
#include <bit>
#endif

namespace aether {
namespace {

bool contains(const std::vector<int>& cpus, int id) {
    return std::binary_search(cpus.begin(), cpus.end(), id);
}

std::string trim(std::string value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    return value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1);
}

std::string architecture() {
#if defined(__x86_64__)
    return "x86_64";
#elif defined(__aarch64__)
    return "aarch64";
#elif defined(__i386__)
    return "x86";
#else
    return "unknown";
#endif
}

struct CpuIdentity {
    std::string vendor;
    std::string model;
    std::string hybrid;
    std::string hypervisor;
    std::string hypervisor_id;
};

CpuIdentity cpu_identity() {
    CpuIdentity identity;
#if defined(__i386__) || defined(__x86_64__)
    unsigned a, b, c, d;
    const auto max_leaf = __get_cpuid_max(0, nullptr);
    if (max_leaf == 0) {
        return identity;
    }
    __cpuid(0, a, b, c, d);
    const std::array vendor{b, d, c};
    identity.vendor = std::string(reinterpret_cast<const char*>(vendor.data()), 12);
    if (__get_cpuid_max(0x80000000U, nullptr) >= 0x80000004U) {
        std::array<unsigned, 12> brand{};
        for (unsigned i = 0; i < 3; ++i) {
            __cpuid(0x80000002U + i, brand[4 * i], brand[4 * i + 1],
                    brand[4 * i + 2], brand[4 * i + 3]);
        }
        const std::string label(reinterpret_cast<const char*>(brand.data()), 48);
        identity.model = trim(label.substr(0, label.find('\0')));
    }
    __cpuid(1, a, b, c, d);
    identity.hypervisor = (c & (1U << 31)) ? "present" : "not_advertised";
    if (identity.hypervisor == "present") {
        __cpuid(0x40000000U, a, b, c, d);
        if (a >= 0x40000000U && a < 0x50000000U) {
            const std::array hypervisor{b, c, d};
            const std::string label(reinterpret_cast<const char*>(hypervisor.data()), 12);
            identity.hypervisor_id = trim(label.substr(0, label.find('\0')));
        }
    }
    if (max_leaf >= 7 && identity.vendor == "GenuineIntel") {
        __cpuid_count(7, 0, a, b, c, d);
        identity.hybrid = (d & (1U << 15)) ? "present" : "not_advertised";
    }
#endif
    return identity;
}

#if defined(__linux__)

namespace fs = std::filesystem;

std::string read_line(const fs::path& path) {
    std::ifstream input(path);
    std::string line;
    std::getline(input, line);
    return trim(std::move(line));
}

template <typename Integer>
std::optional<Integer> number(const std::string& field) {
    Integer parsed{};
    const auto end = field.data() + field.size();
    const auto [next, ec] = std::from_chars(field.data(), end, parsed);
    if (ec != std::errc{} || next != end || field.starts_with('-')) {
        return std::nullopt;
    }
    return parsed;
}

std::vector<int> parse_cpu_list(const std::string& line) {
    std::set<int> ids;
    std::istringstream stream(line);
    for (std::string item; std::getline(stream, item, ',');) {
        const auto split = item.find('-');
        const auto first = number<int>(item.substr(0, split));
        const auto last = split == std::string::npos ? first : number<int>(item.substr(split + 1));
        if (!first || !last || *last < *first || *last >= (1 << 20)) {
            return {};
        }
        for (int id = *first; id <= *last; ++id) {
            ids.insert(id);
        }
    }
    return {ids.begin(), ids.end()};
}

std::vector<cpu_set_t> linux_affinity() {
    for (std::size_t blocks = 1; blocks <= 1024; blocks *= 2) {
        std::vector<cpu_set_t> mask(blocks);
        if (sched_getaffinity(0, sizeof(cpu_set_t) * blocks, mask.data()) == 0) {
            return mask;
        }
        if (errno != EINVAL) {
            break;
        }
    }
    return {};
}

std::optional<std::uint64_t> cache_bytes(std::string label) {
    std::uint64_t multiplier = 1;
    if (label.ends_with('K') || label.ends_with('M') || label.ends_with('G')) {
        multiplier = label.back() == 'K' ? 1024 : label.back() == 'M' ? 1048576 : 1073741824;
        label.pop_back();
    }
    const auto count = number<std::uint64_t>(label);
    if (!count || *count > std::numeric_limits<std::uint64_t>::max() / multiplier) {
        return std::nullopt;
    }
    return *count * multiplier;
}

std::string mount_field(const std::string& encoded) {
    std::string plain;
    for (std::size_t i = 0; i < encoded.size(); ++i) {
        if (encoded[i] == '\\' && i + 3 < encoded.size() &&
            encoded.find_first_not_of("01234567", i + 1) >= i + 4) {
            const auto value = std::stoi(encoded.substr(i + 1, 3), nullptr, 8);
            plain += static_cast<char>(value);
            i += 3;
        } else {
            plain += encoded[i];
        }
    }
    return plain;
}

void set_headroom(Environment& env, std::uint64_t headroom) {
    env.memory_available = std::min(env.memory_available.value_or(headroom), headroom);
}

void linux_memory(Environment& env) {
    std::ifstream meminfo("/proc/meminfo");
    for (std::string line; std::getline(meminfo, line);) {
        if (line.starts_with("MemAvailable:")) {
            std::istringstream field(line.substr(13));
            std::uint64_t kib = 0;
            if (field >> kib && kib <= std::numeric_limits<std::uint64_t>::max() / 1024) {
                set_headroom(env, kib * 1024);
                env.metadata.emplace_back("linux_memavailable_bytes", std::to_string(kib * 1024));
            }
            break;
        }
    }
    std::ifstream cgroups("/proc/self/cgroup");
    std::string v2_path;
    bool legacy_memory = false;
    for (std::string line; std::getline(cgroups, line);) {
        if (line.starts_with("0::")) {
            v2_path = line.substr(3);
        }
        const auto first = line.find(':');
        const auto last = line.find(':', first + 1);
        if (first != std::string::npos && last != std::string::npos) {
            const auto controllers = "," + line.substr(first + 1, last - first - 1) + ",";
            legacy_memory = legacy_memory || controllers.find(",memory,") != std::string::npos;
        }
    }

    std::string visibility = "cgroup v2 membership unavailable";
    if (legacy_memory) {
        visibility = "legacy memory controller not inspected";
    } else if (!v2_path.empty()) {
        visibility = "cgroup v2 mount or membership unavailable";
        std::ifstream mounts("/proc/self/mountinfo");
        for (std::string line; std::getline(mounts, line);) {
            const auto separator = line.find(" - cgroup2 ");
            if (separator == std::string::npos) {
                continue;
            }
            std::istringstream fields(line.substr(0, separator));
            std::string id, parent, device, root, mount;
            if (!(fields >> id >> parent >> device >> root >> mount)) {
                continue;
            }
            const fs::path base(mount_field(mount));
            const auto relative = fs::path(v2_path).lexically_relative(mount_field(root));
            if (relative.empty() || std::find(relative.begin(), relative.end(), fs::path("..")) != relative.end()) {
                continue;
            }
            auto directory = (base / relative).lexically_normal();
            if (directory.filename().empty()) {
                directory = directory.parent_path();
            }
            std::error_code directory_error;
            if (!fs::is_directory(directory, directory_error)) {
                continue;
            }
            const auto quota = read_line(directory / "cpu.max");
            if (!quota.empty()) {
                env.metadata.emplace_back("cgroup_v2_cpu_max_leaf_quota_period_us", quota);
            }
            visibility = "visible cgroup v2 memory limits inspected";
            bool limits_unknown = mount_field(root) != "/";
            std::optional<std::uint64_t> cgroup_headroom;
            for (;;) {
                const auto limit_label = read_line(directory / "memory.max");
                const auto limit = number<std::uint64_t>(limit_label);
                const auto current = number<std::uint64_t>(read_line(directory / "memory.current"));
                if (limit && current) {
                    const auto headroom = *limit > *current ? *limit - *current : 0;
                    cgroup_headroom = std::min(cgroup_headroom.value_or(headroom), headroom);
                } else if (limit || (limit_label.empty() && directory != base)) {
                    limits_unknown = true;
                }
                if (directory == base) {
                    break;
                }
                const auto parent_directory = directory.parent_path();
                if (parent_directory == directory) {
                    limits_unknown = true;
                    break;
                }
                directory = parent_directory;
            }
            if (limits_unknown) {
                visibility = "one or more cgroup v2 memory limits unavailable";
            }
            if (cgroup_headroom) {
                set_headroom(env, *cgroup_headroom);
                env.metadata.emplace_back("cgroup_v2_headroom_bytes", std::to_string(*cgroup_headroom));
            }
            break;
        }
    }
    env.metadata.emplace_back("memory_constraint_visibility", visibility);
    if (visibility != "visible cgroup v2 memory limits inspected") {
        // The visible system memory may greatly exceed a hidden container limit.
        set_headroom(env, 128ULL * 1024 * 1024);
    }
}

void linux_topology(Environment& env) {
    const fs::path sysfs("/sys/devices/system/cpu");
    const auto mask = linux_affinity();
    if (!mask.empty()) {
        const auto bytes = mask.size() * sizeof(cpu_set_t);
        for (std::size_t i = 0; i < bytes * 8; ++i) {
            if (CPU_ISSET_S(i, bytes, mask.data())) {
                env.allowed.push_back(static_cast<int>(i));
            }
        }
    }
    auto visible = parse_cpu_list(read_line(sysfs / "online"));
    if (visible.empty()) {
        visible = env.allowed;
    }
    const auto count = sysconf(_SC_NPROCESSORS_ONLN);
    if (count > 0) {
        env.metadata.emplace_back("logical_cpus_online", std::to_string(count));
    }
    const fs::path pmu("/sys/bus/event_source/devices");
    const auto core_cpus = parse_cpu_list(read_line(pmu / "cpu_core/cpus"));
    const auto atom_cpus = parse_cpu_list(read_line(pmu / "cpu_atom/cpus"));
    std::set<std::string> seen_caches;
    for (const auto id : visible) {
        const auto cpu = sysfs / ("cpu" + std::to_string(id));
        const auto topology = cpu / "topology";
        auto siblings = read_line(topology / "core_cpus_list");
        if (siblings.empty()) {
            siblings = read_line(topology / "thread_siblings_list");
        }
        std::string core_class;
        if (contains(core_cpus, id)) {
            core_class = "linux_pmu_cpu_core";
        } else if (contains(atom_cpus, id)) {
            core_class = "linux_pmu_cpu_atom";
        }
        env.cpus.push_back({id, number<int>(read_line(topology / "physical_package_id")),
                            number<int>(read_line(topology / "core_id")),
                            std::move(core_class), parse_cpu_list(siblings)});

        std::error_code ec;
        for (fs::directory_iterator entry(cpu / "cache", ec), end; !ec && entry != end;
             entry.increment(ec)) {
            const auto path = entry->path();
            if (!path.filename().string().starts_with("index")) {
                continue;
            }
            const auto level = number<int>(read_line(path / "level"));
            if (!level) {
                continue;
            }
            Cache cache{*level, read_line(path / "type"), cache_bytes(read_line(path / "size")),
                        number<unsigned>(read_line(path / "coherency_line_size")),
                        parse_cpu_list(read_line(path / "shared_cpu_list")), id,
                        read_line(path / "id")};
            const auto shared = cpu_list(cache.shared);
            const auto key = std::to_string(cache.level) + "/" + cache.type + "/" +
                             cache.instance_id + "/" + shared;
            if (cache.shared.empty() || seen_caches.insert(key).second) {
                env.caches.push_back(std::move(cache));
            }
        }
    }
}

#elif defined(_WIN32)

std::vector<int> mask_cpus(KAFFINITY mask) {
    std::vector<int> ids;
    for (unsigned i = 0; i < sizeof(mask) * 8; ++i) {
        if ((mask & (KAFFINITY{1} << i)) != 0) {
            ids.push_back(static_cast<int>(i));
        }
    }
    return ids;
}

void windows_topology(Environment& env) {
    const auto groups = GetActiveProcessorGroupCount();
    env.metadata.emplace_back("windows_processor_groups", std::to_string(groups));
    env.metadata.emplace_back("logical_cpus_online",
                              std::to_string(GetActiveProcessorCount(ALL_PROCESSOR_GROUPS)));
    if (groups != 1 || sizeof(void*) != 8) {
        env.metadata.emplace_back("topology_constraint", "Windows topology requires one processor group and a 64-bit process");
        return;
    }
    DWORD_PTR allowed = 0, active = 0;
    if (GetProcessAffinityMask(GetCurrentProcess(), &allowed, &active)) {
        env.allowed = mask_cpus(allowed);
    }

    DWORD bytes = 0;
    GetLogicalProcessorInformationEx(RelationAll, nullptr, &bytes);
    if (bytes == 0) {
        return;
    }
    std::vector<std::uint64_t> storage((static_cast<std::size_t>(bytes) + 7) / 8);
    if (!GetLogicalProcessorInformationEx(RelationAll,
            reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(storage.data()), &bytes)) {
        return;
    }
    std::map<int, Cpu> cpus;
    for (const int id : mask_cpus(active)) {
        cpus.emplace(id, Cpu{id, {}, {}, {}, {}});
    }

    int package = 0, core = 0;
    const auto* data = reinterpret_cast<const unsigned char*>(storage.data());
    for (std::size_t offset = 0; bytes - offset >= 8;) {
        const auto* info = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(data + offset);
        if (info->Size < 8 || info->Size > bytes - offset) {
            break;
        }
        if ((info->Relationship == RelationProcessorCore ||
             info->Relationship == RelationProcessorPackage) && info->Processor.GroupCount == 1) {
            const auto ids = mask_cpus(info->Processor.GroupMask[0].Mask);
            for (const auto id : ids) {
                auto& cpu = cpus.try_emplace(id, Cpu{id, {}, {}, {}, {}}).first->second;
                if (info->Relationship == RelationProcessorCore) {
                    cpu.core = core;
                    cpu.core_class = "windows_efficiency_class_" +
                                     std::to_string(info->Processor.EfficiencyClass);
                    cpu.siblings = ids;
                } else {
                    cpu.package = package;
                }
            }
            if (info->Relationship == RelationProcessorCore) {
                ++core;
            } else {
                ++package;
            }
        } else if (info->Relationship == RelationCache) {
            const auto& cache = info->Cache;
            const auto ids = mask_cpus(cache.GroupMask.Mask);
            const char* type = "unknown";
            switch (cache.Type) {
                case CacheUnified: type = "Unified"; break;
                case CacheInstruction: type = "Instruction"; break;
                case CacheData: type = "Data"; break;
                case CacheTrace: type = "Trace"; break;
                default: break;
            }
            env.caches.push_back({cache.Level, type, cache.CacheSize, cache.LineSize, ids,
                                  ids.empty() ? -1 : ids.front(), {}});
        }
        offset += info->Size;
    }
    for (auto& [id, cpu] : cpus) {
        env.cpus.push_back(std::move(cpu));
    }
}

#endif

const Cache* last_data_cache(const Environment& env, int cpu) {
    const Cache* last = nullptr;
    for (const auto& cache : env.caches) {
        if ((cache.type == "Data" || cache.type == "Unified") &&
            (cache.reporter == cpu || contains(cache.shared, cpu)) &&
            (!last || cache.level > last->level)) {
            last = &cache;
        }
    }
    return last;
}

enum class Relationship { shared_cache, different_cache, unknown, same_core };

Relationship relationship(const Environment& env, int probe, int competitor) {
    const auto row = std::find_if(env.cpus.begin(), env.cpus.end(),
                                  [&](const Cpu& cpu) { return cpu.id == probe; });
    if (row != env.cpus.end() && contains(row->siblings, competitor)) {
        return Relationship::same_core;
    }
    const auto* cache = last_data_cache(env, probe);
    const auto* other = last_data_cache(env, competitor);
    if (cache && contains(cache->shared, competitor)) {
        return Relationship::shared_cache;
    }
    if (cache && other && !cache->shared.empty() && !other->shared.empty()) {
        return Relationship::different_cache;
    }
    return Relationship::unknown;
}

}

Environment discover() {
    Environment env;
    std::string host, os, release, wsl, perf;
    auto identity = cpu_identity();
#if defined(__linux__)
    os = "Linux";
    utsname system{};
    if (uname(&system) == 0) {
        host = system.nodename;
        release = system.release;
    }
    auto kernel = release + " " + read_line("/proc/version");
    std::transform(kernel.begin(), kernel.end(), kernel.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    wsl = kernel.find("microsoft") != std::string::npos || kernel.find("wsl") != std::string::npos
              ? "detected" : "not_detected";
    std::ifstream cpuinfo("/proc/cpuinfo");
    for (std::string line; (identity.model.empty() || identity.vendor.empty()) &&
                           std::getline(cpuinfo, line);) {
        const auto colon = line.find(':');
        if (colon == std::string::npos) {
            continue;
        }
        const auto key = trim(line.substr(0, colon));
        if (identity.model.empty() && key == "model name") {
            identity.model = trim(line.substr(colon + 1));
        }
        if (identity.vendor.empty() && key == "vendor_id") {
            identity.vendor = trim(line.substr(colon + 1));
        }
    }
    linux_topology(env);
    linux_memory(env);
    perf = read_line("/proc/sys/kernel/perf_event_paranoid");
    env.metadata.emplace_back("linux_perf_event_paranoid", perf.empty() ? "unknown" : perf);
    perf = "external perf stat; event support and permissions require a separate check";
#elif defined(_WIN32)
    os = "Windows";
    std::array<char, MAX_COMPUTERNAME_LENGTH + 1> name{};
    DWORD length = name.size();
    if (GetComputerNameA(name.data(), &length)) {
        host.assign(name.data(), length);
    }
    using VersionFn = LONG (WINAPI*)(PRTL_OSVERSIONINFOW);
    const auto ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto version_fn = ntdll ? std::bit_cast<VersionFn>(GetProcAddress(ntdll, "RtlGetVersion")) : nullptr;
    RTL_OSVERSIONINFOW version{};
    version.dwOSVersionInfoSize = sizeof(version);
    if (version_fn && version_fn(&version) == 0) {
        release = std::to_string(version.dwMajorVersion) + "." + std::to_string(version.dwMinorVersion) +
                  "." + std::to_string(version.dwBuildNumber);
    }
    windows_topology(env);
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    if (GlobalMemoryStatusEx(&memory)) {
        env.memory_available = std::min(memory.ullAvailPhys, memory.ullAvailPageFile);
        env.metadata.emplace_back("windows_available_physical_bytes", std::to_string(memory.ullAvailPhys));
        env.metadata.emplace_back("windows_available_commit_bytes", std::to_string(memory.ullAvailPageFile));
    }
    wsl = "not_applicable";
    perf = "Linux perf unavailable on native Windows";
#else
    os = "unsupported";
    perf = "unavailable";
#endif

    const auto field = [&](std::string key, std::string actual) {
        env.metadata.emplace_back(std::move(key), actual.empty() ? "unknown" : std::move(actual));
    };
    field("host", host);
    field("os", os);
    field("kernel_release", release);
    field("architecture", architecture());
    field("cpu_vendor", identity.vendor);
    field("cpu_model", identity.model);
    field("intel_hybrid_cpuid", identity.hybrid);
    field("hypervisor_cpuid", identity.hypervisor);
    field("hypervisor_id", identity.hypervisor_id);
    field("wsl", wsl);
    field("perf", perf);
    field("allowed_cpus", cpu_list(env.allowed));
    field("memory_headroom_bytes", env.memory_available ? std::to_string(*env.memory_available) : "");

    const auto count = std::count_if(env.cpus.begin(), env.cpus.end(), [](const Cpu& cpu) {
        return cpu.core && cpu.package && !cpu.siblings.empty();
    });
    field("core_topology", env.cpus.empty() || count == 0 ? "unavailable" :
                           static_cast<std::size_t>(count) == env.cpus.size() ? "reported" : "partial");
    field("cache_topology", env.caches.empty() ? "unavailable" : "reported where exposed");
    if (std::none_of(env.metadata.begin(), env.metadata.end(),
                     [](const auto& entry) { return entry.first == "logical_cpus_online"; })) {
        field("logical_cpus_online", {});
    }
    return env;
}

Placement pin_thread(std::string role, std::optional<int> cpu) {
    Placement placement{std::move(role), cpu, "not_requested", {}};
    if (!cpu) {
        return placement;
    }
    placement.status = "failed";
    if (*cpu < 0) {
        placement.detail = "negative CPU ID";
        return placement;
    }
#if defined(__linux__)
    auto mask = linux_affinity();
    const auto bytes = mask.size() * sizeof(cpu_set_t);
    if (static_cast<std::size_t>(*cpu) >= bytes * 8) {
        placement.detail = "CPU ID outside the available affinity mask width";
        return placement;
    }
    CPU_ZERO_S(bytes, mask.data());
    CPU_SET_S(*cpu, bytes, mask.data());
    if (sched_setaffinity(0, bytes, mask.data()) == 0) {
        placement.status = "pinned";
    } else {
        placement.detail = std::error_code(errno, std::generic_category()).message();
    }
#elif defined(_WIN32)
    if (GetActiveProcessorGroupCount() != 1 || *cpu >= static_cast<int>(sizeof(DWORD_PTR) * 8)) {
        placement.detail = "CPU ID outside the supported Windows processor group";
        return placement;
    }
    if (SetThreadAffinityMask(GetCurrentThread(), DWORD_PTR{1} << *cpu) != 0) {
        placement.status = "pinned";
    } else {
        placement.detail = "Windows error " + std::to_string(GetLastError());
    }
#else
    placement.detail = "platform does not expose thread affinity";
#endif
    return placement;
}

std::string cpu_list(const std::vector<int>& cpus) {
    std::ostringstream out;
    for (std::size_t i = 0; i < cpus.size();) {
        if (i != 0) {
            out << ',';
        }
        const auto start = cpus[i];
        out << start;
        while (i + 1 < cpus.size() && cpus[i + 1] == cpus[i] + 1) {
            ++i;
        }
        if (cpus[i] != start) {
            out << '-' << cpus[i];
        }
        ++i;
    }
    return out.str();
}

std::string placement_relationship(const Environment& env, int probe, int competitor) {
    switch (relationship(env, probe, competitor)) {
        case Relationship::shared_cache: return "shared_observed_last_level_cache";
        case Relationship::different_cache: return "different_observed_last_level_caches";
        case Relationship::same_core: return "same_reported_core";
        case Relationship::unknown: return "unknown";
    }
    return "unknown";
}

std::vector<int> competitor_candidates(const Environment& env, int probe) {
    std::vector<int> candidates;
    for (const auto id : env.allowed) {
        if (id != probe) {
            candidates.push_back(id);
        }
    }
    std::stable_sort(candidates.begin(), candidates.end(), [&](int a, int b) {
        return relationship(env, probe, a) < relationship(env, probe, b);
    });
    return candidates;
}

}
