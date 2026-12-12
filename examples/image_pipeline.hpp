#pragma once

#include "aether/task_graph.hpp"

#include <cstdint>
#include <vector>

namespace aether::example {

class ImagePipeline {
public:
    ImagePipeline(std::size_t side, std::size_t band_rows, std::uint64_t seed);

    // Keep this instance at a stable address for the lifetime of the graph.
    TaskGraph graph();
    void reset();
    bool verified() const;
    std::uint64_t checksum() const noexcept { return checksum_; }
    std::size_t bands() const noexcept { return totals_.size(); }

private:
    void normalize(std::size_t first, std::size_t last);
    void blur(std::size_t first, std::size_t last);
    void reference();

    std::size_t side_, band_rows_;
    std::vector<std::uint16_t> input_, normalized_, output_, expected_;
    std::vector<std::uint64_t> totals_;
    std::uint64_t total_ = 0;
    std::uint64_t expected_total_ = 0;
    std::uint64_t checksum_ = 0;
};

}
