module;
#include <rstd/enum.hpp>
module liimage;

using namespace rstd::prelude;

namespace liimage
{
namespace
{
auto valid_rect(Rect rect, u32 width, u32 height) noexcept -> bool {
    return rect.width != u32() && rect.height != u32() && rect.x <= width && rect.y <= height &&
           rect.width <= width - rect.x && rect.height <= height - rect.y;
}

struct TileSpan {
    u32 start, length;
};

auto narrow(u64 value) noexcept -> u32 {
    return u32(static_cast<rstd::uint32_t>(value.to_primitive()));
}

auto tile_span(u32 phase, u32 length, u32 size, u32 index) noexcept -> Option<TileSpan> {
    const auto offset = u64(phase.to_primitive());
    const auto end    = offset + u64(length.to_primitive());
    const auto step   = u64(size.to_primitive());
    const auto tile   = u64(index.to_primitive()) * step;
    if (tile >= end) return None();
    const auto start = rstd::cmp::max(tile, offset);
    return Some(TileSpan { narrow(start - offset), narrow(rstd::min(tile + step, end) - start) });
}

auto rounded_dimension(u64 numerator, u64 denominator) noexcept -> u32 {
    const auto rounded = (numerator + denominator / u64(2)) / denominator;
    return narrow(rstd::cmp::max(rounded, u64(1)));
}

auto phase_at(u32 phase, u32 offset, u32 size) noexcept -> u32 {
    return narrow((u64(phase.to_primitive()) + u64(offset.to_primitive())) %
                  u64(size.to_primitive()));
}

template<typename CodecError>
auto codec_error_kind(const CodecError& error) noexcept -> ErrorKind {
    if (error.is_LimitExceeded()) return ErrorKind::Limit;
    if (error.is_Allocation()) return ErrorKind::Allocation;
    if (error.is_Io()) return ErrorKind::Io;
    if (error.is_InvalidData() || error.is_UnexpectedEof() || error.is_InvalidState())
        return ErrorKind::InvalidInput;
    if constexpr (requires { error.is_Unsupported(); })
        if (error.is_Unsupported()) return ErrorKind::Unsupported;
    if constexpr (requires { error.is_UnsupportedAnimation(); })
        if (error.is_UnsupportedAnimation()) return ErrorKind::Unsupported;
    if constexpr (requires { error.is_NotAnimated(); })
        if (error.is_NotAnimated()) return ErrorKind::Unsupported;
    if constexpr (requires { error.is_UnsupportedChunk(); })
        if (error.is_UnsupportedChunk() || error.is_UnsupportedInterlace())
            return ErrorKind::Unsupported;
    if constexpr (requires { error.is_Codec(); })
        if (error.is_Codec()) return codec_error_kind(error.as_Codec().cause);
    return ErrorKind::Decode;
}

} // namespace

auto Error::kind() const noexcept -> ErrorKind {
    RSTD_MATCH(*this) {
        RSTD_CASE(UnknownFormat) {
            return ErrorKind::Unsupported;
        }
        RSTD_CASE(UnsupportedFormat) {
            return ErrorKind::Unsupported;
        }
        RSTD_CASE(UnsupportedAccess) {
            return ErrorKind::Unsupported;
        }
        RSTD_CASE(UnsupportedPixels) {
            return ErrorKind::Unsupported;
        }
        RSTD_CASE(UnsupportedBmp) {
            return ErrorKind::Unsupported;
        }
        RSTD_CASE(InvalidState) {
            return ErrorKind::InvalidInput;
        }
        RSTD_CASE(InvalidRegion) {
            return ErrorKind::InvalidInput;
        }
        RSTD_CASE(InvalidPixels) {
            return ErrorKind::InvalidInput;
        }
        RSTD_CASE(InvalidBmp) {
            return ErrorKind::InvalidInput;
        }
        RSTD_CASE(LimitExceeded) {
            return ErrorKind::Limit;
        }
        RSTD_CASE(Allocation) {
            return ErrorKind::Allocation;
        }
        RSTD_CASE(Io) {
            return ErrorKind::Io;
        }
#if LITO_FEAT_PNG
        RSTD_CASE(Png, cause) {
            return codec_error_kind(cause);
        }
#endif
#if LITO_FEAT_JPEG
        RSTD_CASE(Jpeg, cause) {
            return codec_error_kind(cause);
        }
#endif
#if LITO_FEAT_LIBJXL
        RSTD_CASE(Jxl) {
            return ErrorKind::InvalidInput;
        }
#elif LITO_FEAT_JXL
        RSTD_CASE(Jxl, cause) {
            return codec_error_kind(cause);
        }
#endif
#if LITO_FEAT_WEBP
        RSTD_CASE(Webp, cause) {
            return codec_error_kind(cause);
        }
#endif
#if LITO_FEAT_GIF
        RSTD_CASE(Gif, cause) {
            return codec_error_kind(cause);
        }
#endif
    }
    return ErrorKind::Decode;
}

auto pixel_error(licolor::PixelError error) -> Error {
    if (error == licolor::PixelError::LimitExceeded) return Error::LimitExceeded();
    if (error == licolor::PixelError::Allocation) return Error::Allocation();
    return Error::InvalidPixels();
}

auto copy_rows(licolor::PixelView input, licolor::PixelViewMut output) -> ImageResult<empty> {
    for (u32 y {}; y < input.height; ++y) {
        auto from = input.row(y);
        if (from.is_err()) return Err(pixel_error(from.unwrap_err()));
        auto to = output.row(y);
        if (to.is_err()) return Err(pixel_error(to.unwrap_err()));
        if (to->len() != from->len()) return Err(Error::InvalidPixels());
        rstd::slice_::copy_from_slice(to.unwrap(), from.unwrap());
    }
    return Ok(empty {});
}

auto raster_bytes(u32 width, u32 height, licolor::PixelFormat format) -> Option<usize> {
    auto row = usize(width.to_primitive()).checked_mul(licolor::pixel_bytes(format));
    return row.and_then([&](usize stride) {
        return stride.checked_mul(usize(height.to_primitive()));
    });
}

auto raster(u32                    width,
            u32                    height,
            licolor::PixelFormat   format,
            usize                  limit,
            const SharedAllocator& allocator) -> ImageResult<licolor::PixelBuffer> {
    auto result = licolor::PixelBuffer::make(width, height, format, limit, allocator.clone());
    if (result.is_err()) return Err(pixel_error(result.unwrap_err()));
    return Ok(result.unwrap());
}

struct ImageState {
    Producer         producer;
    Limits           limits;
    DecodeAllocators allocators;

    ImageState(Producer source, Limits limits, DecodeAllocators allocators)
        : producer(rstd::move(source)), limits(limits), allocators(rstd::move(allocators)) {}
};

struct RegionState {
    Option<Producer> producer;
    ProducerStatus   last {};
    bool             failed = false;

    explicit RegionState(Producer source): producer(Some(rstd::move(source))) {}

    auto status() const noexcept -> ProducerStatus {
        return producer.is_some() ? (*producer)->status() : last;
    }

    void release() noexcept {
        last              = status();
        last.first_row    = last.image.height;
        last.resize_bytes = usize();
        last.tile_bytes   = usize();
        producer          = None();
    }
};

auto PipelineAccess::image(Producer producer, Limits limits, DecodeAllocators allocators)
    -> ImageResult<Image> {
    auto control = allocators.working.clone();
    auto state   = Image::Storage::try_make_in(
        rstd::move(control), rstd::move(producer), limits, rstd::move(allocators));
    if (state.is_err()) return Err(Error::Allocation());
    return Ok(Image(state.unwrap()));
}

auto PipelineAccess::region(Producer producer, const SharedAllocator& working)
    -> ImageResult<Region> {
    auto state = Region::Storage::try_make_in(working.clone(), rstd::move(producer));
    if (state.is_err()) return Err(Error::Allocation());
    return Ok(Region(state.unwrap()));
}

auto PipelineAccess::status(const Region& region) noexcept -> ProducerStatus {
    return region.state_.is_some() ? (*region.state_)->status() : ProducerStatus {};
}

auto PipelineAccess::reserve_working_bytes(Region& region, usize bytes) -> ImageResult<empty> {
    if (! region.state_ || ! (*region.state_)->producer) return Err(Error::InvalidState());
    return (*(*region.state_)->producer)->reserve_working_bytes(bytes);
}

namespace
{
struct MemoryProducer : ProducerDefaults {
    licolor::PixelBuffer pixels;
    Format               format;

    MemoryProducer(licolor::PixelBuffer pixels, Format format)
        : pixels(rstd::move(pixels)), format(format) {}

    auto status() const -> ProducerStatus {
        return { .image = { pixels.width(), pixels.height(), pixels.format(), format } };
    }

    auto prepare(Rect rect, licolor::PixelViewMut destination) -> ImageResult<empty> {
        auto area = pixels.view().subview(rect.x, rect.y, rect.width, rect.height);
        if (area.is_err()) return Err(pixel_error(area.unwrap_err()));
        return copy_rows(area.unwrap(), destination);
    }

    auto finish() -> ImageResult<empty> { return Ok(empty {}); }

    auto take_pixels(usize limit, const SharedAllocator&)
        -> ImageResult<Option<licolor::PixelBuffer>> {
        if (pixels.bytes().len() > limit) return Err(Error::LimitExceeded());
        return Ok(Option<licolor::PixelBuffer>(Some(rstd::move(pixels))));
    }
};

struct CropProducer : ProducerDefaults {
    Region input;
    Rect   area;

    CropProducer(Region input, Rect area): input(rstd::move(input)), area(area) {}

    auto status() const -> ProducerStatus {
        auto info         = PipelineAccess::status(input);
        info.image.width  = area.width;
        info.image.height = area.height;
        info.grid.x_phase = phase_at(info.grid.x_phase, area.x, info.grid.width);
        info.grid.y_phase = phase_at(info.grid.y_phase, area.y, info.grid.height);
        info.first_row =
            info.first_row > area.y ? rstd::min(info.first_row - area.y, area.height) : u32();
        return info;
    }

    auto prepare(Rect rect, licolor::PixelViewMut destination) -> ImageResult<empty> {
        rect.x += area.x;
        rect.y += area.y;
        return input.prepare_to(rect, destination);
    }

    auto finish() -> ImageResult<empty> { return input.finish(); }
};

struct CacheProducer : ProducerDefaults {
    TileCache cache;
    ImageInfo image;
    bool      implicit;

    CacheProducer(TileCache cache, ImageInfo image, bool implicit)
        : cache(rstd::move(cache)), image(image), implicit(implicit) {}

    auto status() const -> ProducerStatus {
        const auto options = cache.options();
        auto       info    = image;
        info.access        = cache.access();
        return { info,
                 { options.width, options.height },
                 cache.first_available_row(),
                 implicit ? cache.resize_bytes() : usize(),
                 cache.buffer_bytes() };
    }

    auto prepare(Rect rect, licolor::PixelViewMut destination) -> ImageResult<empty> {
        return cache.read(rect, destination);
    }

    auto finish() -> ImageResult<empty> { return cache.finish(); }
};

auto open_region(Option<Box<ImageState, SharedAllocator>>& state) -> ImageResult<Region> {
    auto storage = state.take().unwrap();
    return PipelineAccess::region(rstd::move(storage->producer), storage->allocators.working);
}
} // namespace

Image::Image(Storage state) noexcept: state_(Some(rstd::move(state))) {
}
Image::Image(Image&& other) noexcept: state_(other.state_.take()) {
}

auto Image::operator=(Image&& other) noexcept -> Image& {
    if (this != &other) state_ = other.state_.take();
    return *this;
}
Image::~Image() = default;

Region::Region(Storage state) noexcept: state_(Some(rstd::move(state))) {
}

Region::Region(Region&& other) noexcept: state_(other.state_.take()) {
}
auto Region::operator=(Region&& other) noexcept -> Region& {
    if (this != &other) state_ = other.state_.take();
    return *this;
}
Region::~Region() = default;

auto Image::open(slice<u8> bytes, Limits limits, DecodeAllocators allocators)
    -> ImageResult<Image> {
    if (bytes.len() > limits.max_input_bytes) return Err(Error::LimitExceeded());
#if LITO_FEAT_BMP
    if (matches_bmp_signature(bytes)) {
        auto source = rstd::io::SharedReadAt::try_make_in(allocators.working.clone(),
                                                          rstd::io::Cursor(bytes));
        if (source.is_err()) return Err(Error::Allocation());
        auto range =
            rstd::io::ReadRange::make(source.unwrap(), u64(), u64(bytes.len().to_primitive()));
        if (range.is_err()) return Err(Error::Io(range.unwrap_err()));
        return open(range.unwrap(), limits, rstd::move(allocators));
    }
#endif
    return open(rstd::io::Cursor(bytes), limits, rstd::move(allocators));
}

auto Image::open(rstd::io::ReadRange input, Limits limits, DecodeAllocators allocators)
    -> ImageResult<Image> {
    if (input.len() > u64(limits.max_input_bytes.to_primitive()))
        return Err(Error::LimitExceeded());
    auto reader = Box<dyn<rstd::io::Read>, SharedAllocator>::try_make_in(allocators.working.clone(),
                                                                         input.reader());
    if (reader.is_err()) return Err(Error::Allocation());
    auto source = open_source(reader.unwrap(), limits, allocators.working, Some(rstd::move(input)));
    if (source.is_err()) return Err(source.unwrap_err());
    return PipelineAccess::image(source.unwrap(), limits, rstd::move(allocators));
}

auto Image::open(Box<dyn<rstd::io::Read>, rstd::alloc::SharedAllocator> input,
                 Limits                                                 limits,
                 DecodeAllocators allocators) -> ImageResult<Image> {
    auto source = open_source(rstd::move(input), limits, allocators.working);
    if (source.is_err()) return Err(source.unwrap_err());
    return PipelineAccess::image(source.unwrap(), limits, rstd::move(allocators));
}

auto Image::from_pixels(licolor::PixelBuffer pixels, Limits limits) -> ImageResult<Image> {
    return PipelineAccess::image(rstd::move(pixels), Format::Memory, limits, {});
}

auto PipelineAccess::image(licolor::PixelBuffer pixels,
                           Format               format,
                           Limits               limits,
                           DecodeAllocators     allocators) -> ImageResult<Image> {
    auto valid = pixels.view().validate();
    if (valid.is_err()) return Err(pixel_error(valid.unwrap_err()));
    auto source = make_producer<MemoryProducer>(allocators.working, rstd::move(pixels), format);
    if (source.is_err()) return Err(source.unwrap_err());
    return image(source.unwrap(), limits, rstd::move(allocators));
}

auto Image::info() const noexcept -> ImageInfo {
    auto info = state_.is_some() ? (*state_)->producer->status().image : ImageInfo {};
    if (info.access == Access::ForwardRows) info.access = Access::Windowed;
    return info;
}

auto Image::crop(Rect rect) && -> ImageResult<Image> {
    if (state_.is_none()) return Err(Error::InvalidState());
    const auto input = info();
    if (! valid_rect(rect, input.width, input.height)) return Err(Error::InvalidRegion());
    if (rect.width == input.width && rect.height == input.height)
        return Ok(Image(state_.take().unwrap()));

    const auto limits     = (*state_)->limits;
    auto       allocators = (*state_)->allocators.clone();
    auto       region     = rstd::move(*this).region();
    if (region.is_err()) return Err(region.unwrap_err());
    auto cropped = make_producer<CropProducer>(allocators.working, region.unwrap(), rect);
    if (cropped.is_err()) return Err(cropped.unwrap_err());
    return PipelineAccess::image(cropped.unwrap(), limits, rstd::move(allocators));
}

auto Image::resize(u32 width, u32 height) && -> ImageResult<Image> {
    if (state_.is_none()) return Err(Error::InvalidState());
    if (width == u32() || height == u32()) return Err(Error::InvalidRegion());
    const auto input = info();
    if (input.width == width && input.height == height) return Ok(Image(state_.take().unwrap()));

    const auto limits     = (*state_)->limits;
    auto       allocators = (*state_)->allocators.clone();
    // ForwardResize reads full rows in order and keeps its own filter window.
    auto region = open_region(state_);
    if (region.is_err()) return Err(region.unwrap_err());
    auto resized = make_resize(region.unwrap(), width, height, limits, allocators.working);
    if (resized.is_err()) return Err(resized.unwrap_err());
    return PipelineAccess::image(resized.unwrap(), limits, rstd::move(allocators));
}

auto Image::thumbnail(u32 max_width, u32 max_height) && -> ImageResult<Image> {
    if (state_.is_none()) return Err(Error::InvalidState());
    if (max_width == u32() || max_height == u32()) return Err(Error::InvalidRegion());
    const auto input = info();
    if (input.width <= max_width && input.height <= max_height)
        return Ok(Image(state_.take().unwrap()));

    const auto width_product  = u64(input.width.to_primitive()) * u64(max_height.to_primitive());
    const auto height_product = u64(input.height.to_primitive()) * u64(max_width.to_primitive());
    auto       width          = max_width;
    auto       height         = max_height;
    if (width_product >= height_product)
        height = rounded_dimension(height_product, u64(input.width.to_primitive()));
    else
        width = rounded_dimension(width_product, u64(input.height.to_primitive()));

    auto configured = (*state_)->producer->shrink_on_load(width, height);
    if (configured.is_err()) return Err(configured.unwrap_err());
    return rstd::move(*this).resize(width, height);
}

auto Image::tile_cache(TileOptions options) && -> ImageResult<Image> {
    if (state_.is_none()) return Err(Error::InvalidState());
    if (options.width == u32() || options.height == u32() || options.max_tiles == usize() ||
        options.max_bands == usize())
        return Err(Error::InvalidRegion());

    const auto limits     = (*state_)->limits;
    const auto input      = info();
    auto       allocators = (*state_)->allocators.clone();
    auto       region     = open_region(state_);
    if (region.is_err()) return Err(region.unwrap_err());
    auto cache =
        TileCache::make(region.unwrap(), options, limits.max_working_bytes, allocators.working);
    if (cache.is_err()) return Err(cache.unwrap_err());
    auto producer = make_producer<CacheProducer>(allocators.working, cache.unwrap(), input, false);
    if (producer.is_err()) return Err(producer.unwrap_err());
    return PipelineAccess::image(producer.unwrap(), limits, rstd::move(allocators));
}

auto Image::region() && -> ImageResult<Region> {
    if (state_.is_none()) return Err(Error::InvalidState());
    const auto limit   = (*state_)->limits.max_working_bytes;
    auto       working = (*state_)->allocators.working.clone();
    auto       opened  = open_region(state_);
    if (opened.is_err()) return Err(opened.unwrap_err());
    auto       input = opened.unwrap();
    const auto info  = input.info();
    if (info.access != Access::ForwardRows) return Ok(rstd::move(input));

    auto cache = TileCache::make_line_window(rstd::move(input), limit, working);
    if (cache.is_err()) return Err(cache.unwrap_err());
    auto producer = make_producer<CacheProducer>(working, cache.unwrap(), info, true);
    if (producer.is_err()) return Err(producer.unwrap_err());
    return PipelineAccess::region(producer.unwrap(), working);
}

auto Region::info() const noexcept -> ImageInfo {
    return PipelineAccess::status(*this).image;
}

auto Region::resize_buffer_bytes() const noexcept -> usize {
    return PipelineAccess::status(*this).resize_bytes;
}

auto Region::tile_buffer_bytes() const noexcept -> usize {
    return PipelineAccess::status(*this).tile_bytes;
}

auto Region::first_available_row() const noexcept -> u32 {
    return PipelineAccess::status(*this).first_row;
}

auto Region::tile_rect(u32 column, u32 row) const noexcept -> ImageResult<Rect> {
    if (state_.is_none() || (*state_)->producer.is_none()) return Err(Error::InvalidState());
    const auto status = (*state_)->status();
    const auto grid   = status.grid;
    const auto x      = tile_span(grid.x_phase, status.image.width, grid.width, column);
    const auto y      = tile_span(grid.y_phase, status.image.height, grid.height, row);
    if (x.is_none() || y.is_none()) return Err(Error::InvalidRegion());
    return Ok(Rect { x->start, y->start, x->length, y->length });
}

auto Region::prepare_to(Rect rect, licolor::PixelViewMut destination) -> ImageResult<empty> {
    if (state_.is_none() || (*state_)->producer.is_none()) return Err(Error::InvalidState());
    const auto status = (*state_)->status();
    if (! valid_rect(rect, status.image.width, status.image.height))
        return Err(Error::InvalidRegion());
    if (destination.width != rect.width || destination.height != rect.height ||
        destination.format != status.image.pixel_format)
        return Err(Error::InvalidPixels());
    auto valid = destination.validate();
    if (valid.is_err()) return Err(pixel_error(valid.unwrap_err()));
    if (rect.y < status.first_row) return Err(Error::UnsupportedAccess());

    auto result = (*(*state_)->producer)->prepare(rect, destination);
    if (result.is_err()) {
        (*state_)->failed = true;
        (*state_)->release();
    }
    return result;
}

auto Region::finish() -> ImageResult<empty> {
    if (state_.is_none() || (*state_)->failed) return Err(Error::InvalidState());
    if ((*state_)->producer.is_none()) return Ok(empty {});
    auto done         = (*(*state_)->producer)->finish();
    (*state_)->failed = done.is_err();
    (*state_)->release();
    return done;
}

auto Image::materialize() && -> ImageResult<licolor::PixelBuffer> {
    if (state_.is_none()) return Err(Error::InvalidState());
    const auto info  = this->info();
    const auto limit = (*state_)->limits.max_raster_bytes;
    auto       owned = (*state_)->producer->take_pixels(limit, (*state_)->allocators.pixels);
    if (owned.is_err()) {
        state_ = None();
        return Err(owned.unwrap_err());
    }
    auto pixels = owned.unwrap();
    if (pixels.is_some()) {
        state_ = None();
        return Ok(pixels.unwrap());
    }
    auto buffer =
        raster(info.width, info.height, info.pixel_format, limit, (*state_)->allocators.pixels);
    if (buffer.is_err()) return Err(buffer.unwrap_err());
    auto opened = open_region(state_);
    if (opened.is_err()) return Err(opened.unwrap_err());
    auto output   = buffer.unwrap();
    auto region   = opened.unwrap();
    auto prepared = region.prepare_to({ u32(), u32(), info.width, info.height }, output.view_mut());
    if (prepared.is_err()) return Err(prepared.unwrap_err());
    auto finished = region.finish();
    if (finished.is_err()) return Err(finished.unwrap_err());
    return Ok(rstd::move(output));
}

auto Image::materialize_rgba8() && -> ImageResult<licolor::PixelBuffer> {
    if (state_.is_none()) return Err(Error::InvalidState());
    auto           source = rstd::move(*this);
    auto&          state  = source.state_;
    const auto     info   = (*state)->producer->status().image;
    constexpr auto rgba8  = licolor::PixelFormat::Rgba8;
    if (info.pixel_format == licolor::PixelFormat::Cmyk8) return Err(Error::UnsupportedPixels());
    const auto limits       = (*state)->limits;
    const auto raster_limit = rstd::min(limits.max_raster_bytes, limits.max_working_bytes);
    const auto output_bytes = raster_bytes(info.width, info.height, rgba8);
    if (output_bytes.is_none() || *output_bytes > raster_limit) return Err(Error::LimitExceeded());

    const bool rows           = info.access == Access::ForwardRows;
    const bool convert        = info.pixel_format != rgba8;
    const auto scratch_height = rows ? u32(1) : info.height;
    auto       scratch_bytes  = usize();
    if (convert) {
        const auto scratch = raster_bytes(info.width, scratch_height, info.pixel_format);
        if (scratch.is_none() || *scratch > limits.max_working_bytes - *output_bytes)
            return Err(Error::LimitExceeded());
        scratch_bytes = *scratch;
    }
    auto reserved =
        (*state)->producer->reserve_working_bytes(rows ? *output_bytes + scratch_bytes : usize());
    if (reserved.is_err()) return Err(reserved.unwrap_err());
    if (! convert) return rstd::move(source).materialize();

    if (! rows) {
        auto output                 = (*state)->allocators.pixels.clone();
        (*state)->allocators.pixels = (*state)->allocators.working.clone();
        auto native                 = rstd::move(source).materialize();
        if (native.is_err()) return Err(native.unwrap_err());
        auto result = raster(info.width, info.height, rgba8, raster_limit, output);
        if (result.is_err()) return Err(result.unwrap_err());
        auto pixels    = result.unwrap();
        auto converted = licolor::convert_to_rgba8(native->view(), pixels.view_mut());
        if (converted.is_err()) return Err(pixel_error(converted.unwrap_err()));
        return Ok(rstd::move(pixels));
    }

    auto result = raster(info.width, info.height, rgba8, raster_limit, (*state)->allocators.pixels);
    if (result.is_err()) return Err(result.unwrap_err());
    auto scratch =
        raster(info.width, u32(1), info.pixel_format, scratch_bytes, (*state)->allocators.working);
    if (scratch.is_err()) return Err(scratch.unwrap_err());
    auto opened = open_region(state);
    if (opened.is_err()) return Err(opened.unwrap_err());
    auto pixels = result.unwrap();
    auto row    = scratch.unwrap();
    auto region = opened.unwrap();
    for (u32 y {}; y < info.height; ++y) {
        auto prepared = region.prepare_to({ u32(), y, info.width, u32(1) }, row.view_mut());
        if (prepared.is_err()) return Err(prepared.unwrap_err());
        auto output = pixels.view_mut().subview(u32(), y, info.width, u32(1));
        if (output.is_err()) return Err(pixel_error(output.unwrap_err()));
        auto converted = licolor::convert_to_rgba8(row.view(), output.unwrap());
        if (converted.is_err()) return Err(pixel_error(converted.unwrap_err()));
    }
    auto finished = region.finish();
    if (finished.is_err()) return Err(finished.unwrap_err());
    return Ok(rstd::move(pixels));
}

auto Image::write_png(mut_ref<dyn<rstd::io::Write>> sink,
                      usize                         max_output_bytes) && -> ImageResult<empty> {
#if LITO_FEAT_PNG
    if (state_.is_none()) return Err(Error::InvalidState());
    const auto info = this->info();
    if (info.pixel_format == licolor::PixelFormat::Cmyk8) return Err(Error::UnsupportedPixels());
    const auto working = (*state_)->limits.max_working_bytes;
    const auto stride =
        usize(info.width.to_primitive()).checked_mul(licolor::pixel_bytes(info.pixel_format));
    if (stride.is_none() || *stride > working) return Err(Error::LimitExceeded());
    const auto rows =
        rstd::min(usize(info.height.to_primitive()), rstd::min(usize(8), working / *stride));
    auto buffer = raster(info.width,
                         u32(rows.to_primitive()),
                         info.pixel_format,
                         working,
                         (*state_)->allocators.working);
    if (buffer.is_err()) return Err(buffer.unwrap_err());
    auto encoded = lipng::RowEncoder::open(sink,
                                           info.width,
                                           info.height,
                                           info.pixel_format,
                                           { .max_output_bytes = max_output_bytes },
                                           working);
    if (encoded.is_err()) return Err(Error::Png(encoded.unwrap_err()));
    auto opened = open_region(state_);
    if (opened.is_err()) return Err(opened.unwrap_err());
    auto strip   = buffer.unwrap();
    auto region  = opened.unwrap();
    auto encoder = encoded.unwrap();
    for (u32 y {}; y < info.height;) {
        const auto count = rstd::min(strip.height(), info.height - y);
        auto       view  = strip.view_mut().subview(u32(), u32(), info.width, count);
        if (view.is_err()) return Err(pixel_error(view.unwrap_err()));
        auto ready = region.prepare_to({ u32(), y, info.width, count }, view.unwrap());
        if (ready.is_err()) return ready;
        for (u32 i {}; i < count; ++i) {
            auto row = strip.view().row(i);
            if (row.is_err()) return Err(pixel_error(row.unwrap_err()));
            auto written = encoder.write_row(row.unwrap());
            if (written.is_err()) return Err(Error::Png(written.unwrap_err()));
        }
        y += count;
    }
    auto done = region.finish();
    if (done.is_err()) return done;
    auto finished = encoder.finish();
    if (finished.is_err()) return Err(Error::Png(finished.unwrap_err()));
    return Ok(empty {});
#else
    return Err(Error::UnsupportedFormat(Format::Png));
#endif
}
auto Image::write_jxl(mut_ref<dyn<rstd::io::Write>> sink,
                      usize                         max_output_bytes) && -> ImageResult<empty> {
#if LITO_FEAT_JXL
    if (state_.is_none()) return Err(Error::InvalidState());
    const auto format = info().pixel_format;
    if (format == licolor::PixelFormat::Cmyk8 || format == licolor::PixelFormat::Cmyk16)
        return Err(Error::UnsupportedPixels());
#if LITO_FEAT_LIBJXL
    const auto max_working_bytes = (*state_)->limits.max_working_bytes;
#endif
    auto working = (*state_)->allocators.working.clone();
    auto pixels  = rstd::move(*this).materialize();
    if (pixels.is_err()) return Err(pixels.unwrap_err());
#if LITO_FEAT_LIBJXL
    return encode_libjxl(
        pixels->view(), sink, max_output_bytes, max_working_bytes, rstd::move(working));
#else
    auto encoded = lijxl::encode(
        pixels->view(), { .max_output_bytes = max_output_bytes }, rstd::move(working));
    if (encoded.is_err()) return Err(Error::Jxl(encoded.unwrap_err()));
    auto result = rstd::io::write_all(*sink, encoded->as_slice());
    if (result.is_err()) return Err(Error::Io(result.unwrap_err()));
    return Ok(empty {});
#endif
#else
    return Err(Error::UnsupportedFormat(Format::Jxl));
#endif
}

auto Image::write_bmp(mut_ref<dyn<rstd::io::Write>> sink,
                      usize                         max_output_bytes) && -> ImageResult<empty> {
#if LITO_FEAT_BMP
    if (state_.is_none()) return Err(Error::InvalidState());
    const auto working = (*state_)->limits.max_working_bytes;
    auto       region  = open_region(state_);
    if (region.is_err()) return Err(region.unwrap_err());
    return write_bmp_pixels(region.unwrap(), sink, working, max_output_bytes);
#else
    return Err(Error::UnsupportedFormat(Format::Bmp));
#endif
}
} // namespace liimage
