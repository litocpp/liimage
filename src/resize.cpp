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
        if (source == target) return { index, index + 1 };
        return clipped_window(center(index), 3.0 * scale, source);
    }

    auto footprint(Window output) const noexcept -> Window {
        return { taps(output.first).first, taps(output.end - 1).end };
    }

    auto affected_targets(size_t index) const noexcept -> Window {
        return clipped_window((double(index) + 0.5) / ratio - 0.5, 3.0, target);
    }

    auto weight(size_t index, double center) const noexcept -> double {
        return lanczos3((double(index) - center) / scale);
    }
};

using Weights = ::alloc::vec::Vec<double, SharedAllocator>;

auto reserve(Weights& values, usize count, usize& budget) -> ImageResult<empty> {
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
auto sample(slice<u8> pixels, usize offset) noexcept -> unsigned {
    if constexpr (SampleBytes == 1) return pixels[offset].to_primitive();
    return (unsigned(pixels[offset].to_primitive()) << 8) |
           unsigned(pixels[offset + usize(1)].to_primitive());
}

template<size_t SampleBytes>
void store(mut_ref<u8[]> pixels, usize offset, unsigned value) noexcept {
    if constexpr (SampleBytes == 2) pixels[offset++] = u8(value >> 8);
    pixels[offset] = u8(value & 255);
}
struct ResampleRows {
    licolor::PixelBuffer       source_row;
    Axis                       horizontal, vertical;
    Window                     output_x;
    size_t                     source_x, end_target;
    size_t                     channels, sample_bytes, row_samples, slots;
    unsigned                   maximum;
    bool                       has_alpha;
    usize                      bytes {};
    Weights                    horizontal_weights;
    Weights                    rows;
    array<double, window_rows> totals {};
    size_t                     next_source, next_target;

    ResampleRows(licolor::PixelBuffer   source_row,
                 Axis                   horizontal,
                 Axis                   vertical,
                 Window                 output_x,
                 Window                 output_y,
                 size_t                 source_x,
                 licolor::PixelLayout   layout,
                 const SharedAllocator& working)
        : source_row(rstd::move(source_row)),
          horizontal(horizontal),
          vertical(vertical),
          output_x(output_x),
          source_x(source_x),
          end_target(output_y.end),
          channels(layout.channels.to_primitive()),
          sample_bytes(layout.bytes_per_sample.to_primitive()),
          row_samples(0),
          slots(vertical.source == vertical.target
                    ? 0
                    : rstd::min(window_rows,
                                vertical.source > vertical.target ? output_y.end - output_y.first
                                                                  : vertical.source)),
          maximum(sample_bytes == 1 ? 255 : 65535),
          has_alpha(layout.has_alpha),
          horizontal_weights(working.clone()),
          rows(working.clone()),
          next_source(vertical.taps(output_y.first).first),
          next_target(output_y.first) {}

    static auto make(ImageInfo              input,
                     ImageInfo              output,
                     Rect                   area,
                     usize                  budget,
                     const SharedAllocator& working,
                     bool                   interlaced = false) -> ImageResult<ResampleRows> {
        const auto   layout = licolor::pixel_layout(input.pixel_format);
        const Axis   horizontal(input.width, output.width), vertical(input.height, output.height);
        const Window columns { area.x.to_primitive(), (area.x + area.width).to_primitive() };
        const Window rows { area.y.to_primitive(), (area.y + area.height).to_primitive() };
        const auto   footprint = horizontal.footprint(columns);
        auto         row       = raster(
            u32(footprint.end - footprint.first), u32(1), input.pixel_format, budget, working);
        if (row.is_err()) return Err(row.unwrap_err());
        ResampleRows filter(
            row.unwrap(), horizontal, vertical, columns, rows, footprint.first, layout, working);
        // Interlaced passes contribute to every target row before any row is complete.
        if (interlaced) filter.slots = rows.end - rows.first;
        auto allocated = filter.allocate(budget);
        if (allocated.is_err()) return Err(allocated.unwrap_err());
        return Ok(rstd::move(filter));
    }

    auto allocate(usize budget) -> ImageResult<empty> {
        const auto limit = budget;
        budget -= source_row.bytes().len();
        const auto samples = usize(output_x.end - output_x.first).checked_mul(usize(channels));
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
            for (auto x = output_x.first; x < output_x.end; ++x) {
                auto window = horizontal.taps(x);
                auto needed = usize(window.end - window.first);
                if (needed > maximum_weights - weights) return Err(Error::LimitExceeded());
                weights += needed;
            }
            allocated = reserve(horizontal_weights, weights, budget);
            if (allocated.is_err()) return allocated;
            for (auto x = output_x.first; x < output_x.end; ++x) {
                const auto window = horizontal.taps(x);
                const auto center = horizontal.center(x);
                const auto begin  = horizontal_weights.len();
                double     total  = 0.0;
                for (auto i = window.first; i < window.end; ++i) {
                    auto weight = horizontal.weight(i, center);
                    total += weight;
                    horizontal_weights.push(rstd::move(weight));
                }
                for (auto j = begin; j < horizontal_weights.len(); ++j)
                    horizontal_weights[j] /= total;
            }
        }
        bytes = limit - budget;
        return Ok(empty {});
    }

    template<size_t SampleBytes, bool Sparse = false>
    void
    horizontal_filter(mut_ref<double[]> output, size_t first = 0, size_t step = 1) const noexcept {
        const auto pixels      = source_row.bytes();
        const auto coefficient = horizontal_weights.as_slice();
        const auto pixel_size  = SampleBytes * channels;
        const auto colors      = has_alpha ? channels - 1 : channels;
        const auto inverse_max = 1.0 / double(maximum);
        usize      weight_index {}, output_index {};
        for (auto x = output_x.first; x < output_x.end; ++x) {
            const auto       window = horizontal.taps(x);
            array<double, 4> sums {};
            auto             start = window.first;
            if constexpr (Sparse) start += (first + step - start % step) % step;
            auto pixel = (Sparse ? (start - first) / step : start - source_x) * pixel_size;
            for (auto i = start; i < window.end; i += step, pixel += pixel_size) {
                const auto weight       = horizontal.source == horizontal.target
                                              ? 1.0
                                              : coefficient[weight_index + usize(i - window.first)];
                double     color_weight = weight;
                if (has_alpha) {
                    const auto alpha =
                        sample<SampleBytes>(pixels, usize(pixel + colors * SampleBytes));
                    sums[usize(colors)] += alpha * weight;
                    color_weight *= alpha * inverse_max;
                }
                for (size_t c = 0; c < colors; ++c)
                    sums[usize(c)] +=
                        sample<SampleBytes>(pixels, usize(pixel + c * SampleBytes)) * color_weight;
            }
            weight_index += usize(window.end - window.first);
            for (size_t c = 0; c < channels; ++c) output[output_index++] = sums[usize(c)];
        }
    }

    auto load_source(Region& input, size_t index) -> ImageResult<empty> {
        auto ready = input.prepare_to(
            { u32(source_x), u32(next_source), source_row.width(), u32(1) }, source_row.view_mut());
        if (ready.is_err()) return ready;
        auto row = rows.deref_mut().subslice(usize(index * row_samples), usize(row_samples));
        if (sample_bytes == 1)
            horizontal_filter<1>(row);
        else
            horizontal_filter<2>(row);
        ++next_source;
        return Ok(empty {});
    }

    void accumulate(size_t y, bool partial = false) {
        const auto targets =
            vertical.source == vertical.target ? Window { y, y + 1 } : vertical.affected_targets(y);
        const auto end     = rstd::min(targets.end, end_target);
        const auto scratch = slots * row_samples;
        auto       samples = rows.deref_mut();
        for (auto i = rstd::cmp::max(targets.first, next_target); i < end; ++i) {
            const auto weight = vertical.weight(y, vertical.center(i));
            const auto index  = i % slots;
            const auto sum    = index * row_samples;
            if (! partial) totals[usize(index)] += weight;
            for (size_t j = 0; j < row_samples; ++j)
                samples[usize(sum + j)] += weight * samples[usize(scratch + j)];
        }
    }

    auto shrink(Region& input, mut_ref<u8[]> output) -> ImageResult<empty> {
        const auto window = vertical.taps(next_target);
        while (next_source < window.end) {
            const auto y     = next_source;
            auto       ready = load_source(input, slots);
            if (ready.is_err()) return ready;
            // Each input row intersects at most seven consecutive output rows.
            accumulate(y);
        }

        const auto index = next_target % slots;
        auto result = rows.deref_mut().subslice(usize(index * row_samples), usize(row_samples));
        if (! output.is_empty()) render(result.as_ref(), totals[usize(index)], output);
        for (usize i {}; i < result.len(); ++i) result[i] = 0.0;
        totals[usize(index)] = 0.0;
        return Ok(empty {});
    }

    auto enlarge(Region& input, mut_ref<u8[]> output) -> ImageResult<empty> {
        const auto window = vertical.taps(next_target);
        while (next_source < window.end) {
            auto ready = load_source(input, next_source % slots);
            if (ready.is_err()) return ready;
        }

        if (output.is_empty()) return Ok(empty {});
        const auto result  = slots * row_samples;
        const auto center  = vertical.center(next_target);
        double     total   = 0.0;
        auto       samples = rows.deref_mut();
        for (size_t i = 0; i < row_samples; ++i) samples[usize(result + i)] = 0.0;
        for (auto y = window.first; y < window.end; ++y) {
            const auto weight = vertical.weight(y, center);
            const auto row    = (y % slots) * row_samples;
            total += weight;
            for (size_t j = 0; j < row_samples; ++j)
                samples[usize(result + j)] += weight * samples[usize(row + j)];
        }
        render(samples.as_ref().subslice(usize(result), usize(row_samples)), total, output);
        return Ok(empty {});
    }

    template<size_t SampleBytes>
    void render_samples(slice<double> row, double total, mut_ref<u8[]> output) const noexcept {
        const auto colors        = has_alpha ? channels - 1 : channels;
        const auto normalization = 1.0 / total;
        size_t     sample_offset = 0;
        size_t     output_offset = 0;
        for (auto x = output_x.first; x < output_x.end; ++x) {
            double color_scale = normalization;
            if (has_alpha) {
                const auto unnormalized = row[usize(sample_offset + colors)];
                const auto alpha        = quantize(unnormalized * normalization, maximum);
                color_scale             = alpha == 0 ? 0.0 : double(maximum) / unnormalized;
                store<SampleBytes>(output, usize(output_offset + SampleBytes * colors), alpha);
            }
            for (size_t c = 0; c < colors; ++c)
                store<SampleBytes>(output,
                                   usize(output_offset + SampleBytes * c),
                                   quantize(row[usize(sample_offset + c)] * color_scale, maximum));
            sample_offset += channels;
            output_offset += SampleBytes * channels;
        }
    }

    void render(slice<double> row, double total, mut_ref<u8[]> output) const noexcept {
        if (sample_bytes == 1)
            render_samples<1>(row, total, output);
        else
            render_samples<2>(row, total, output);
    }

    auto read_row(Region& input, mut_ref<u8[]> output) -> ImageResult<empty> {
        if (next_target == end_target) return Err(Error::InvalidState());
        if (vertical.source == vertical.target) {
            auto ready = load_source(input, slots);
            if (ready.is_err()) return ready;
            if (! output.is_empty())
                render(rows.as_slice().subslice(usize(slots * row_samples), usize(row_samples)),
                       1.0,
                       output);
        } else {
            auto ready =
                vertical.target < vertical.source ? shrink(input, output) : enlarge(input, output);
            if (ready.is_err()) return ready;
        }
        ++next_target;
        return Ok(empty {});
    }

    auto prepare(Region& input, u32 y, licolor::PixelViewMut destination) -> ImageResult<empty> {
        while (next_target < y.to_primitive()) {
            auto skipped = read_row(input, {});
            if (skipped.is_err()) return skipped;
        }
        for (u32 i {}; i < destination.height; ++i) {
            auto output = destination.row(i);
            if (output.is_err()) return Err(Error::InvalidPixels());
            auto ready = read_row(input, output.unwrap());
            if (ready.is_err()) return ready;
        }
        return Ok(empty {});
    }
};

struct ForwardResize : ProducerDefaults {
    Region       input;
    ImageInfo    output;
    ResampleRows filter;

    ForwardResize(Region input, ImageInfo output, ResampleRows filter)
        : input(rstd::move(input)), output(output), filter(rstd::move(filter)) {}

    auto status() const -> ProducerStatus {
        return { .image        = output,
                 .first_row    = u32(filter.next_target),
                 .resize_bytes = filter.bytes };
    }

    auto prepare(Rect rect, licolor::PixelViewMut destination) -> ImageResult<empty> {
        if (rect.x != u32() || rect.width != output.width) return Err(Error::UnsupportedAccess());
        return filter.prepare(input, rect.y, destination);
    }

    auto reserve_working_bytes(usize bytes) -> ImageResult<empty> {
        return PipelineAccess::reserve_working_bytes(input, bytes);
    }

    auto finish() -> ImageResult<empty> { return input.finish(); }
};

struct LocalResize : ProducerDefaults {
    Region          input;
    ImageInfo       output;
    usize           budget;
    SharedAllocator working;

    LocalResize(Region input, ImageInfo output, usize budget, SharedAllocator working)
        : input(rstd::move(input)), output(output), budget(budget), working(rstd::move(working)) {}

    auto status() const -> ProducerStatus {
        auto image   = output;
        image.access = input.info().access;
        return { .image = image };
    }

    auto prepare(Rect rect, licolor::PixelViewMut destination) -> ImageResult<empty> {
        auto filter = ResampleRows::make(input.info(), output, rect, budget, working);
        if (filter.is_err()) return Err(filter.unwrap_err());
        return filter.unwrap().prepare(input, rect.y, destination);
    }

    auto finish() -> ImageResult<empty> { return input.finish(); }
};
} // namespace

#if LITO_FEAT_PNG
auto resize_passes(lipng::StreamDecoder   decoder,
                   ImageInfo              output,
                   Limits                 limits,
                   const SharedAllocator& working,
                   const SharedAllocator& pixels) -> ImageResult<licolor::PixelBuffer> {
    auto input      = output;
    input.width     = decoder.info().width;
    input.height    = decoder.info().height;
    const auto size = raster_bytes(output.width, output.height, output.pixel_format);
    if (size.is_none() || *size > rstd::min(limits.max_working_bytes, limits.max_raster_bytes))
        return Err(Error::LimitExceeded());
    auto made = ResampleRows::make(input,
                                   output,
                                   { u32(), u32(), output.width, output.height },
                                   limits.max_working_bytes - *size,
                                   working,
                                   true);
    if (made.is_err()) return Err(made.unwrap_err());
    auto filter   = made.unwrap();
    auto reserved = decoder.reserve_working_bytes(filter.bytes + *size);
    if (reserved.is_err()) return Err(Error::Png(reserved.unwrap_err()));
    for (;;) {
        auto read = decoder.read_pass_row(filter.source_row.view_mut().bytes);
        if (read.is_err()) return Err(Error::Png(read.unwrap_err()));
        auto pass = read.unwrap();
        if (pass.is_none()) break;
        auto       row = filter.rows.deref_mut().subslice(usize(filter.slots * filter.row_samples),
                                                          usize(filter.row_samples));
        const auto x = pass->x.to_primitive(), step = pass->step.to_primitive();
        if (filter.sample_bytes == 1)
            filter.horizontal_filter<1, true>(row, x, step);
        else
            filter.horizontal_filter<2, true>(row, x, step);
        filter.accumulate(pass->y.to_primitive(), true);
    }
    auto finished = decoder.finish();
    if (finished.is_err()) return Err(Error::Png(finished.unwrap_err()));
    auto result = raster(output.width, output.height, output.pixel_format, *size, pixels);
    if (result.is_err()) return result;
    for (size_t y = 0; y < filter.slots; ++y) {
        const auto taps  = filter.vertical.taps(y);
        double     total = 0.0;
        for (auto i = taps.first; i < taps.end; ++i)
            total += filter.vertical.weight(i, filter.vertical.center(y));
        auto row = result->view_mut().row(u32(y));
        if (row.is_err()) return Err(pixel_error(row.unwrap_err()));
        filter.render(filter.rows.as_slice().subslice(usize(y * filter.row_samples),
                                                      usize(filter.row_samples)),
                      total,
                      row.unwrap());
    }
    return result;
}
#endif

auto make_resize(Region input, u32 width, u32 height, Limits limits, const SharedAllocator& working)
    -> ImageResult<Producer> {
    const auto info   = input.info();
    const auto layout = licolor::pixel_layout(info.pixel_format);
    if (layout.channels == usize() || layout.channels > usize(4) ||
        (layout.bytes_per_sample != usize(1) && layout.bytes_per_sample != usize(2)))
        return Err(Error::UnsupportedPixels());
    auto output       = info;
    output.width      = width;
    output.height     = height;
    const auto budget = limits.max_working_bytes;
    if (info.access == Access::Random || info.access == Access::Materialize)
        return make_producer<LocalResize>(
            working, rstd::move(input), output, budget, working.clone());

    output.access = Access::ForwardRows;
    auto filter =
        ResampleRows::make(info, output, { u32(), u32(), width, height }, budget, working);
    if (filter.is_err()) return Err(filter.unwrap_err());
    if (limits.account_fixed_working_bytes) {
        auto reserved = PipelineAccess::reserve_working_bytes(input, filter->bytes);
        if (reserved.is_err()) return Err(reserved.unwrap_err());
    }
    return make_producer<ForwardResize>(working, rstd::move(input), output, filter.unwrap());
}
} // namespace liimage
