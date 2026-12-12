
#include "aether/results.hpp"

#include <algorithm>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <stdexcept>

namespace aether {
namespace {

const char* unit(Metric metric) {
    return metric == Metric::latency ? "ns/access" : "B/s";
}

template <typename T>
std::string optional_text(std::optional<T> field) {
    return field ? std::to_string(*field) : "";
}

std::string known(const std::string& field) {
    return field.empty() ? "unknown" : field;
}

template <typename Write>
void csv_file(const std::filesystem::path& directory, const char* name, Write write) {
    const auto path = directory / name;
    std::ofstream out(path, std::ios::binary);
    if (!out) {
        throw std::runtime_error("cannot open CSV file: " + path.string());
    }
    out.imbue(std::locale::classic());
    out << std::setprecision(std::numeric_limits<double>::max_digits10);
    write(out);
    out.close();
    if (!out) {
        throw std::runtime_error("could not finish writing CSV file: " + path.string());
    }
}

void write_metadata(std::ostream& out, const Metadata& metadata) {
    out << "key,value\n";
    for (const auto& [key, entry] : metadata) {
        out << csv_field(key) << ',' << csv_field(entry) << '\n';
    }
}

}

void Run::add_sample(Series& target, Sample sample) {
    if (!(sample.seconds > 0)) {
        throw std::runtime_error("sample elapsed time rounded to zero; increase loads or passes");
    }
    sample.order = ++samples_recorded_;
    target.samples.push_back(sample);
}

std::string csv_field(const std::string& field) {
    if (field.find_first_of(",\"\n\r") == std::string::npos) {
        return field;
    }
    std::string escaped = "\"";
    for (const char ch : field) {
        if (ch == '"') {
            escaped += '"';
        }
        escaped += ch;
    }
    escaped += '"';
    return escaped;
}

void print_topology(std::ostream& out, const Environment& env) {
    for (const auto& [key, entry] : env.metadata) {
        out << key << ": " << entry << '\n';
    }
    if (!env.cpus.empty()) {
        out << "\nCPU  Allowed  Package  Core  Siblings  Core class\n";
        for (const auto& cpu : env.cpus) {
            const auto allowed = std::find(env.allowed.begin(), env.allowed.end(), cpu.id) != env.allowed.end();
            out << cpu.id << "  " << (env.allowed.empty() ? "unknown" : allowed ? "yes" : "no")
                << "  " << known(optional_text(cpu.package)) << "  " << known(optional_text(cpu.core))
                << "  " << known(cpu_list(cpu.siblings)) << "  " << known(cpu.core_class) << '\n';
        }
    }
    if (!env.caches.empty()) {
        out << "\nLevel  Type  Bytes  Line bytes  Sharing CPUs  Reporter  Instance ID\n";
        for (const auto& cache : env.caches) {
            out << 'L' << cache.level << "  " << known(cache.type) << "  " << known(optional_text(cache.bytes))
                << "  " << known(optional_text(cache.line_bytes)) << "  "
                << known(cpu_list(cache.shared)) << "  " << cache.reporter << "  "
                << known(cache.instance_id) << '\n';
        }
    }
    if (env.allowed.size() >= 2) {
        const auto probe = env.allowed.front();
        const auto candidate = competitor_candidates(env, probe).front();
        out << "\nDefault contention candidate for CPU " << probe << ": CPU " << candidate
            << " (" << placement_relationship(env, probe, candidate) << ")\n";
    }
}

void print_run(std::ostream& out, const Run& run) {
    for (const auto& [key, entry] : run.metadata) {
        out << key << ": " << entry << '\n';
    }
    for (const auto& placement : run.placements) {
        out << placement.role << " affinity: " << placement.status;
        if (placement.requested) {
            out << " CPU " << *placement.requested;
        }
        if (!placement.detail.empty()) {
            out << " (" << placement.detail << ')';
        }
        out << '\n';
    }
    if (std::any_of(run.placements.begin(), run.placements.end(),
                    [](const Placement& placement) { return placement.status == "failed"; })) {
        out << "Warning: at least one requested CPU placement could not be enforced.\n";
    }

    out << '\n' << std::setprecision(6);
    for (const auto& series : run.series) {
        const auto stats = summarize(series.samples, series.metric);
        out << series.phase << ' ' << series.operation << ' ' << series.working_set_bytes
            << " B | n=" << series.samples.size() << " median=" << stats.median
            << " MAD=" << stats.mad << " min=" << stats.minimum << " max=" << stats.maximum
            << ' ' << unit(series.metric) << '\n';
        for (const auto& sample : series.samples) {
            out << "  sample " << sample.order << ": " << value(sample, series.metric)
                << ' ' << unit(series.metric) << ", " << sample.seconds << " s, "
                << sample.operations
                << (series.metric == Metric::latency ? " loads" : " passes");
            if (series.metric == Metric::bandwidth) {
                out << ", " << sample.bytes_processed << " B processed";
            }
            out << '\n';
        }
    }
}

void save_results(const std::filesystem::path& directory, const Environment& env,
                  const Run* run) {
    if (directory.has_parent_path()) {
        std::filesystem::create_directories(directory.parent_path());
    }
    if (!std::filesystem::create_directory(directory)) {
        throw std::runtime_error("output directory already exists: " + directory.string());
    }

    csv_file(directory, "machine.csv", [&](auto& out) { write_metadata(out, env.metadata); });
    csv_file(directory, "cpus.csv", [&](auto& out) {
        out << "cpu,allowed,package,core,core_class,core_siblings\n";
        for (const auto& cpu : env.cpus) {
            const auto allowed = std::find(env.allowed.begin(), env.allowed.end(), cpu.id) != env.allowed.end();
            out << cpu.id << ',' << (env.allowed.empty() ? "" : allowed ? "yes" : "no")
                << ',' << optional_text(cpu.package) << ',' << optional_text(cpu.core) << ','
                << csv_field(cpu.core_class) << ',' << csv_field(cpu_list(cpu.siblings)) << '\n';
        }
    });
    csv_file(directory, "caches.csv", [&](auto& out) {
        out << "level,type,bytes,line_bytes,shared_cpus,reporter_cpu,instance_id\n";
        for (const auto& cache : env.caches) {
            out << cache.level << ',' << csv_field(cache.type) << ',' << optional_text(cache.bytes)
                << ',' << optional_text(cache.line_bytes) << ',' << csv_field(cpu_list(cache.shared))
                << ',' << (cache.reporter >= 0 ? std::to_string(cache.reporter) : "") << ','
                << csv_field(cache.instance_id) << '\n';
        }
    });
    if (!run) {
        return;
    }
    csv_file(directory, "affinity.csv", [&](auto& out) {
        out << "role,requested_cpu,status,detail\n";
        for (const auto& p : run->placements) {
            out << csv_field(p.role) << ',' << optional_text(p.requested) << ','
                << csv_field(p.status) << ',' << csv_field(p.detail) << '\n';
        }
    });
    csv_file(directory, "samples.csv", [&](auto& out) {
        out << "phase,operation,working_set_bytes,sample_index,measurement_order,elapsed_seconds,"
               "operation_count,operation_unit,bytes_processed,value,unit\n";
        for (const auto& series : run->series) {
            std::size_t index = 0;
            for (const auto& sample : series.samples) {
                out << csv_field(series.phase) << ',' << csv_field(series.operation) << ','
                    << series.working_set_bytes << ',' << ++index << ',' << sample.order << ','
                    << sample.seconds << ',' << sample.operations << ','
                    << (series.metric == Metric::latency ? "loads" : "passes") << ',';
                if (series.metric == Metric::bandwidth) {
                    out << sample.bytes_processed;
                }
                out << ',' << value(sample, series.metric) << ',' << unit(series.metric) << '\n';
            }
        }
    });
    csv_file(directory, "summary.csv", [&](auto& out) {
        out << "phase,operation,working_set_bytes,sample_count,median,mad,min,max,unit\n";
        for (const auto& series : run->series) {
            const auto stats = summarize(series.samples, series.metric);
            out << csv_field(series.phase) << ',' << csv_field(series.operation) << ','
                << series.working_set_bytes << ',' << series.samples.size() << ',' << stats.median
                << ',' << stats.mad << ',' << stats.minimum << ',' << stats.maximum << ','
                << unit(series.metric) << '\n';
        }
    });
    csv_file(directory, "run.csv", [&](auto& out) { write_metadata(out, run->metadata); });
}

}
