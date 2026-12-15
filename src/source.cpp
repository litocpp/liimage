module liimage;

using namespace rstd::prelude;
using rstd::alloc::SharedAllocator;

namespace liimage
{
namespace
{
#if LITO_FEAT_JPEG
auto source_info(const lijpeg::StreamDecoder& decoder) noexcept -> ImageInfo {
    const auto info = decoder.output_info();
    return { info.width,
             info.height,
             info.pixel_format(),
             Format::Jpeg,
             decoder.supports_rows() ? Access::ForwardRows : Access::Materialize,
             info.cmyk_inverted,
             { .has_icc_profile = info.has_icc_profile } };
}

auto source_error(lijpeg::Error error) -> Error {
    return Error::Jpeg(rstd::move(error));
}

auto jpeg_thumbnail_scale(ImageInfo source, u32 width, u32 height) noexcept -> lijpeg::Scale {
    // Multiple scans can retain only DC coefficients and refinement masks at 1/8 scale.
    if (source.access == Access::Materialize && source.width.div_ceil(u32(8)) >= width &&
        source.height.div_ceil(u32(8)) >= height)
        return lijpeg::Scale::Eighth;
    const auto shrink = rstd::min(source.width / width, source.height / height);
    if (shrink >= u32(16)) return lijpeg::Scale::Eighth;
    if (shrink >= u32(8)) return lijpeg::Scale::Quarter;
    if (shrink >= u32(4)) return lijpeg::Scale::Half;
    return lijpeg::Scale::Full;
}

auto configure_thumbnail(lijpeg::StreamDecoder& decoder, ImageInfo& info, u32 width, u32 height)
    -> ImageResult<empty> {
    if (info.width != decoder.info().width || info.height != decoder.info().height)
        return Ok(empty {});
    const auto scale = jpeg_thumbnail_scale(info, width, height);
    if (scale == lijpeg::Scale::Full && info.access == Access::ForwardRows) return Ok(empty {});
    auto configured = decoder.set_scale(scale);
    if (configured.is_err()) return Err(source_error(configured.unwrap_err()));
    info = source_info(decoder);
    return Ok(empty {});
}
#endif

#if LITO_FEAT_PNG
auto source_info(const lipng::StreamDecoder& decoder) noexcept -> ImageInfo {
    const auto& info = decoder.info();
    return { .width        = info.width,
             .height       = info.height,
             .pixel_format = decoder.pixel_format(),
             .format       = Format::Png,
             .access       = info.interlace == lipng::Interlace::None ? Access::ForwardRows
                                                                      : Access::Materialize,
             .metadata     = { info.srgb,
                               info.has_icc_profile,
                               info.has_gamma_or_chromaticities,
                               info.animated } };
}

auto source_error(lipng::Error error) -> Error {
    return Error::Png(rstd::move(error));
}

auto decode_pixels(lipng::StreamDecoder decoder, usize limit, const SharedAllocator& pixels)
    -> ImageResult<licolor::PixelBuffer> {
    auto decoded = rstd::move(decoder).decode();
    if (decoded.is_err()) return Err(source_error(decoded.unwrap_err()));
    auto expanded = lipng::to_pixels(decoded.unwrap(), limit, pixels.clone());
    if (expanded.is_err()) return Err(source_error(expanded.unwrap_err()));
    return Ok(expanded.unwrap());
}

auto configure_thumbnail(lipng::StreamDecoder&, ImageInfo& info, u32 width, u32 height)
    -> ImageResult<empty> {
    if (info.access == Access::Materialize) {
        info.width  = width;
        info.height = height;
    }
    return Ok(empty {});
}

auto pass_thumbnail(const lipng::StreamDecoder& decoder, const ImageInfo& info) noexcept -> bool {
    return info.width != decoder.info().width || info.height != decoder.info().height;
}
#endif

#if LITO_FEAT_WEBP
auto source_info(const liwebp::StreamDecoder& decoder) noexcept -> ImageInfo {
    const auto& info = decoder.info();
    return { info.width, info.height, info.pixel_format(), Format::Webp, Access::Materialize };
}

auto source_error(liwebp::Error error) -> Error {
    return Error::Webp(rstd::move(error));
}

auto configure_thumbnail(liwebp::StreamDecoder&, ImageInfo& info, u32, u32) -> ImageResult<empty> {
    info.access = Access::ForwardRows;
    return Ok(empty {});
}
#endif

#if LITO_FEAT_JPEG || LITO_FEAT_WEBP
template<typename Decoder>
auto decode_pixels(Decoder decoder, usize, const SharedAllocator& pixels)
    -> ImageResult<licolor::PixelBuffer> {
    auto decoded = rstd::move(decoder).decode(pixels.clone());
    if (decoded.is_err()) return Err(source_error(decoded.unwrap_err()));
    return Ok(rstd::move(decoded.unwrap().pixels));
}
#endif

#if LITO_FEAT_GIF
auto source_error(ligif::Error error) -> Error {
    return Error::Gif(rstd::move(error));
}
#endif

#if LITO_FEAT_PNG || LITO_FEAT_JPEG || LITO_FEAT_WEBP
template<typename Decoder>
class CodecSource : public ProducerDefaults {
    ImageInfo                    info_;
    Limits                       limits_;
    SharedAllocator              working_;
    Option<Decoder>              decoder_;
    Option<licolor::PixelBuffer> pixels_;
    Option<licolor::PixelBuffer> discard_;
    u32                          next_row_ {};

    auto decode(const SharedAllocator& output) -> ImageResult<licolor::PixelBuffer> {
#if LITO_FEAT_PNG
        if constexpr (rstd::mtp::same_as<Decoder, lipng::StreamDecoder>) {
            if (pass_thumbnail(*decoder_, info_))
                return resize_passes(decoder_.take().unwrap(), info_, limits_, working_, output);
        }
#endif
        if (! limits_.allow_full_decode_fallback) return Err(Error::UnsupportedAccess());
        return decode_pixels(decoder_.take().unwrap(), limits_.max_raster_bytes, output);
    }

    auto load_pixels(const SharedAllocator& output) -> ImageResult<empty> {
        if (pixels_.is_some()) return Ok(empty {});
        auto loaded = decode(output);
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
            auto made = raster(
                info_.width, u32(1), info_.pixel_format, limits_.max_working_bytes, working_);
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
    explicit CodecSource(Decoder decoder, Limits limits, SharedAllocator working)
        : info_(source_info(decoder)),
          limits_(limits),
          working_(rstd::move(working)),
          decoder_(Some(rstd::move(decoder))) {}

    auto status() const -> ProducerStatus { return { .image = info_, .first_row = next_row_ }; }

    auto prepare(Rect rect, licolor::PixelViewMut destination) -> ImageResult<empty> {
        if (info_.access == Access::ForwardRows) return prepare_rows(rect, destination);
        auto ready = load_pixels(working_);
        if (ready.is_err()) return ready;
        auto part = pixels_->view().subview(rect.x, rect.y, rect.width, rect.height);
        if (part.is_err()) return Err(pixel_error(part.unwrap_err()));
        return copy_rows(part.unwrap(), destination);
    }

    auto finish() -> ImageResult<empty> {
        if (info_.access != Access::ForwardRows) return load_pixels(working_);
        auto finished = decoder_->finish();
        if (finished.is_err()) return Err(source_error(finished.unwrap_err()));
        return Ok(empty {});
    }

    auto shrink_on_load(u32 width, u32 height) -> ImageResult<empty> {
        if (! decoder_) return Ok(empty {});
        return configure_thumbnail(*decoder_, info_, width, height);
    }

    auto take_pixels(usize limit, const SharedAllocator& output)
        -> ImageResult<Option<licolor::PixelBuffer>> {
        if (info_.access == Access::ForwardRows) return Ok(Option<licolor::PixelBuffer> {});
        auto ready = load_pixels(output);
        if (ready.is_err()) return Err(ready.unwrap_err());
        if (pixels_->bytes().len() > limit) return Err(Error::LimitExceeded());
        return Ok(pixels_.take());
    }

    auto reserve_working_bytes(usize bytes) -> ImageResult<empty> {
        if (decoder_.is_none()) return Ok(empty {});
#if LITO_FEAT_PNG
        if constexpr (rstd::mtp::same_as<Decoder, lipng::StreamDecoder>) {
            if (info_.access == Access::Materialize && ! pass_thumbnail(*decoder_, info_)) {
                // The expanded raster is produced while the packed PNG pixels are still owned.
                const auto expanded = raster_bytes(info_.width, info_.height, info_.pixel_format);
                if (expanded.is_none()) return Err(Error::LimitExceeded());
                const auto total = bytes.checked_add(*expanded);
                if (total.is_none()) return Err(Error::LimitExceeded());
                bytes = *total;
            }
        }
#endif
        auto reserved = decoder_->reserve_working_bytes(bytes);
        if (reserved.is_err()) return Err(source_error(reserved.unwrap_err()));
        return Ok(empty {});
    }
};

#endif

#if LITO_FEAT_LIBJXL
auto source_error(Error error) -> Error {
    return error;
}
#endif

#if LITO_FEAT_GIF || LITO_FEAT_LIBJXL
template<typename Decoder>
class MaterializedSource : public ProducerDefaults {
    ImageInfo                    info_;
    bool                         allow_materialize_;
    SharedAllocator              working_;
    Option<Decoder>              decoder_;
    Option<licolor::PixelBuffer> pixels_;

    auto load_pixels(const SharedAllocator& output) -> ImageResult<empty> {
        if (pixels_.is_some()) return Ok(empty {});
        if (! allow_materialize_) return Err(Error::UnsupportedAccess());
        auto decoded = decoder_.take().unwrap().decode(output.clone());
        if (decoded.is_err()) return Err(source_error(decoded.unwrap_err()));
        pixels_      = Some(rstd::move(decoded.unwrap().pixels));
        info_.access = Access::Random;
        return Ok(empty {});
    }

public:
    MaterializedSource(Decoder         decoder,
                       ImageInfo       info,
                       bool            allow_materialize,
                       SharedAllocator working)
        : info_(info),
          allow_materialize_(allow_materialize),
          working_(rstd::move(working)),
          decoder_(Some(rstd::move(decoder))) {}

    auto status() const -> ProducerStatus { return { .image = info_ }; }

    auto prepare(Rect rect, licolor::PixelViewMut destination) -> ImageResult<empty> {
        auto ready = load_pixels(working_);
        if (ready.is_err()) return ready;
        auto part = pixels_->view().subview(rect.x, rect.y, rect.width, rect.height);
        if (part.is_err()) return Err(pixel_error(part.unwrap_err()));
        return copy_rows(part.unwrap(), destination);
    }

    auto finish() -> ImageResult<empty> { return load_pixels(working_); }

    auto take_pixels(usize limit, const SharedAllocator& output)
        -> ImageResult<Option<licolor::PixelBuffer>> {
        auto ready = load_pixels(output);
        if (ready.is_err()) return Err(ready.unwrap_err());
        if (pixels_->bytes().len() > limit) return Err(Error::LimitExceeded());
        return Ok(pixels_.take());
    }
};

#endif

#if LITO_FEAT_PNG || LITO_FEAT_JPEG || LITO_FEAT_BMP || LITO_FEAT_GIF || LITO_FEAT_WEBP || \
    LITO_FEAT_JXL
constexpr usize image_prefix_bytes(8);
#if LITO_FEAT_WEBP || LITO_FEAT_JXL
constexpr usize source_prefix_bytes(12);
#else
constexpr auto source_prefix_bytes = image_prefix_bytes;
#endif

auto make_buffered_source(Box<dyn<rstd::io::Read>, rstd::alloc::SharedAllocator> input,
                          Limits                                                 limits,
                          const SharedAllocator& working) -> ImageResult<BufferedSource> {
    const auto capacity = rstd::min(source_prefix_bytes, limits.max_input_bytes);
    if (limits.account_fixed_working_bytes && capacity > limits.max_working_bytes)
        return Err(Error::LimitExceeded());
    auto source = BufferedSource::try_make_in(rstd::move(input), working.clone(), capacity);
    if (source.is_err()) return Err(Error::Allocation());
    return Ok(source.unwrap());
}

#endif

#if LITO_FEAT_JXL
auto matches_jxl(slice<u8> prefix) noexcept -> bool {
#if LITO_FEAT_LIBJXL
    return JxlStream::matches_signature(prefix);
#else
    return lijxl::matches_signature(prefix);
#endif
}

auto open_jxl(BufferedSource reader, Limits limits, const SharedAllocator& working)
    -> ImageResult<JxlStream> {
    if (limits.account_fixed_working_bytes) limits.max_working_bytes -= reader.capacity();
#if LITO_FEAT_LIBJXL
    return JxlStream::open(rstd::move(reader), rstd::move(limits), working.clone());
#else
    auto decoded = lijxl::Decoder::open_stream(rstd::move(reader),
                                               { .max_input_bytes   = limits.max_input_bytes,
                                                 .max_output_bytes  = limits.max_raster_bytes,
                                                 .max_working_bytes = limits.max_working_bytes,
                                                 .metadata          = limits.metadata },
                                               working.clone(),
                                               { .extra_planes = false });
    if (decoded.is_err()) return Err(Error::Jxl(decoded.unwrap_err()));
    return Ok(decoded.unwrap());
#endif
}

auto jxl_info(const JxlStream& decoder, Access access) -> ImageInfo {
#if LITO_FEAT_LIBJXL
    auto info   = decoder.info();
    info.access = access;
    return info;
#else
    const auto& h = decoder.info();
    return { h.width,
             h.height,
             h.pixel_format(),
             Format::Jxl,
             access,
             false,
             { h.is_srgb(),
               decoder.original_icc().is_some(),
               ! h.is_srgb() && decoder.pixel_icc().is_none(),
               h.animation.is_some() } };
#endif
}

#if ! LITO_FEAT_LIBJXL
class JxlSource : public ProducerDefaults {
    lijxl::Decoder decoder_;
    bool           allowed_, ready_ {};

public:
    JxlSource(lijxl::Decoder decoder, bool allowed)
        : decoder_(rstd::move(decoder)), allowed_(allowed) {}
    auto status() const -> ProducerStatus {
        return { .image = jxl_info(decoder_, ready_ ? Access::Random : Access::Materialize) };
    }
    auto finish() -> ImageResult<empty> {
        if (! allowed_) return Err(Error::UnsupportedAccess());
        if (! ready_) {
            auto frame = decoder_.prepare_frame();
            if (frame.is_err()) return Err(Error::Jxl(frame.unwrap_err()));
            if (frame->is_none()) return Err(Error::InvalidState());
            ready_ = true;
        }
        return Ok(empty {});
    }
    auto prepare(Rect rect, licolor::PixelViewMut destination) -> ImageResult<empty> {
        auto ready = finish();
        if (ready.is_err()) return ready;
        auto result = decoder_.read_region(rect.x, rect.y, destination);
        if (result.is_err()) return Err(Error::Jxl(result.unwrap_err()));
        return Ok(empty {});
    }
    auto take_pixels(usize limit, const SharedAllocator& output)
        -> ImageResult<Option<licolor::PixelBuffer>> {
        if (! allowed_) return Err(Error::UnsupportedAccess());
        if (ready_) return Ok(Option<licolor::PixelBuffer> {});
        const auto& h     = decoder_.info();
        auto        bytes = raster_bytes(h.width, h.height, h.pixel_format());
        if (bytes.is_none() || *bytes > limit) return Err(Error::LimitExceeded());
        auto result = decoder_.next_frame(output.clone());
        if (result.is_err()) return Err(Error::Jxl(result.unwrap_err()));
        if (result->is_none()) return Err(Error::InvalidState());
        return Ok(Some(rstd::move(result.unwrap().unwrap().pixels)));
    }
};

#endif

auto read_animation_frame(JxlStream&              decoder,
                          Format                  format,
                          Limits                  limits,
                          const DecodeAllocators& allocators)
    -> ImageResult<Option<AnimationFrame>> {
    auto decoded = decoder.next_frame(allocators.pixels.clone());
#if LITO_FEAT_LIBJXL
    if (decoded.is_err()) return Err(decoded.unwrap_err());
#else
    if (decoded.is_err()) return Err(Error::Jxl(decoded.unwrap_err()));
#endif
    if (decoded->is_none()) return Ok(Option<AnimationFrame> {});
    auto        data = decoded.unwrap().unwrap();
    const auto& h    = decoder.info();
#if LITO_FEAT_LIBJXL
    const auto delay_ms = data.delay_ms;
#else
    auto delay = h.animation->milliseconds(data.info.duration);
    if (delay.is_err()) return Err(Error::Jxl(delay.unwrap_err()));
    const auto delay_ms = delay.unwrap();
#endif
    auto image = PipelineAccess::image(rstd::move(data.pixels), format, limits, allocators.clone());
    if (image.is_err()) return Err(image.unwrap_err());
    return Ok(Some(AnimationFrame {
        image.unwrap(), { {}, {}, h.width, h.height }, delay_ms, Disposal::Keep }));
}
#endif

#if LITO_FEAT_GIF || LITO_FEAT_WEBP
template<typename Decoder, typename... Args>
auto open_prefixed_decoder(BufferedSource reader, Limits limits, Args&&... args)
    -> ImageResult<Decoder> {
    array<u8, 12> saved {};
    const auto    buffered = reader.buffer();
    const auto    count    = buffered.len();
    rstd::slice_::copy_from_slice(saved.as_mut_slice().subslice(usize(), count), buffered);
    auto opened = Decoder::open_with_prefix(
        rstd::move(reader).into_inner(),
        saved.as_slice().subslice(usize(), count),
        { limits.max_input_bytes, limits.max_raster_bytes, limits.metadata },
        limits.max_working_bytes,
        rstd::forward<Args>(args)...);
    if (opened.is_err()) return Err(source_error(opened.unwrap_err()));
    return Ok(opened.unwrap());
}

#if LITO_FEAT_GIF
auto animation_disposal(ligif::Disposal disposal) noexcept -> Disposal {
    switch (disposal) {
    case ligif::Disposal::Unspecified: return Disposal::Unspecified;
    case ligif::Disposal::Keep: return Disposal::Keep;
    case ligif::Disposal::Background: return Disposal::Background;
    case ligif::Disposal::Previous: return Disposal::Previous;
    }
    return Disposal::Unspecified;
}
#endif

#if LITO_FEAT_WEBP
auto animation_disposal(liwebp::Disposal disposal) noexcept -> Disposal {
    return disposal == liwebp::Disposal::Background ? Disposal::Background : Disposal::Keep;
}
#endif

template<typename Decoder>
auto read_animation_frame(Decoder&                decoder,
                          Format                  format,
                          Limits                  limits,
                          const DecodeAllocators& allocators)
    -> ImageResult<Option<AnimationFrame>> {
    auto decoded = decoder.next_frame(allocators.pixels.clone());
    if (decoded.is_err()) return Err(source_error(decoded.unwrap_err()));
    auto frame = decoded.unwrap();
    if (frame.is_none()) return Ok(Option<AnimationFrame> {});

    auto       data     = frame.unwrap();
    const auto metadata = data.info;
    auto image = PipelineAccess::image(rstd::move(data.pixels), format, limits, allocators.clone());
    if (image.is_err()) return Err(image.unwrap_err());
    return Ok(Option<AnimationFrame>(
        Some(AnimationFrame { image.unwrap(),
                              { metadata.left, metadata.top, metadata.width, metadata.height },
                              metadata.delay_ms,
                              animation_disposal(metadata.disposal) })));
}
#endif
} // namespace

#if LITO_FEAT_GIF || LITO_FEAT_WEBP || LITO_FEAT_JXL
Animation::Animation(Decoder decoder, Limits limits, DecodeAllocators allocators) noexcept
    : decoder_(Some(rstd::move(decoder))), limits_(limits), allocators_(rstd::move(allocators)) {
}
Animation::Animation(Animation&& other) noexcept
    : decoder_(other.decoder_.take()),
      limits_(other.limits_),
      allocators_(rstd::move(other.allocators_)) {
}
auto Animation::operator=(Animation&& other) noexcept -> Animation& {
    if (this != &other) {
        decoder_    = other.decoder_.take();
        limits_     = other.limits_;
        allocators_ = rstd::move(other.allocators_);
    }
    return *this;
}
#else
Animation::Animation(Animation&&) noexcept                    = default;
auto Animation::operator=(Animation&&) noexcept -> Animation& = default;
#endif
Animation::~Animation() = default;

auto Animation::open(slice<u8> bytes, Limits limits, DecodeAllocators allocators)
    -> ImageResult<Animation> {
    if (bytes.len() > limits.max_input_bytes) return Err(Error::LimitExceeded());
    return open(rstd::io::Cursor(bytes), limits, rstd::move(allocators));
}

auto Animation::open(Box<dyn<rstd::io::Read>, SharedAllocator> input,
                     Limits                                    limits,
                     DecodeAllocators allocators) -> ImageResult<Animation> {
    if (limits.max_input_bytes == usize()) return Err(Error::LimitExceeded());
#if LITO_FEAT_GIF || LITO_FEAT_WEBP || LITO_FEAT_JXL
    auto made = make_buffered_source(rstd::move(input), limits, allocators.working);
    if (made.is_err()) return Err(made.unwrap_err());
    auto reader = made.unwrap();
#if LITO_FEAT_GIF
    auto peeked = reader.peek_prefix(rstd::min(image_prefix_bytes, limits.max_input_bytes));
    if (peeked.is_err()) return Err(Error::Io(peeked.unwrap_err()));
    if (ligif::matches_signature(peeked.unwrap())) {
        if (! limits.allow_full_decode_fallback) return Err(Error::UnsupportedAccess());
        auto opened = open_prefixed_decoder<ligif::StreamDecoder>(
            rstd::move(reader), limits, allocators.working.clone());
        if (opened.is_err()) return Err(opened.unwrap_err());
        auto decoder = opened.unwrap().into_animation();
        if (decoder.is_err()) return Err(source_error(decoder.unwrap_err()));
        return Ok(Animation(
            Decoder::with<Format::Gif>(decoder.unwrap()), limits, rstd::move(allocators)));
    }
#endif
#if LITO_FEAT_WEBP || LITO_FEAT_JXL
    const auto request     = rstd::min(source_prefix_bytes, limits.max_input_bytes);
    auto       peeked_long = reader.peek_prefix(request);
    if (peeked_long.is_err()) return Err(Error::Io(peeked_long.unwrap_err()));
    const auto prefix = peeked_long.unwrap();
#if LITO_FEAT_JXL
    if (matches_jxl(prefix)) {
        if (! limits.allow_full_decode_fallback) return Err(Error::UnsupportedAccess());
        auto opened = open_jxl(rstd::move(reader), limits, allocators.working);
        if (opened.is_err()) return Err(opened.unwrap_err());
        if (! jxl_info(*opened, Access::Random).metadata.animated)
            return Err(Error::UnsupportedAccess());
        return Ok(
            Animation(Decoder::with<Format::Jxl>(opened.unwrap()), limits, rstd::move(allocators)));
    }
#endif
#if LITO_FEAT_WEBP
    if (liwebp::matches_signature(prefix)) {
        if (! limits.allow_full_decode_fallback) return Err(Error::UnsupportedAccess());
        auto opened = open_prefixed_decoder<liwebp::AnimationDecoder>(
            rstd::move(reader), limits, allocators.working.clone());
        if (opened.is_err()) return Err(opened.unwrap_err());
        return Ok(Animation(
            Decoder::with<Format::Webp>(opened.unwrap()), limits, rstd::move(allocators)));
    }
#endif
    if (request < source_prefix_bytes && prefix.len() == request)
        return Err(Error::LimitExceeded());
#endif
#endif
    return Err(Error::UnknownFormat());
}

auto Animation::info() const noexcept -> ImageInfo {
#if LITO_FEAT_GIF || LITO_FEAT_WEBP || LITO_FEAT_JXL
    if (decoder_.is_some()) {
        return decoder_->visit(
            []<auto format>(rstd::choice_tag<format>, const auto& decoder) -> ImageInfo {
#if LITO_FEAT_JXL
                if constexpr (format == Format::Jxl)
                    return jxl_info(decoder, Access::Random);
                else
#endif
                {
                    const auto header = decoder.info();
                    return { header.width,
                             header.height,
                             header.pixel_format(),
                             format,
                             Access::Random,
                             false,
                             { .animated = format == Format::Webp } };
                }
            });
    }
#endif
    return {};
}

auto Animation::loop_count() const noexcept -> u32 {
#if LITO_FEAT_GIF || LITO_FEAT_WEBP || LITO_FEAT_JXL
    if (decoder_.is_some())
        return decoder_->visit([](auto, const auto& decoder) {
            return decoder.loop_count();
        });
#endif
    return u32(1);
}

auto Animation::next_frame() -> ImageResult<Option<AnimationFrame>> {
#if LITO_FEAT_GIF || LITO_FEAT_WEBP || LITO_FEAT_JXL
    if (decoder_.is_some()) {
        auto frame = decoder_->visit_mut([&]<auto format>(rstd::choice_tag<format>, auto& decoder) {
            return read_animation_frame(decoder, format, limits_, allocators_);
        });
        if (frame.is_err()) decoder_ = None();
        return frame;
    }
#endif
    return Err(Error::InvalidState());
}

auto open_source(Box<dyn<rstd::io::Read>, rstd::alloc::SharedAllocator> input,
                 Limits                                                 limits,
                 const SharedAllocator&                                 working,
                 Option<rstd::io::ReadRange> range) -> ImageResult<Producer> {
    if (limits.max_input_bytes == usize()) return Err(Error::LimitExceeded());
#if LITO_FEAT_PNG || LITO_FEAT_JPEG || LITO_FEAT_BMP || LITO_FEAT_GIF || LITO_FEAT_WEBP || \
    LITO_FEAT_JXL
    auto made = make_buffered_source(rstd::move(input), limits, working);
    if (made.is_err()) return Err(made.unwrap_err());
    auto reader = made.unwrap();
    auto peeked = reader.peek_prefix(rstd::min(image_prefix_bytes, limits.max_input_bytes));
    if (peeked.is_err()) return Err(Error::Io(peeked.unwrap_err()));
    [[maybe_unused]]
    const auto prefix = peeked.unwrap();

#if LITO_FEAT_PNG || LITO_FEAT_JPEG
    Option<Format> format;
#if LITO_FEAT_PNG
    if (lipng::matches_signature(prefix)) format = Some(Format::Png);
#endif
#if LITO_FEAT_JPEG
    if (lijpeg::matches_signature(prefix)) format = Some(Format::Jpeg);
#endif
    if (format.is_some()) {
        if (limits.account_fixed_working_bytes) limits.max_working_bytes -= reader.capacity();
        auto buffered = Box<dyn<rstd::io::Read>, SharedAllocator>::try_make_in(working.clone(),
                                                                               rstd::move(reader));
        if (buffered.is_err()) return Err(Error::Allocation());
        return open_codec_source(buffered.unwrap(), *format, limits, working);
    }
#endif
    if (limits.png_jpeg_only) return Err(Error::UnknownFormat());

#if LITO_FEAT_BMP
    if (matches_bmp_signature(prefix)) {
        array<u8, 8> saved {};
        const auto   count = prefix.len();
        rstd::slice_::copy_from_slice(saved.as_mut_slice().subslice(usize(), count), prefix);
        return open_bmp(rstd::move(reader).into_inner(),
                        saved.as_slice().subslice(usize(), count),
                        rstd::move(range),
                        limits,
                        working);
    }
#endif
#if LITO_FEAT_GIF
    if (ligif::matches_signature(prefix)) {
        if (! limits.allow_gif_first_frame) return Err(Error::UnsupportedAccess());
        auto opened = open_prefixed_decoder<ligif::StreamDecoder>(
            rstd::move(reader), limits, working.clone());
        if (opened.is_err()) return Err(opened.unwrap_err());
        const auto& h = opened->info();
        ImageInfo   info { h.width, h.height, h.pixel_format(), Format::Gif, Access::Materialize };
        return make_producer<MaterializedSource<ligif::StreamDecoder>>(
            working, opened.unwrap(), info, limits.allow_full_decode_fallback, working.clone());
    }
#endif
#if LITO_FEAT_WEBP || LITO_FEAT_JXL
    const auto request     = rstd::min(source_prefix_bytes, limits.max_input_bytes);
    auto       peeked_long = reader.peek_prefix(request);
    if (peeked_long.is_err()) return Err(Error::Io(peeked_long.unwrap_err()));
    const auto long_prefix = peeked_long.unwrap();
#if LITO_FEAT_JXL
    if (matches_jxl(long_prefix)) {
        auto opened = open_jxl(rstd::move(reader), limits, working);
        if (opened.is_err()) return Err(opened.unwrap_err());
#if LITO_FEAT_LIBJXL
        auto info = jxl_info(*opened, Access::Materialize);
        return make_producer<MaterializedSource<JxlStream>>(
            working, opened.unwrap(), info, limits.allow_full_decode_fallback, working.clone());
#else
        return make_producer<JxlSource>(
            working, opened.unwrap(), limits.allow_full_decode_fallback);
#endif
    }
#endif
#if LITO_FEAT_WEBP
    if (liwebp::matches_signature(long_prefix)) {
        auto opened = open_prefixed_decoder<liwebp::StreamDecoder>(
            rstd::move(reader), limits, working.clone());
        if (opened.is_err()) return Err(opened.unwrap_err());
        return make_producer<CodecSource<liwebp::StreamDecoder>>(
            working, opened.unwrap(), limits, working.clone());
    }
#endif
    if (request < source_prefix_bytes && long_prefix.len() == request)
        return Err(Error::LimitExceeded());
#endif
#endif
    return Err(Error::UnknownFormat());
}

auto open_codec_source(Box<dyn<rstd::io::Read>, rstd::alloc::SharedAllocator> input,
                       Format                                                 format,
                       Limits                                                 limits,
                       const SharedAllocator& working) -> ImageResult<Producer> {
#if LITO_FEAT_PNG
    if (format == Format::Png) {
        auto opened = lipng::StreamDecoder::open(
            rstd::move(input),
            { .max_input_bytes             = limits.max_input_bytes,
              .max_image_bytes             = limits.max_png_image_bytes,
              .max_chunks                  = limits.max_png_chunks,
              .inspect_animation           = true,
              .account_fixed_working_bytes = limits.account_fixed_working_bytes,
              .metadata                    = limits.metadata },
            limits.max_working_bytes,
            working.clone());
        if (opened.is_err()) return Err(source_error(opened.unwrap_err()));
        return make_producer<CodecSource<lipng::StreamDecoder>>(
            working, opened.unwrap(), limits, working.clone());
    }
#endif
#if LITO_FEAT_JPEG
    if (format == Format::Jpeg) {
        auto opened = lijpeg::StreamDecoder::open(
            rstd::move(input),
            { .max_input_bytes             = limits.max_input_bytes,
              .max_coefficient_bytes       = limits.max_jpeg_coefficient_bytes,
              .max_output_bytes            = limits.max_raster_bytes,
              .require_eof                 = limits.require_jpeg_eof,
              .account_fixed_working_bytes = limits.account_fixed_working_bytes,
              .metadata                    = limits.metadata },
            limits.max_working_bytes,
            working.clone());
        if (opened.is_err()) return Err(source_error(opened.unwrap_err()));
        return make_producer<CodecSource<lijpeg::StreamDecoder>>(
            working, opened.unwrap(), limits, working.clone());
    }
#endif
    return Err(Error::UnsupportedFormat(format));
}
} // namespace liimage
