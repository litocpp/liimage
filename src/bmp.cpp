module liimage;

using namespace rstd::prelude;

namespace liimage
{
namespace io = rstd::io;

template<typename Reader>
auto discard_bmp_bytes(Reader& reader, u64 count) -> io::Result<empty> {
    array<u8, 512> scratch {};
    while (count != u64()) {
        const auto chunk = rstd::min(count, u64(512));
        auto       read  = io::read_exact(
            reader, scratch.as_mut_slice().subslice(usize(), usize(chunk.to_primitive())));
        if (read.is_err()) return read;
        count -= chunk;
    }
    return Ok(empty {});
}

template<typename Reader>
struct BmpPayloadInput {
    Reader input;
    u64    skip, remaining;
    bool   exact;
};
} // namespace liimage

namespace rstd
{
template<typename Reader>
struct Impl<io::Read, liimage::BmpPayloadInput<Reader>>
    : DefaultInImpl<io::Read, liimage::BmpPayloadInput<Reader>> {
    auto read(mut_ref<u8[]> output) -> io::Result<usize> {
        auto& source = this->self();
        if (output.is_empty() || source.remaining == u64()) return Ok(usize());
        if (source.skip != u64()) {
            auto skipped = liimage::discard_bmp_bytes(source.input, source.skip);
            if (skipped.is_err()) return Err(skipped.unwrap_err());
            source.skip = u64();
        }
        const auto size =
            usize(rstd::min(source.remaining, u64(output.len().to_primitive())).to_primitive());
        auto read = rstd::as<io::Read>(source.input).read(output.subslice(usize(), size));
        if (read.is_err()) return read;
        const auto count = read.unwrap();
        if (count > size) return Err(io::Error::from_kind({ io::ErrorKind::InvalidData }));
        if (count == usize() && source.exact)
            return Err(io::Error::from_kind({ io::ErrorKind::UnexpectedEof }));
        source.remaining -= u64(count.to_primitive());
        return Ok(count);
    }
};
} // namespace rstd

namespace liimage
{
auto read_bmp_bytes(Box<dyn<io::Read>, rstd::alloc::SharedAllocator>& reader, mut_ref<u8[]> output)
    -> ImageResult<empty> {
    auto result = io::read_exact(reader, output);
    if (result.is_err()) return Err(Error::Io(result.unwrap_err()));
    return Ok(empty {});
}

namespace
{
auto unexpected_eof() -> Error {
    return Error::Io(io::Error::from_kind({ io::ErrorKind::UnexpectedEof }));
}

auto drain_payload(Box<dyn<io::Read>, rstd::alloc::SharedAllocator>& input) -> ImageResult<empty> {
    array<u8, 512> scratch {};
    while (true) {
        auto ready = input->read(scratch.as_mut_slice());
        if (ready.is_err()) {
            auto error = ready.unwrap_err();
            if (error.kind() == io::ErrorKind { io::ErrorKind::Interrupted }) continue;
            return Err(Error::Io(rstd::move(error)));
        }
        if (ready.unwrap() == usize()) return Ok(empty {});
    }
}

auto bmp_payload(const Bitmap&                                    bitmap,
                 Box<dyn<io::Read>, rstd::alloc::SharedAllocator> input,
                 Option<io::ReadRange>                            range,
                 Limits                                           limits,
                 u64                                              position,
                 const SharedAllocator&                           working)
    -> ImageResult<Box<dyn<io::Read>, SharedAllocator>> {
    const bool exact = bitmap.payload_end != u64();
    const auto end   = exact             ? bitmap.payload_end
                       : range.is_some() ? range->len()
                                         : u64(limits.max_input_bytes.to_primitive());
    if (end < bitmap.pixel_offset) return Err(unexpected_eof());
    const auto count = end - bitmap.pixel_offset;
    if (range.is_some()) {
        auto body = range->subrange(bitmap.pixel_offset, count);
        if (body.is_err()) return Err(Error::Io(body.unwrap_err()));
        auto boxed = Box<dyn<io::Read>, SharedAllocator>::try_make_in(
            working.clone(), BmpPayloadInput { body.unwrap().into_reader(), u64(), count, exact });
        if (boxed.is_err()) return Err(Error::Allocation());
        return Ok(boxed.unwrap());
    }
    auto boxed = Box<dyn<io::Read>, SharedAllocator>::try_make_in(
        working.clone(),
        BmpPayloadInput { rstd::move(input), bitmap.pixel_offset - position, count, exact });
    if (boxed.is_err()) return Err(Error::Allocation());
    return Ok(boxed.unwrap());
}

struct EmbeddedBmp : ProducerDefaults {
    Producer codec;

    explicit EmbeddedBmp(Producer codec): codec(rstd::move(codec)) {}

    auto status() const -> ProducerStatus {
        auto info         = codec->status();
        info.image.format = Format::Bmp;
        return info;
    }
    auto prepare(Rect rect, licolor::PixelViewMut output) -> ImageResult<empty> {
        return codec->prepare(rect, output);
    }
    auto finish() -> ImageResult<empty> { return codec->finish(); }
    auto shrink_on_load(u32 width, u32 height) -> ImageResult<empty> {
        return codec->shrink_on_load(width, height);
    }
    auto take_pixels(usize limit, const SharedAllocator& output)
        -> ImageResult<Option<licolor::PixelBuffer>> {
        return codec->take_pixels(limit, output);
    }
};

class BmpProducer : public ProducerDefaults {
    Bitmap                                                   bitmap_;
    Limits                                                   limits_;
    SharedAllocator                                          working_;
    Option<io::ReadRange>                                    range_;
    Option<Box<dyn<io::Read>, rstd::alloc::SharedAllocator>> stream_;
    Option<licolor::PixelBuffer>                             pixels_;
    u64                                                      position_;
    u32                                                      next_row_ {};

    auto skip_to(u64 offset) -> ImageResult<empty> {
        if (position_ >= offset) return Ok(empty {});
        auto skipped = discard_bmp_bytes(*stream_, offset - position_);
        if (skipped.is_err()) return Err(Error::Io(skipped.unwrap_err()));
        position_ = offset;
        return Ok(empty {});
    }

    auto read_at(u64 offset, mut_ref<u8[]> output) -> ImageResult<empty> {
        const auto count = u64(output.len().to_primitive());
        if (range_.is_some()) {
            auto found = range_->subrange(offset, count);
            if (found.is_err()) return Err(Error::Io(found.unwrap_err()));
            auto input = found.unwrap().into_reader();
            auto read  = io::read_exact(input, output);
            if (read.is_err()) return Err(Error::Io(read.unwrap_err()));
            return Ok(empty {});
        }
        if (offset < position_) return Err(Error::UnsupportedAccess());
        auto skipped = skip_to(offset);
        if (skipped.is_err()) return skipped;
        auto read = read_bmp_bytes(*stream_, output);
        if (read.is_err()) return read;
        position_ += count;
        return Ok(empty {});
    }

    auto read_row(u32 x, u32 y, u32 width, mut_ref<u8[]> destination) -> ImageResult<empty> {
        const auto     bits         = bitmap_.bits;
        const unsigned group_pixels = bits < 8 ? 8 / bits : 1;
        const unsigned group_bytes  = bits > 8 ? bits / 8 : 1;
        const auto     batch_groups =
            rstd::min(usize(1024), limits_.max_working_bytes).to_primitive() / group_bytes;
        if (batch_groups == 0) return Err(Error::LimitExceeded());
        const auto file_y    = bitmap_.top_down ? y : bitmap_.info.height - u32(1) - y;
        u64        offset    = bitmap_.pixel_offset + u64(file_y.to_primitive()) * bitmap_.stride +
                               u64(x.to_primitive() / group_pixels) * u64(group_bytes);
        unsigned   skip      = x.to_primitive() % group_pixels;
        size_t     remaining = width.to_primitive();
        usize      written {};
        const auto has_alpha = bitmap_.info.pixel_format == licolor::PixelFormat::Rgba8;
        array<u8, 1024> scratch {};
        while (remaining != 0) {
            const auto groups =
                rstd::min(batch_groups, (remaining + skip + group_pixels - 1) / group_pixels);
            const auto bytes = usize(groups * group_bytes);
            auto       read  = read_at(offset, scratch.as_mut_slice().subslice(usize(), bytes));
            if (read.is_err()) return read;
            const auto source = scratch.as_slice().subslice(usize(), bytes);
            const auto pixels = rstd::min(remaining, groups * group_pixels - skip);
            for (size_t i = skip; i < pixels + skip; ++i) {
                if (bitmap_.color_count != 0) {
                    const auto packed = unsigned(source[usize(i / group_pixels)].to_primitive());
                    const auto index =
                        (packed >> (8 - bits * (i % group_pixels + 1))) & ((1u << bits) - 1);
                    if (index >= bitmap_.color_count) return Err(Error::InvalidBmp());
                    const auto color       = bitmap_.colors[usize(index)];
                    destination[written++] = color.red;
                    destination[written++] = color.green;
                    destination[written++] = color.blue;
                } else if (bitmap_.bgr) {
                    const auto at          = usize(i * group_bytes);
                    destination[written++] = source[at + usize(2)];
                    destination[written++] = source[at + usize(1)];
                    destination[written++] = source[at];
                } else {
                    const auto pixel = little_endian(source, usize(i * group_bytes), group_bytes);
                    for (unsigned c = 0; c < (has_alpha ? 4u : 3u); ++c)
                        destination[written++] = bitmap_.channels[usize(c)].sample(pixel);
                }
            }
            skip = 0;
            remaining -= pixels;
            offset += u64(bytes.to_primitive());
        }
        return Ok(empty {});
    }

    auto read_bottom_up(licolor::PixelBuffer& pixels) -> ImageResult<empty> {
        const auto info = bitmap_.info;
        for (auto y = info.height; y != u32();) {
            --y;
            auto row = pixels.view_mut().row(y);
            if (row.is_err()) return Err(pixel_error(row.unwrap_err()));
            auto read = read_row(u32(), y, info.width, row.unwrap());
            if (read.is_err()) return read;
        }
        return skip_to(bitmap_.file_end);
    }

    auto load(const SharedAllocator& output) -> ImageResult<empty> {
        if (pixels_.is_some()) return Ok(empty {});
        if (! limits_.allow_full_decode_fallback) return Err(Error::UnsupportedAccess());
        const auto info = bitmap_.info;
        auto       created =
            raster(info.width, info.height, info.pixel_format, limits_.max_raster_bytes, output);
        if (created.is_err()) return Err(created.unwrap_err());
        auto pixels = created.unwrap();
        if (bitmap_.encoding == BmpEncoding::Dib) {
            auto read = read_bottom_up(pixels);
            if (read.is_err()) return read;
        } else {
            auto read = decode_bmp_runs(
                bitmap_, *stream_, pixels.view_mut(), limits_.max_working_bytes, working_);
            if (read.is_err()) return read;
            if (bitmap_.payload_end != u64()) {
                auto done = drain_payload(*stream_);
                if (done.is_err()) return done;
            }
            stream_ = None();
        }
        pixels_             = Some(rstd::move(pixels));
        bitmap_.info.access = Access::Random;
        return Ok(empty {});
    }

public:
    BmpProducer(Bitmap                                           bitmap,
                Limits                                           limits,
                Option<io::ReadRange>                            range,
                Box<dyn<io::Read>, rstd::alloc::SharedAllocator> stream,
                u64                                              position,
                SharedAllocator                                  working)
        : bitmap_(bitmap),
          limits_(limits),
          working_(rstd::move(working)),
          range_(rstd::move(range)),
          position_(position) {
        if (range_.is_none()) {
            stream_             = Some(rstd::move(stream));
            bitmap_.info.access = bitmap_.encoding == BmpEncoding::Dib && bitmap_.top_down
                                      ? Access::ForwardRows
                                      : Access::Materialize;
        }
    }

    auto status() const -> ProducerStatus {
        return { .image = bitmap_.info, .first_row = next_row_ };
    }

    auto prepare(Rect rect, licolor::PixelViewMut destination) -> ImageResult<empty> {
        if (bitmap_.info.access == Access::Materialize) {
            auto ready = load(working_);
            if (ready.is_err()) return ready;
        }
        if (pixels_.is_some()) {
            auto ready = pixels_->view().subview(rect.x, rect.y, rect.width, rect.height);
            if (ready.is_err()) return Err(pixel_error(ready.unwrap_err()));
            return copy_rows(ready.unwrap(), destination);
        }
        const auto sequential = bitmap_.info.access == Access::ForwardRows;
        if (sequential &&
            (rect.x != u32() || rect.width != bitmap_.info.width || rect.y < next_row_))
            return Err(Error::UnsupportedAccess());
        for (u32 y {}; y < rect.height; ++y) {
            auto row = destination.row(y);
            if (row.is_err()) return Err(pixel_error(row.unwrap_err()));
            auto ready = read_row(rect.x, rect.y + y, rect.width, row.unwrap());
            if (ready.is_err()) return ready;
            if (sequential) next_row_ = rect.y + y + u32(1);
        }
        return Ok(empty {});
    }

    auto finish() -> ImageResult<empty> {
        if (bitmap_.encoding != BmpEncoding::Dib) return load(working_);
        if (range_.is_some()) {
            array<u8, 1> tail {};
            return read_at(bitmap_.file_end - u64(1), tail.as_mut_slice());
        }
        return skip_to(bitmap_.file_end);
    }

    auto take_pixels(usize limit, const SharedAllocator& output)
        -> ImageResult<Option<licolor::PixelBuffer>> {
        if (bitmap_.info.access == Access::Materialize) {
            auto ready = load(output);
            if (ready.is_err()) return Err(ready.unwrap_err());
        }
        if (pixels_.is_some() && pixels_->bytes().len() > limit) return Err(Error::LimitExceeded());
        return Ok(pixels_.take());
    }
};
} // namespace

auto matches_bmp_signature(slice<u8> prefix) noexcept -> bool {
    return prefix.len() >= usize(2) && prefix[usize(0)] == u8('B') && prefix[usize(1)] == u8('M');
}

auto open_bmp(Box<dyn<io::Read>, rstd::alloc::SharedAllocator> input,
              slice<u8>                                        prefix,
              Option<io::ReadRange>                            range,
              Limits                                           limits,
              const SharedAllocator&                           working) -> ImageResult<Producer> {
    u64  position {};
    auto parsed = read_bitmap(input, prefix, u64(limits.max_input_bytes.to_primitive()), position);
    if (parsed.is_err()) return Err(parsed.unwrap_err());
    auto bitmap = parsed.unwrap();
    if (range.is_some() && bitmap.file_end > range->len()) return Err(unexpected_eof());
    if (bitmap.encoding != BmpEncoding::Dib) {
        auto payload =
            bmp_payload(bitmap, rstd::move(input), rstd::move(range), limits, position, working);
        if (payload.is_err()) return Err(payload.unwrap_err());
        if (bitmap.encoding == BmpEncoding::Png || bitmap.encoding == BmpEncoding::Jpeg) {
            const auto format = bitmap.encoding == BmpEncoding::Png ? Format::Png : Format::Jpeg;
            auto       opened = open_codec_source(payload.unwrap(), format, limits, working);
            if (opened.is_err()) return Err(opened.unwrap_err());
            auto       codec = opened.unwrap();
            const auto info  = codec->status().image;
            if (info.width != bitmap.info.width || info.height != bitmap.info.height)
                return Err(Error::InvalidBmp());
            return make_producer<EmbeddedBmp>(working, rstd::move(codec));
        }
        return make_producer<BmpProducer>(working,
                                          bitmap,
                                          limits,
                                          Option<io::ReadRange> {},
                                          payload.unwrap(),
                                          u64(),
                                          working.clone());
    }
    return make_producer<BmpProducer>(
        working, bitmap, limits, rstd::move(range), rstd::move(input), position, working.clone());
}
} // namespace liimage
