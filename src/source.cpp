module liimage;

using namespace rstd::prelude;

namespace liimage
{
namespace
{
auto source_info(const lijpeg::StreamDecoder& decoder) noexcept -> ImageInfo {
    const auto info = decoder.output_info();
    return { info.width,
             info.height,
             info.pixel_format(),
             Format::Jpeg,
             decoder.supports_rows() ? Access::ForwardRows : Access::Materialize,
             info.cmyk_inverted };
}

auto source_info(const lipng::StreamDecoder& decoder) noexcept -> ImageInfo {
    const auto& info = decoder.info();
    return { info.width,
             info.height,
             decoder.pixel_format(),
             Format::Png,
             info.interlace == lipng::Interlace::None ? Access::ForwardRows : Access::Materialize };
}

auto source_error(lijpeg::Error error) -> Error {
    return Error::Jpeg(rstd::move(error));
}

auto source_error(lipng::Error error) -> Error {
    return Error::Png(rstd::move(error));
}

auto decode_pixels(lijpeg::StreamDecoder decoder, usize) -> ImageResult<licolor::PixelBuffer> {
    auto decoded = rstd::move(decoder).decode();
    if (decoded.is_err()) return Err(source_error(decoded.unwrap_err()));
    return Ok(rstd::move(decoded.unwrap().pixels));
}

auto decode_pixels(lipng::StreamDecoder decoder, usize limit) -> ImageResult<licolor::PixelBuffer> {
    auto decoded = rstd::move(decoder).decode();
    if (decoded.is_err()) return Err(source_error(decoded.unwrap_err()));
    auto expanded = lipng::to_pixels(decoded.unwrap(), limit);
    if (expanded.is_err()) return Err(source_error(expanded.unwrap_err()));
    return Ok(expanded.unwrap());
}

auto jpeg_thumbnail_scale(ImageInfo source, u32 width, u32 height) noexcept -> lijpeg::Scale {
    const auto shrink = rstd::min(source.width / width, source.height / height);
    if (shrink >= u32(16)) return lijpeg::Scale::Eighth;
    if (shrink >= u32(8)) return lijpeg::Scale::Quarter;
    if (shrink >= u32(4)) return lijpeg::Scale::Half;
    return lijpeg::Scale::Full;
}

auto configure_thumbnail(lijpeg::StreamDecoder& decoder, ImageInfo& info, u32 width, u32 height)
    -> ImageResult<empty> {
    const auto scale = jpeg_thumbnail_scale(info, width, height);
    if (scale == lijpeg::Scale::Full) return Ok(empty {});
    auto configured = decoder.set_scale(scale);
    if (configured.is_err()) return Err(source_error(configured.unwrap_err()));
    info = source_info(decoder);
    return Ok(empty {});
}

auto configure_thumbnail(lipng::StreamDecoder&, ImageInfo&, u32, u32) -> ImageResult<empty> {
    return Ok(empty {});
}

template<typename Decoder>
class CodecSource : public ProducerDefaults {
    ImageInfo                    info_;
    Limits                       limits_;
    Option<Decoder>              decoder_;
    Option<licolor::PixelBuffer> pixels_;
    Option<licolor::PixelBuffer> discard_;
    u32                          next_row_ {};

    auto load_pixels() -> ImageResult<empty> {
        if (pixels_.is_some()) return Ok(empty {});
        if (! limits_.allow_full_decode_fallback) return Err(Error::UnsupportedAccess());
        auto loaded = decode_pixels(decoder_.take().unwrap(), limits_.max_raster_bytes);
        if (loaded.is_err()) return Err(loaded.unwrap_err());
        pixels_      = Some(loaded.unwrap());
        info_.access = Access::Random;
        return Ok(empty {});
    }

    auto read_row(mut_ref<u8[]> destination) -> ImageResult<empty> {
        auto ready = decoder_->read_row(destination);
        if (ready.is_err()) return Err(source_error(ready.unwrap_err()));
        ++next_row_;
        return Ok(empty {});
    }

    auto prepare_rows(Rect rect, licolor::PixelViewMut destination) -> ImageResult<empty> {
        if (rect.x != u32() || rect.width != info_.width || rect.y < next_row_)
            return Err(Error::UnsupportedAccess());
        if (next_row_ < rect.y && discard_.is_none()) {
            auto made = raster(info_.width, u32(1), info_.pixel_format, limits_.max_working_bytes);
            if (made.is_err()) return Err(made.unwrap_err());
            discard_ = Some(made.unwrap());
        }
        while (next_row_ < rect.y) {
            auto skipped = read_row(discard_->view_mut().bytes);
            if (skipped.is_err()) return skipped;
        }
        for (u32 y {}; y < rect.height; ++y) {
            auto row = destination.row(y);
            if (row.is_err()) return Err(pixel_error(row.unwrap_err()));
            auto made = read_row(row.unwrap());
            if (made.is_err()) return made;
        }
        return Ok(empty {});
    }

public:
    explicit CodecSource(Decoder decoder, Limits limits)
        : info_(source_info(decoder)), limits_(limits), decoder_(Some(rstd::move(decoder))) {}

    auto status() const -> ProducerStatus { return { .image = info_, .first_row = next_row_ }; }

    auto prepare(Rect rect, licolor::PixelViewMut destination) -> ImageResult<empty> {
        if (info_.access == Access::ForwardRows) return prepare_rows(rect, destination);
        auto ready = load_pixels();
        if (ready.is_err()) return ready;
        auto part = pixels_->view().subview(rect.x, rect.y, rect.width, rect.height);
        if (part.is_err()) return Err(pixel_error(part.unwrap_err()));
        return copy_rows(part.unwrap(), destination);
    }

    auto finish() -> ImageResult<empty> {
        if (info_.access != Access::ForwardRows) return load_pixels();
        auto finished = decoder_->finish();
        if (finished.is_err()) return Err(source_error(finished.unwrap_err()));
        return Ok(empty {});
    }

    auto shrink_on_load(u32 width, u32 height) -> ImageResult<empty> {
        if (info_.access != Access::ForwardRows) return Ok(empty {});
        return configure_thumbnail(*decoder_, info_, width, height);
    }

    auto take_pixels(usize limit) -> ImageResult<Option<licolor::PixelBuffer>> {
        if (info_.access == Access::ForwardRows) return Ok(Option<licolor::PixelBuffer> {});
        auto ready = load_pixels();
        if (ready.is_err()) return Err(ready.unwrap_err());
        if (pixels_->bytes().len() > limit) return Err(Error::LimitExceeded());
        return Ok(pixels_.take());
    }
};

class WebpSource : public ProducerDefaults {
    ImageInfo                     info_;
    bool                          allow_materialize_;
    Option<liwebp::StreamDecoder> decoder_;
    Option<licolor::PixelBuffer>  pixels_;

    auto load_pixels() -> ImageResult<empty> {
        if (pixels_.is_some()) return Ok(empty {});
        if (! allow_materialize_) return Err(Error::UnsupportedAccess());
        auto decoded = decoder_.take().unwrap().decode();
        if (decoded.is_err()) return Err(Error::Webp(decoded.unwrap_err()));
        pixels_      = Some(rstd::move(decoded.unwrap().pixels));
        info_.access = Access::Random;
        return Ok(empty {});
    }

public:
    WebpSource(liwebp::StreamDecoder decoder, bool allow_materialize)
        : info_ { decoder.info().width,
                  decoder.info().height,
                  decoder.info().pixel_format(),
                  Format::Webp,
                  Access::Materialize },
          allow_materialize_(allow_materialize),
          decoder_(Some(rstd::move(decoder))) {}

    auto status() const -> ProducerStatus { return { .image = info_ }; }

    auto prepare(Rect rect, licolor::PixelViewMut destination) -> ImageResult<empty> {
        auto ready = load_pixels();
        if (ready.is_err()) return ready;
        auto part = pixels_->view().subview(rect.x, rect.y, rect.width, rect.height);
        if (part.is_err()) return Err(pixel_error(part.unwrap_err()));
        return copy_rows(part.unwrap(), destination);
    }

    auto finish() -> ImageResult<empty> { return load_pixels(); }

    auto take_pixels(usize limit) -> ImageResult<Option<licolor::PixelBuffer>> {
        auto ready = load_pixels();
        if (ready.is_err()) return Err(ready.unwrap_err());
        if (pixels_->bytes().len() > limit) return Err(Error::LimitExceeded());
        return Ok(pixels_.take());
    }
};
} // namespace

auto open_source(Box<dyn<rstd::io::Read>> input, Limits limits, Option<rstd::io::ReadRange> range)
    -> ImageResult<Producer> {
    constexpr usize prefix_bytes(8);
    const auto      request = rstd::min(prefix_bytes, limits.max_input_bytes);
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
    const auto prefix = peeked.unwrap();

    if (matches_bmp_signature(prefix)) {
        array<u8, 8> saved {};
        rstd::mem::memcpy(saved.as_mut_slice().as_raw_ptr(), prefix.as_raw_ptr(), prefix.len());
        const auto count = prefix.len();
        return open_bmp(rstd::move(reader).into_inner(),
                        saved.as_slice().subslice(usize(), count),
                        rstd::move(range),
                        limits);
    }
    const auto is_png = lipng::matches_signature(prefix);
    if (! is_png && ! lijpeg::matches_signature(prefix)) {
        constexpr usize webp_prefix_bytes(12);
        const auto      webp_request = rstd::min(webp_prefix_bytes, limits.max_input_bytes);
        auto            webp_peeked  = reader.peek_prefix(webp_request);
        if (webp_peeked.is_err()) return Err(Error::Io(webp_peeked.unwrap_err()));
        const auto webp_prefix = webp_peeked.unwrap();
        if (! liwebp::matches_signature(webp_prefix)) {
            if (webp_request < webp_prefix_bytes && webp_prefix.len() == webp_request)
                return Err(Error::LimitExceeded());
            return Err(Error::UnknownFormat());
        }

        array<u8, 12> saved {};
        rstd::mem::memcpy(
            saved.as_mut_slice().as_raw_ptr(), webp_prefix.as_raw_ptr(), webp_prefix_bytes);
        auto opened = liwebp::StreamDecoder::open_with_prefix(
            rstd::move(reader).into_inner(),
            saved.as_slice(),
            { limits.max_input_bytes, limits.max_raster_bytes },
            limits.max_working_bytes);
        if (opened.is_err()) return Err(Error::Webp(opened.unwrap_err()));
        return make_producer<WebpSource>(opened.unwrap(), limits.allow_full_decode_fallback);
    }

    auto buffered = Box<dyn<rstd::io::Read>>::try_make(rstd::move(reader));
    if (buffered.is_err()) return Err(Error::Allocation());
    return open_codec_source(buffered.unwrap(), is_png ? Format::Png : Format::Jpeg, limits);
}

auto open_codec_source(Box<dyn<rstd::io::Read>> input, Format format, Limits limits)
    -> ImageResult<Producer> {
    if (format == Format::Png) {
        auto opened = lipng::StreamDecoder::open(
            rstd::move(input),
            { limits.max_input_bytes, limits.max_png_image_bytes, limits.max_png_chunks },
            limits.max_working_bytes);
        if (opened.is_err()) return Err(source_error(opened.unwrap_err()));
        return make_producer<CodecSource<lipng::StreamDecoder>>(opened.unwrap(), limits);
    }
    auto opened = lijpeg::StreamDecoder::open(
        rstd::move(input),
        { limits.max_input_bytes, limits.max_jpeg_coefficient_bytes, limits.max_raster_bytes },
        limits.max_working_bytes);
    if (opened.is_err()) return Err(source_error(opened.unwrap_err()));
    return make_producer<CodecSource<lijpeg::StreamDecoder>>(opened.unwrap(), limits);
}
} // namespace liimage
