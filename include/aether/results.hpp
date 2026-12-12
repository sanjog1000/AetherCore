
#pragma once

#include "aether/environment.hpp"
#include "aether/measurement.hpp"

#include <filesystem>
#include <iosfwd>
#include <string>
#include <vector>

namespace aether {

struct Series {
    std::string phase;
    std::string operation;
    Metric metric;
    std::uint64_t working_set_bytes;
    std::vector<Sample> samples;
};

struct Run {
    Metadata metadata;
    std::vector<Placement> placements;
    std::vector<Series> series;

    void add_sample(Series& target, Sample sample);

private:
    std::size_t samples_recorded_ = 0;
};

void print_topology(std::ostream& out, const Environment& env);
void print_run(std::ostream& out, const Run& run);
void save_results(const std::filesystem::path& directory, const Environment& env,
                  const Run* run);
std::string csv_field(const std::string& field);

}
