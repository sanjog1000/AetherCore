#include "image_pipeline.hpp"

#include <algorithm>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <utility>

namespace aether::example {
namespace {

constexpr auto unset_pixel = std::numeric_limits<std::uint16_t>::max();

std::size_t checked_side(std::size_t side, std::size_t rows) {
    if (side < 8 || side > 4096 || rows == 0 || rows > side || rows < (side + 511) / 512) {
        throw std::invalid_argument("image needs side 8 to 4096, 1 to 512 bands, and rows no greater than side");
    }
    return side;
}

}

ImagePipeline::ImagePipeline(std::size_t side, std::size_t band_rows, std::uint64_t seed)
    : side_(checked_side(side, band_rows)), band_rows_(band_rows), input_(side_ * side_),
      normalized_(input_.size()), output_(input_.size()), expected_(input_.size()),
      totals_((side_ + band_rows_ - 1) / band_rows_) {
    for (auto& pixel : input_) {
        seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
        pixel = static_cast<std::uint16_t>(seed >> 48);
    }
    reference();
}

void ImagePipeline::normalize(std::size_t first, std::size_t last) {
    for (auto i = first * side_; i < last * side_; ++i) {
        const auto pixel = input_[i];
        normalized_[i] = static_cast<std::uint16_t>(pixel < 1024 ? 0 : (pixel - 1024) >> 4);
    }
}

void ImagePipeline::blur(std::size_t first, std::size_t last) {
    const auto edge = static_cast<int>(side_ - 1);
    for (auto y = static_cast<int>(first); y < static_cast<int>(last); ++y) {
        for (int x = 0; x <= edge; ++x) {
            unsigned sum = 0;
            for (int dy = -1; dy <= 1; ++dy) {
                const auto row = std::clamp(y + dy, 0, edge) * side_;
                for (int dx = -1; dx <= 1; ++dx) {
                    sum += normalized_[row + std::clamp(x + dx, 0, edge)];
                }
            }
            output_[y * side_ + x] = static_cast<std::uint16_t>(sum / 9);
        }
    }
}

void ImagePipeline::reference() {
    // Use a separable filter over the entire image so band boundaries and halo
    // dependencies are checked independently of the parallel implementation.
    std::vector<unsigned> horizontal(input_.size());
    const auto value = [&](std::size_t i) { return (std::max(1024, static_cast<int>(input_[i])) - 1024) / 16; };
    for (std::size_t y = 0; y < side_; ++y) {
        const auto row = y * side_;
        for (std::size_t x = 0; x < side_; ++x) {
            horizontal[row + x] = value(row + (x == 0 ? 0 : x - 1)) + value(row + x) +
                                  value(row + std::min(x + 1, side_ - 1));
        }
    }
    checksum_ = 0xcbf29ce484222325ULL;
    for (std::size_t y = 0; y < side_; ++y) {
        const auto above = (y == 0 ? 0 : y - 1) * side_;
        const auto below = std::min(y + 1, side_ - 1) * side_;
        for (std::size_t x = 0; x < side_; ++x) {
            auto& pixel = expected_[y * side_ + x];
            pixel = static_cast<std::uint16_t>((horizontal[above + x] + horizontal[y * side_ + x] +
                                               horizontal[below + x]) / 9);
            expected_total_ += pixel;
            checksum_ = (checksum_ ^ pixel) * 0x100000001b3ULL;
        }
    }
}

TaskGraph ImagePipeline::graph() {
    TaskGraphBuilder builder;
    std::vector<TaskId> producers, reductions;
    const auto region = [](std::size_t band, RegionId plane) { return 4 * band + plane; };
    const unsigned work = band_rows_ * side_ >= 65536 ? 8 : 2;
    for (std::size_t band = 0; band < bands(); ++band) {
        const auto first = band * band_rows_;
        const auto last = std::min(first + band_rows_, side_);
        const auto task = builder.add_task([this, first, last] { normalize(first, last); });
        builder.declare_region(task, {region(band, 1), RegionAccess::read});
        builder.declare_region(task, {region(band, 2), RegionAccess::write});
        builder.set_task_cost(task, {work, TaskPressure::memory});
        producers.push_back(task);
    }
    for (std::size_t band = 0; band < bands(); ++band) {
        const auto first = band * band_rows_;
        const auto last = std::min(first + band_rows_, side_);
        const auto filter = builder.add_task([this, first, last] { blur(first, last); });
        const auto first_neighbor = band == 0 ? 0 : band - 1;
        for (auto neighbor = first_neighbor; neighbor <= std::min(band + 1, bands() - 1); ++neighbor) {
            builder.add_dependency(producers[neighbor], filter);
            builder.declare_region(filter, {region(neighbor, 2), RegionAccess::read});
        }
        builder.declare_region(filter, {region(band, 3), RegionAccess::write});
        builder.set_task_cost(filter, {work, TaskPressure::compute});

        const auto reduce = builder.add_task([this, band, first, last] {
            totals_[band] = std::accumulate(output_.data() + first * side_,
                                            output_.data() + last * side_, std::uint64_t{0});
        });
        builder.add_dependency(filter, reduce);
        builder.declare_region(reduce, {region(band, 3), RegionAccess::read});
        builder.declare_region(reduce, {region(band, 4), RegionAccess::write});
        builder.set_task_cost(reduce, {work, TaskPressure::memory});
        reductions.push_back(reduce);
    }
    const auto join = builder.add_task([this] {
        total_ = std::accumulate(totals_.begin(), totals_.end(), std::uint64_t{0});
    });
    for (const auto& reduce : reductions) {
        builder.add_dependency(reduce, join);
    }
    return std::move(builder).build();
}

void ImagePipeline::reset() {
    std::fill(normalized_.begin(), normalized_.end(), unset_pixel);
    std::fill(output_.begin(), output_.end(), unset_pixel);
    std::fill(totals_.begin(), totals_.end(), 0);
    total_ = 0;
}

bool ImagePipeline::verified() const {
    return output_ == expected_ && total_ == expected_total_;
}

}
