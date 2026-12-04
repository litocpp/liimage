module liimage;

using namespace rstd::prelude;

namespace liimage
{
namespace
{
constexpr size_t window_rows = 7;

struct Window {
    size_t first, end;
};

auto clipped_window(double center, double radius, size_t length) noexcept -> Window {
    const auto first = __builtin_ceil(center - radius);
    const auto end   = __builtin_floor(center + radius) + 1.0;
    return { size_t(rstd::cmp::max(first, 0.0)), size_t(rstd::min(end, double(length))) };
}

auto lanczos3(double distance) noexcept -> double {
    constexpr double pi = 3.14159265358979323846;
    distance            = __builtin_fabs(distance);
    if (distance == 0.0) return 1.0;
    if (distance >= 3.0) return 0.0;
    const auto radians = pi * distance;
    return (__builtin_sin(radians) * __builtin_sin(radians / 3.0)) / (radians * radians / 3.0);
}

struct Axis {
    size_t source, target;
    double ratio, scale;

    Axis(u32 source, u32 target) noexcept
        : source(source.to_primitive()),
          target(target.to_primitive()),
          ratio(double(this->source) / double(this->target)),
          scale(rstd::cmp::max(ratio, 1.0)) {}

    auto center(size_t index) const noexcept -> double {
        return (double(index) + 0.5) * ratio - 0.5;
    }

    auto taps(size_t index) const noexcept -> Window {
        return clipped_window(center(index), 3.0 * scale, source);
    }

    auto affected_targets(size_t index) const noexcept -> Window {
        return clipped_window((double(index) + 0.5) / ratio - 0.5, 3.0, target);
    }

    auto weight(size_t index, double center) const noexcept -> double {
        return lanczos3((double(index) - center) / scale);
    }
};

auto reserve(Vec<double>& values, usize count, usize& budget) -> ImageResult<empty> {
    const auto bytes = count.checked_mul(usize(sizeof(double)));
    if (bytes.is_none() || *bytes > budget) return Err(Error::LimitExceeded());
    auto result = values.try_reserve_exact(count);
    if (result.is_err()) {
        if (result.unwrap_err() == ::alloc::collections::TryReserveError::CapacityOverflow)
            return Err(Error::LimitExceeded());
        return Err(Error::Allocation());
    }
    budget -= *bytes;
    return Ok(empty {});
}

auto quantize(double value, unsigned maximum) noexcept -> unsigned {
    if (value <= 0.0) return 0;
    if (value >= double(maximum)) return maximum;
    return unsigned(value + 0.5);
}

template<size_t SampleBytes>
auto sample(const byte* p) noexcept -> unsigned {
    if constexpr (SampleBytes == 1) return unsigned(p[0]);
    return (unsigned(p[0]) << 8) | unsigned(p[1]);
}

template<size_t SampleBytes>
void store(byte* p, unsigned value) noexcept {
    if constexpr (SampleBytes == 2) *p++ = byte(value >> 8);
    *p = byte(value & 255);
}
} // namespace

struct Resizer::State {
    Region               input;
    licolor::PixelBuffer source_row;
    Axis                 horizontal, vertical;
    size_t               channels, sample_bytes, row_samples, slots;
    unsigned             maximum;
    bool                 has_alpha;
    usize                bytes {};
    Vec<double>          horizontal_weights;
    Vec<double>          rows;
    double               totals[window_rows] {};
    size_t               next_source {}, next_target {};

    State(Region               input,
          licolor::PixelBuffer source_row,
          licolor::PixelLayout layout,
          u32                  width,
          u32                  height)
        : input(rstd::move(input)),
          source_row(rstd::move(source_row)),
          horizontal(this->source_row.width(), width),
          vertical(this->input.info().height, height),
          channels(layout.channels.to_primitive()),
          sample_bytes(layout.bytes_per_sample.to_primitive()),
          row_samples(0),
          slots(vertical.source == vertical.target
                    ? 0
                    : rstd::min(window_rows, rstd::min(vertical.source, vertical.target))),
          maximum(sample_bytes == 1 ? 255 : 65535),
          has_alpha(layout.has_alpha) {}

    auto allocate(usize budget) -> ImageResult<empty> {
        const auto limit = budget;
        budget -= source_row.bytes().len();
        const auto samples = usize(horizontal.target).checked_mul(usize(channels));
        if (samples.is_none()) return Err(Error::LimitExceeded());
        row_samples      = samples->to_primitive();
        const auto count = samples->checked_mul(usize(1 + slots));
        if (count.is_none()) return Err(Error::LimitExceeded());
        auto allocated = reserve(rows, *count, budget);
        if (allocated.is_err()) return allocated;
        rows.resize(*count, 0.0);

        if (horizontal.source != horizontal.target) {
            usize      weights {};
            const auto maximum_weights = budget / usize(sizeof(double));
            for (size_t x = 0; x < horizontal.target; ++x) {
                auto window = horizontal.taps(x);
                auto needed = usize(window.end - window.first);
                if (needed > maximum_weights - weights) return Err(Error::LimitExceeded());
                weights += needed;
            }
            allocated = reserve(horizontal_weights, weights, budget);
            if (allocated.is_err()) return allocated;
            for (size_t x = 0; x < horizontal.target; ++x) {
                const auto window = horizontal.taps(x);
                const auto center = horizontal.center(x);
                const auto begin  = horizontal_weights.len();
                double     total  = 0.0;
                for (auto i = window.first; i < window.end; ++i) {
                    auto weight = horizontal.weight(i, center);
                    total += weight;
                    horizontal_weights.push(rstd::move(weight));
                }
                auto* coefficients = horizontal_weights.data();
                for (auto j = begin.to_primitive(); j < horizontal_weights.len().to_primitive();
                     ++j)
                    coefficients[j] /= total;
            }
        }
        bytes = limit - budget;
        return Ok(empty {});
    }

    template<size_t SampleBytes>
    void horizontal_filter(double* output) const noexcept {
        const auto* pixels      = source_row.bytes().as_raw_ptr();
        const auto* coefficient = horizontal_weights.data();
        const auto  pixel_size  = SampleBytes * channels;
        const auto  colors      = has_alpha ? channels - 1 : channels;
        const auto  inverse_max = 1.0 / double(maximum);
        for (size_t x = 0; x < horizontal.target; ++x) {
            const auto window =
                horizontal.source == horizontal.target ? Window { x, x + 1 } : horizontal.taps(x);
            double sums[4] {};
            for (auto i = window.first; i < window.end; ++i) {
                const auto  weight = horizontal.source == horizontal.target ? 1.0 : *coefficient++;
                const auto* pixel  = pixels + i * pixel_size;
                double      color_weight = weight;
                if (has_alpha) {
                    const auto alpha = sample<SampleBytes>(pixel + colors * SampleBytes);
                    sums[colors] += alpha * weight;
                    color_weight *= alpha * inverse_max;
                }
                for (size_t c = 0; c < colors; ++c)
                    sums[c] += sample<SampleBytes>(pixel + c * SampleBytes) * color_weight;
            }
            for (size_t c = 0; c < channels; ++c) *output++ = sums[c];
        }
    }

    auto load_source(double* row) -> ImageResult<empty> {
        auto ready = input.prepare_to({ u32(), u32(next_source), source_row.width(), u32(1) },
                                      source_row.view_mut());
        if (ready.is_err()) return ready;
        if (sample_bytes == 1)
            horizontal_filter<1>(row);
        else
            horizontal_filter<2>(row);
        ++next_source;
        return Ok(empty {});
    }

    auto scratch() noexcept -> double* { return rows.data() + slots * row_samples; }

    auto slot(size_t index) noexcept -> double* { return rows.data() + index * row_samples; }

    auto shrink(byte* output) -> ImageResult<empty> {
        const auto window = vertical.taps(next_target);
        auto*      row    = scratch();
        while (next_source < window.end) {
            const auto y       = next_source;
            const auto targets = vertical.affected_targets(y);
            auto       ready   = load_source(row);
            if (ready.is_err()) return ready;
            // Each input row intersects at most seven consecutive output rows.
            for (auto i = rstd::cmp::max(targets.first, next_target); i < targets.end; ++i) {
                const auto weight = vertical.weight(y, vertical.center(i));
                const auto index  = i % slots;
                auto*      sum    = slot(index);
                totals[index] += weight;
                for (size_t j = 0; j < row_samples; ++j) sum[j] += weight * row[j];
            }
        }

        const auto index  = next_target % slots;
        auto*      result = slot(index);
        render(result, totals[index], output);
        for (size_t i = 0; i < row_samples; ++i) result[i] = 0.0;
        totals[index] = 0.0;
        return Ok(empty {});
    }

    auto enlarge(byte* output) -> ImageResult<empty> {
        const auto window = vertical.taps(next_target);
        while (next_source < window.end) {
            auto ready = load_source(slot(next_source % slots));
            if (ready.is_err()) return ready;
        }

        auto*      result = scratch();
        const auto center = vertical.center(next_target);
        double     total  = 0.0;
        for (size_t i = 0; i < row_samples; ++i) result[i] = 0.0;
        for (auto y = window.first; y < window.end; ++y) {
            const auto  weight = vertical.weight(y, center);
            const auto* row    = slot(y % slots);
            total += weight;
            for (size_t j = 0; j < row_samples; ++j) result[j] += weight * row[j];
        }
        render(result, total, output);
        return Ok(empty {});
    }

    template<size_t SampleBytes>
    void render_samples(const double* row, double total, byte* output) const noexcept {
        const auto colors        = has_alpha ? channels - 1 : channels;
        const auto normalization = 1.0 / total;
        for (size_t x = 0; x < horizontal.target; ++x) {
            double color_scale = normalization;
            if (has_alpha) {
                const auto alpha = quantize(row[colors] * normalization, maximum);
                color_scale      = alpha == 0 ? 0.0 : double(maximum) / row[colors];
                store<SampleBytes>(output + SampleBytes * colors, alpha);
            }
            for (size_t c = 0; c < colors; ++c)
                store<SampleBytes>(output + SampleBytes * c,
                                   quantize(row[c] * color_scale, maximum));
            row += channels;
            output += SampleBytes * channels;
        }
    }

    void render(const double* row, double total, byte* output) const noexcept {
        if (sample_bytes == 1)
            render_samples<1>(row, total, output);
        else
            render_samples<2>(row, total, output);
    }

    auto read_row(mut_ref<u8[]> destination) -> ImageResult<empty> {
        if (next_target == vertical.target) return Err(Error::InvalidState());
        if (destination.len() != usize(row_samples * sample_bytes))
            return Err(Error::InvalidPixels());
        auto* output = destination.as_raw_ptr();
        if (vertical.source == vertical.target) {
            auto ready = load_source(scratch());
            if (ready.is_err()) return ready;
            render(scratch(), 1.0, output);
        } else {
            auto ready = vertical.target < vertical.source ? shrink(output) : enlarge(output);
            if (ready.is_err()) return ready;
        }
        ++next_target;
        return Ok(empty {});
    }
};

Resizer::Resizer(Resizer&& other) noexcept: state_(rstd::exchange(other.state_, nullptr)) {
}

auto Resizer::operator=(Resizer&& other) noexcept -> Resizer& {
    if (this != &other) {
        destroy();
        state_ = rstd::exchange(other.state_, nullptr);
    }
    return *this;
}

void Resizer::destroy() noexcept {
    if (state_) {
        auto storage = Box<State>::from_raw(rstd::mut_ptr<State>::from_raw_parts(state_));
    }
}

Resizer::~Resizer() {
    destroy();
}

auto Resizer::make(Region input, u32 width, u32 height, usize budget) -> ImageResult<Resizer> {
    const auto info   = input.info();
    const auto layout = licolor::pixel_layout(info.pixel_format);
    if (layout.channels == usize() || layout.channels > usize(4) ||
        (layout.bytes_per_sample != usize(1) && layout.bytes_per_sample != usize(2)))
        return Err(Error::UnsupportedPixels());
    auto row = raster(info.width, u32(1), info.pixel_format, budget);
    if (row.is_err()) return Err(row.unwrap_err());
    auto state = Box<State>::try_make(rstd::move(input), row.unwrap(), layout, width, height);
    if (state.is_err()) return Err(Error::Allocation());
    auto storage   = state.unwrap();
    auto allocated = storage->allocate(budget);
    if (allocated.is_err()) return Err(allocated.unwrap_err());
    return Ok(Resizer(rstd::move(storage).into_raw().as_raw_ptr()));
}

auto Resizer::read_row(mut_ref<u8[]> destination) -> ImageResult<empty> {
    return state_->read_row(destination);
}

auto Resizer::finish() -> ImageResult<empty> {
    return state_->input.finish();
}

auto Resizer::buffer_bytes() const noexcept -> usize {
    return state_->bytes;
}
} // namespace liimage
