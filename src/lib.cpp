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

auto tile_span(u32 offset, u32 length, u32 size, u32 index) noexcept -> Option<TileSpan> {
    const auto end   = offset + length;
    const auto first = offset / size;
    const auto last  = (end - u32(1)) / size;
    if (index > last - first) return None();
    const auto tile  = (first + index) * size;
    const auto start = rstd::cmp::max(tile, offset);
    return Some(TileSpan { start - offset, rstd::min(size - (start - tile), end - start) });
}

auto pixel_error(licolor::PixelError error) -> Error {
    if (error == licolor::PixelError::LimitExceeded) return Error::LimitExceeded();
    if (error == licolor::PixelError::Allocation) return Error::Allocation();
    return Error::InvalidPixels();
}

auto rounded_dimension(u64 numerator, u64 denominator) noexcept -> u32 {
    const auto rounded = (numerator + denominator / u64(2)) / denominator;
    return u32(static_cast<rstd::uint32_t>(rstd::cmp::max(rounded, u64(1)).to_primitive()));
}

auto jpeg_thumbnail_scale(ImageInfo source, u32 width, u32 height) noexcept -> lijpeg::Scale {
    const auto shrink = rstd::min(source.width / width, source.height / height);
    if (shrink >= u32(16)) return lijpeg::Scale::Eighth;
    if (shrink >= u32(8)) return lijpeg::Scale::Quarter;
    if (shrink >= u32(4)) return lijpeg::Scale::Half;
    return lijpeg::Scale::Full;
}
} // namespace

auto copy_rows(licolor::PixelView input, licolor::PixelViewMut output) -> ImageResult<empty> {
    for (u32 y {}; y < input.height; ++y) {
        auto from = input.row(y);
        if (from.is_err()) return Err(pixel_error(from.unwrap_err()));
        auto to = output.row(y);
        if (to.is_err()) return Err(pixel_error(to.unwrap_err()));
        rstd::mem::memcpy(
            to.unwrap().as_raw_ptr(), from.unwrap().as_raw_ptr(), from.unwrap().len());
    }
    return Ok(empty {});
}

auto raster(u32 width, u32 height, licolor::PixelFormat format, usize limit)
    -> ImageResult<licolor::PixelBuffer> {
    auto result = licolor::PixelBuffer::make(width, height, format, limit);
    if (result.is_err()) return Err(pixel_error(result.unwrap_err()));
    return Ok(result.unwrap());
}

struct ImageState {
    ImageInfo                     source;
    Rect                          view;
    Limits                        limits;
    Option<lijpeg::StreamDecoder> jpeg;
    Option<lipng::StreamDecoder>  png;
    Option<licolor::PixelBuffer>  pixels;
    Option<licolor::PixelBuffer>  row;
    Option<Resizer>               resizer;
    Option<TileCache>             tiles;
    u32                           next_row {};
    bool                          failed = false, finished = false;

    ImageState(ImageInfo info, Limits limits)
        : source(info), view { u32(), u32(), info.width, info.height }, limits(limits) {}

    auto info() const noexcept -> ImageInfo {
        auto info   = source;
        info.width  = view.width;
        info.height = view.height;
        if (tiles.is_some()) info.access = tiles->access();
        return info;
    }

    auto first_available_row() const noexcept -> u32 {
        if (failed || finished) return view.height;
        const auto first = tiles.is_some() ? tiles->first_available_row() : next_row;
        if (first <= view.y) return u32();
        return rstd::min(first - view.y, view.height);
    }

    auto load() -> ImageResult<empty> {
        if (pixels.is_some()) return Ok(empty {});
        if (! limits.allow_full_decode_fallback) return Err(Error::UnsupportedAccess());
        if (jpeg.is_some()) {
            auto decoded = rstd::move(jpeg.take().unwrap()).decode();
            if (decoded.is_err()) return Err(Error::Jpeg(decoded.unwrap_err()));
            pixels = Some(rstd::move(decoded.unwrap().pixels));
        } else {
            auto decoded = rstd::move(png.take().unwrap()).decode();
            if (decoded.is_err()) return Err(Error::Png(decoded.unwrap_err()));
            auto expanded = lipng::to_pixels(decoded.unwrap(), limits.max_raster_bytes);
            if (expanded.is_err()) return Err(Error::Png(expanded.unwrap_err()));
            pixels = Some(expanded.unwrap());
        }
        source.access = Access::Random;
        return Ok(empty {});
    }

    auto read_source_row(mut_ref<u8[]> output) -> ImageResult<empty> {
        if (resizer.is_some()) return resizer->read_row(output);
        if (jpeg.is_some()) {
            auto read = jpeg->read_row(output);
            if (read.is_err()) return Err(Error::Jpeg(read.unwrap_err()));
        } else {
            auto read = png->read_row(output);
            if (read.is_err()) return Err(Error::Png(read.unwrap_err()));
        }
        return Ok(empty {});
    }

    auto finish_rows() -> ImageResult<empty> {
        if (resizer.is_some()) return resizer->finish();
        if (jpeg.is_some()) {
            auto done = jpeg->finish();
            if (done.is_err()) return Err(Error::Jpeg(done.unwrap_err()));
        } else {
            auto done = png->finish();
            if (done.is_err()) return Err(Error::Png(done.unwrap_err()));
        }
        return Ok(empty {});
    }

    auto finish_input() -> ImageResult<empty> {
        if (tiles.is_some()) return tiles->finish();
        if (source.access == Access::ForwardRows) return finish_rows();
        return load();
    }

    auto make_row() -> ImageResult<empty> {
        if (row.is_some()) return Ok(empty {});
        const auto reserved = resizer.is_some() ? resizer->buffer_bytes() : usize();
        auto       made =
            raster(source.width, u32(1), source.pixel_format, limits.max_working_bytes - reserved);
        if (made.is_err()) return Err(made.unwrap_err());
        row = Some(made.unwrap());
        return Ok(empty {});
    }

    auto read_rows(Rect rect, licolor::PixelViewMut destination) -> ImageResult<empty> {
        const bool full_width = rect.width == source.width;
        if (! full_width || next_row < rect.y) {
            auto made = make_row();
            if (made.is_err()) return made;
        }
        while (next_row < rect.y) {
            auto skipped = read_source_row(row->view_mut().bytes);
            if (skipped.is_err()) return skipped;
            ++next_row;
        }
        for (u32 y {}; y < rect.height; ++y) {
            auto to = destination.row(y);
            if (to.is_err()) return Err(pixel_error(to.unwrap_err()));
            auto output = to.unwrap();
            auto ready  = read_source_row(full_width ? output : row->view_mut().bytes);
            if (ready.is_err()) return ready;
            ++next_row;
            if (full_width) continue;
            auto part = row->view().subview(rect.x, u32(), rect.width, u32(1));
            if (part.is_err()) return Err(pixel_error(part.unwrap_err()));
            auto from = part.unwrap().row(u32());
            if (from.is_err()) return Err(pixel_error(from.unwrap_err()));
            auto source = from.unwrap();
            rstd::mem::memcpy(output.as_raw_ptr(), source.as_raw_ptr(), source.len());
        }
        return Ok(empty {});
    }

    auto read_rect(Rect rect, licolor::PixelViewMut destination) -> ImageResult<empty> {
        if (tiles.is_some()) return tiles->read(rect, destination);
        if (source.access == Access::ForwardRows) return read_rows(rect, destination);
        auto ready = load();
        if (ready.is_err()) return ready;
        auto input = pixels->view().subview(rect.x, rect.y, rect.width, rect.height);
        if (input.is_err()) return Err(pixel_error(input.unwrap_err()));
        return copy_rows(input.unwrap(), destination);
    }
};

namespace
{
void destroy(ImageState* state) noexcept {
    if (state) {
        auto storage = Box<ImageState>::from_raw(rstd::mut_ptr<ImageState>::from_raw_parts(state));
    }
}
} // namespace

Image::Image(Image&& other) noexcept: state_(rstd::exchange(other.state_, nullptr)) {
}
auto Image::operator=(Image&& other) noexcept -> Image& {
    if (this != &other) {
        destroy(state_);
        state_ = rstd::exchange(other.state_, nullptr);
    }
    return *this;
}
Image::~Image() {
    destroy(state_);
}

Region::Region(Region&& other) noexcept: state_(rstd::exchange(other.state_, nullptr)) {
}
auto Region::operator=(Region&& other) noexcept -> Region& {
    if (this != &other) {
        destroy(state_);
        state_ = rstd::exchange(other.state_, nullptr);
    }
    return *this;
}
Region::~Region() {
    destroy(state_);
}

auto Image::open(slice<u8> bytes, Limits limits) -> ImageResult<Image> {
    if (bytes.len() > limits.max_input_bytes) return Err(Error::LimitExceeded());
    return open(rstd::io::Cursor(bytes), limits);
}

auto Image::open(rstd::io::ReadRange input, Limits limits) -> ImageResult<Image> {
    if (input.len() > u64(limits.max_input_bytes.to_primitive()))
        return Err(Error::LimitExceeded());
    return open(rstd::move(input).into_reader(), limits);
}

auto Image::open(Box<dyn<rstd::io::Read>> input, Limits limits) -> ImageResult<Image> {
    constexpr usize prefix_bytes(8);
    auto            request = rstd::min(prefix_bytes, limits.max_input_bytes);
    if (request == usize()) return Err(Error::LimitExceeded());
    using Buffered = rstd::io::BufReader<Box<dyn<rstd::io::Read>>>;
    auto made =
        Buffered::try_make_in(rstd::move(input),
                              ::alloc::Global {},
                              rstd::min(rstd::io::DEFAULT_BUF_SIZE, limits.max_input_bytes));
    if (made.is_err()) return Err(Error::Allocation());
    auto reader = made.unwrap();
    auto peeked = reader.peek_prefix(request);
    if (peeked.is_err()) return Err(Error::Io(peeked.unwrap_err()));
    auto prefix = peeked.unwrap();

    const auto is_png = lipng::matches_signature(prefix);
    if (! is_png && ! lijpeg::matches_signature(prefix)) {
        if (request < prefix_bytes && prefix.len() == request) return Err(Error::LimitExceeded());
        return Err(Error::UnknownFormat());
    }
    auto buffered = Box<dyn<rstd::io::Read>>::try_make(rstd::move(reader));
    if (buffered.is_err()) return Err(Error::Allocation());
    if (is_png) {
        auto opened = lipng::StreamDecoder::open(
            buffered.unwrap(),
            { limits.max_input_bytes, limits.max_png_image_bytes, limits.max_png_chunks },
            limits.max_working_bytes);
        if (opened.is_err()) return Err(Error::Png(opened.unwrap_err()));
        auto       png    = opened.unwrap();
        const auto header = png.info();
        const auto access =
            header.interlace == lipng::Interlace::None ? Access::ForwardRows : Access::Materialize;
        auto state = Box<ImageState>::try_make(
            ImageInfo { header.width, header.height, png.pixel_format(), Format::Png, access },
            limits);
        if (state.is_err()) return Err(Error::Allocation());
        auto image = state.unwrap();
        image->png = Some(rstd::move(png));
        return Ok(Image(rstd::move(image).into_raw().as_raw_ptr()));
    }
    auto opened = lijpeg::StreamDecoder::open(
        buffered.unwrap(),
        { limits.max_input_bytes, limits.max_jpeg_coefficient_bytes, limits.max_raster_bytes },
        limits.max_working_bytes);
    if (opened.is_err()) return Err(Error::Jpeg(opened.unwrap_err()));
    auto       jpeg   = opened.unwrap();
    const auto header = jpeg.info();
    auto       state  = Box<ImageState>::try_make(
        ImageInfo { header.width,
                    header.height,
                    header.pixel_format(),
                    Format::Jpeg,
                    jpeg.supports_rows() ? Access::ForwardRows : Access::Materialize,
                    header.cmyk_inverted },
        limits);
    if (state.is_err()) return Err(Error::Allocation());
    auto image  = state.unwrap();
    image->jpeg = Some(rstd::move(jpeg));
    return Ok(Image(rstd::move(image).into_raw().as_raw_ptr()));
}

auto Image::from_pixels(licolor::PixelBuffer pixels, Limits limits) -> ImageResult<Image> {
    auto valid = pixels.view().validate();
    if (valid.is_err()) return Err(pixel_error(valid.unwrap_err()));
    auto state = Box<ImageState>::try_make(
        ImageInfo { pixels.width(), pixels.height(), pixels.format() }, limits);
    if (state.is_err()) return Err(Error::Allocation());
    auto image    = state.unwrap();
    image->pixels = Some(rstd::move(pixels));
    return Ok(Image(rstd::move(image).into_raw().as_raw_ptr()));
}

auto Image::info() const noexcept -> ImageInfo {
    return state_ ? state_->info() : ImageInfo {};
}

auto Image::crop(Rect rect) && -> ImageResult<Image> {
    if (! state_ || state_->failed) return Err(Error::InvalidState());
    const auto view = state_->view;
    if (! valid_rect(rect, view.width, view.height)) return Err(Error::InvalidRegion());
    state_->view = { view.x + rect.x, view.y + rect.y, rect.width, rect.height };
    return Ok(Image(rstd::exchange(state_, nullptr)));
}

auto Image::resize(u32 width, u32 height) && -> ImageResult<Image> {
    if (! state_ || state_->failed) return Err(Error::InvalidState());
    if (width == u32() || height == u32()) return Err(Error::InvalidRegion());
    auto info = state_->info();
    if (info.width == width && info.height == height)
        return Ok(Image(rstd::exchange(state_, nullptr)));

    info.width        = width;
    info.height       = height;
    info.access       = Access::ForwardRows;
    const auto limits = state_->limits;
    auto       node   = Box<ImageState>::try_make(info, limits);
    if (node.is_err()) return Err(Error::Allocation());
    auto upstream = rstd::move(*this).region();
    if (upstream.is_err()) return Err(upstream.unwrap_err());
    auto resized = Resizer::make(upstream.unwrap(), width, height, limits.max_working_bytes);
    if (resized.is_err()) return Err(resized.unwrap_err());
    auto image     = node.unwrap();
    image->resizer = Some(resized.unwrap());
    return Ok(Image(rstd::move(image).into_raw().as_raw_ptr()));
}

auto Image::thumbnail(u32 max_width, u32 max_height) && -> ImageResult<Image> {
    if (! state_ || state_->failed) return Err(Error::InvalidState());
    if (max_width == u32() || max_height == u32()) return Err(Error::InvalidRegion());
    const auto info = state_->info();
    if (info.width <= max_width && info.height <= max_height)
        return rstd::move(*this).resize(info.width, info.height);

    const auto width_product  = u64(info.width.to_primitive()) * u64(max_height.to_primitive());
    const auto height_product = u64(info.height.to_primitive()) * u64(max_width.to_primitive());
    auto       width          = max_width;
    auto       height         = max_height;
    if (width_product >= height_product) {
        height = rounded_dimension(height_product, u64(info.width.to_primitive()));
    } else {
        width = rounded_dimension(width_product, u64(info.height.to_primitive()));
    }

    if (state_->jpeg.is_some() && state_->source.access == Access::ForwardRows &&
        state_->view.x == u32() && state_->view.y == u32() && info.width == state_->source.width &&
        info.height == state_->source.height) {
        const auto scale = jpeg_thumbnail_scale(info, width, height);
        if (scale != lijpeg::Scale::Full) {
            auto configured = state_->jpeg->set_scale(scale);
            if (configured.is_err()) return Err(Error::Jpeg(configured.unwrap_err()));
            const auto decoded          = state_->jpeg->output_info();
            auto       input            = Image(rstd::exchange(state_, nullptr));
            input.state_->source.width  = decoded.width;
            input.state_->source.height = decoded.height;
            input.state_->view.width    = decoded.width;
            input.state_->view.height   = decoded.height;
            return rstd::move(input).resize(width, height);
        }
    }
    return rstd::move(*this).resize(width, height);
}

auto Image::tile_cache(TileOptions options) && -> ImageResult<Image> {
    if (! state_ || state_->failed) return Err(Error::InvalidState());
    if (options.width == u32() || options.height == u32() || options.max_tiles == usize() ||
        options.max_bands == usize())
        return Err(Error::InvalidRegion());

    const auto limits = state_->limits;
    auto       node   = Box<ImageState>::try_make(state_->info(), limits);
    if (node.is_err()) return Err(Error::Allocation());
    auto upstream = rstd::move(*this).region();
    if (upstream.is_err()) return Err(upstream.unwrap_err());
    auto cached = TileCache::make(upstream.unwrap(), options, limits.max_working_bytes);
    if (cached.is_err()) return Err(cached.unwrap_err());
    auto image           = node.unwrap();
    image->tiles         = Some(cached.unwrap());
    image->source.access = image->tiles->access();
    return Ok(Image(rstd::move(image).into_raw().as_raw_ptr()));
}

auto Image::region() && -> ImageResult<Region> {
    if (! state_ || state_->failed) return Err(Error::InvalidState());
    return Ok(Region(rstd::exchange(state_, nullptr)));
}

auto Region::info() const noexcept -> ImageInfo {
    return state_ ? state_->info() : ImageInfo {};
}

auto Region::resize_buffer_bytes() const noexcept -> usize {
    if (! state_ || state_->resizer.is_none()) return usize();
    return state_->resizer->buffer_bytes() +
           (state_->row.is_some() ? state_->row->bytes().len() : usize());
}

auto Region::tile_buffer_bytes() const noexcept -> usize {
    return state_ && state_->tiles.is_some() ? state_->tiles->buffer_bytes() : usize();
}

auto Region::first_available_row() const noexcept -> u32 {
    return state_ ? state_->first_available_row() : u32();
}

auto Region::tile_rect(u32 column, u32 row) const noexcept -> ImageResult<Rect> {
    if (! state_ || state_->failed || state_->finished) return Err(Error::InvalidState());
    if (state_->tiles.is_none()) return Err(Error::UnsupportedAccess());
    const auto view    = state_->view;
    const auto options = state_->tiles->options();
    const auto x       = tile_span(view.x, view.width, options.width, column);
    const auto y       = tile_span(view.y, view.height, options.height, row);
    if (x.is_none() || y.is_none()) return Err(Error::InvalidRegion());
    return Ok(Rect { x->start, y->start, x->length, y->length });
}

auto Region::prepare_to(Rect rect, licolor::PixelViewMut destination) -> ImageResult<empty> {
    if (! state_ || state_->failed || state_->finished) return Err(Error::InvalidState());
    const auto view = state_->view;
    if (! valid_rect(rect, view.width, view.height)) return Err(Error::InvalidRegion());
    if (destination.width != rect.width || destination.height != rect.height ||
        destination.format != state_->source.pixel_format)
        return Err(Error::InvalidPixels());
    auto valid = destination.validate();
    if (valid.is_err()) return Err(pixel_error(valid.unwrap_err()));
    if (state_->source.access == Access::ForwardRows &&
        (rect.x != u32() || rect.width != view.width))
        return Err(Error::UnsupportedAccess());
    if (rect.y < state_->first_available_row()) return Err(Error::UnsupportedAccess());
    rect.x += view.x;
    rect.y += view.y;
    auto result = state_->read_rect(rect, destination);
    if (result.is_err()) {
        state_->failed = true;
        state_->tiles  = None();
    }
    return result;
}

auto Region::finish() -> ImageResult<empty> {
    if (! state_ || state_->failed) return Err(Error::InvalidState());
    if (state_->finished) return Ok(empty {});
    auto done     = state_->finish_input();
    state_->tiles = None();
    if (done.is_err()) {
        state_->failed = true;
        return done;
    }
    state_->jpeg     = None();
    state_->png      = None();
    state_->row      = None();
    state_->pixels   = None();
    state_->resizer  = None();
    state_->finished = true;
    return Ok(empty {});
}

auto Image::materialize() && -> ImageResult<licolor::PixelBuffer> {
    if (! state_ || state_->failed) return Err(Error::InvalidState());
    const auto view = state_->view;
    if (state_->tiles.is_none() && state_->source.access != Access::ForwardRows &&
        view.x == u32() && view.y == u32() && view.width == state_->source.width &&
        view.height == state_->source.height) {
        auto ready = state_->load();
        if (ready.is_err()) {
            state_->failed = true;
            return Err(ready.unwrap_err());
        }
        if (state_->pixels->bytes().len() > state_->limits.max_raster_bytes)
            return Err(Error::LimitExceeded());
        auto pixels = state_->pixels.take().unwrap();
        destroy(rstd::exchange(state_, nullptr));
        return Ok(rstd::move(pixels));
    }
    auto buffer = raster(
        view.width, view.height, state_->source.pixel_format, state_->limits.max_raster_bytes);
    if (buffer.is_err()) return Err(buffer.unwrap_err());
    auto pixels   = buffer.unwrap();
    auto region   = rstd::move(*this).region().unwrap();
    auto prepared = region.prepare_to({ u32(), u32(), view.width, view.height }, pixels.view_mut());
    if (prepared.is_err()) return Err(prepared.unwrap_err());
    auto finished = region.finish();
    if (finished.is_err()) return Err(finished.unwrap_err());
    return Ok(rstd::move(pixels));
}

auto Image::write_png(mut_ref<dyn<rstd::io::Write>> sink,
                      usize                         max_output_bytes) && -> ImageResult<empty> {
    if (! state_ || state_->failed) return Err(Error::InvalidState());
    const auto info = state_->info();
    if (info.pixel_format == licolor::PixelFormat::Cmyk8) return Err(Error::UnsupportedPixels());
    const auto working = state_->limits.max_working_bytes;
    auto       buffer  = raster(info.width, u32(1), info.pixel_format, working);
    if (buffer.is_err()) return Err(buffer.unwrap_err());
    auto row    = buffer.unwrap();
    auto opened = lipng::RowEncoder::open(sink,
                                          info.width,
                                          info.height,
                                          info.pixel_format,
                                          { .max_output_bytes = max_output_bytes },
                                          working);
    if (opened.is_err()) return Err(Error::Png(opened.unwrap_err()));
    auto encoder = opened.unwrap();
    auto region  = rstd::move(*this).region().unwrap();
    for (u32 y {}; y < info.height; ++y) {
        auto ready = region.prepare_to({ u32(), y, info.width, u32(1) }, row.view_mut());
        if (ready.is_err()) return ready;
        auto written = encoder.write_row(row.bytes());
        if (written.is_err()) return Err(Error::Png(written.unwrap_err()));
    }
    auto done = region.finish();
    if (done.is_err()) return done;
    auto encoded = encoder.finish();
    if (encoded.is_err()) return Err(Error::Png(encoded.unwrap_err()));
    return Ok(empty {});
}
} // namespace liimage
