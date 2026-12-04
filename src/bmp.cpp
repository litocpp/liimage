module liimage;

using namespace rstd::prelude;

namespace liimage
{
namespace
{
namespace io = rstd::io;

struct Channel {
    unsigned shift {}, maximum {};

    auto sample(unsigned pixel) const noexcept -> byte {
        const auto value  = (pixel >> shift) & maximum;
        auto       scaled = (rstd::uint64_t(value) * 255 + maximum / 2) / maximum;
        return static_cast<byte>(scaled);
    }
};

struct Color {
    byte red {}, green {}, blue {};
};

struct Bitmap {
    ImageInfo info;
    u64       pixel_offset, stride, file_end;
    unsigned  bits {}, color_count {};
    bool      top_down {}, bgr {};
    Channel   channels[4] {};
    Color     colors[256] {};
};

auto little_endian(const byte* bytes, unsigned count) noexcept -> unsigned {
    unsigned value = 0;
    for (unsigned i = 0; i < count; ++i) value |= unsigned(bytes[i]) << (i * 8);
    return value;
}

auto read_bytes(Box<dyn<io::Read>>& reader, mut_ref<u8[]> output) -> ImageResult<empty> {
    auto result = io::read_exact(reader, output);
    if (result.is_err()) return Err(Error::Io(result.unwrap_err()));
    return Ok(empty {});
}

auto unexpected_eof() -> Error {
    return Error::Io(io::Error::from_kind({ io::ErrorKind::UnexpectedEof }));
}

auto read_bitmap(Box<dyn<io::Read>>& reader, slice<u8> prefix, u64 limit, u64& position)
    -> ImageResult<Bitmap> {
    constexpr usize fixed_prefix(18);
    if (limit < u64(fixed_prefix.to_primitive())) return Err(Error::LimitExceeded());
    array<u8, 138> bytes {};
    rstd::mem::memcpy(bytes.as_mut_slice().as_raw_ptr(), prefix.as_raw_ptr(), prefix.len());
    auto read = read_bytes(
        reader, bytes.as_mut_slice().subslice(prefix.len(), fixed_prefix - prefix.len()));
    if (read.is_err()) return Err(read.unwrap_err());
    const auto* data     = bytes.as_slice().as_raw_ptr();
    const auto  dib_size = little_endian(data + 14, 4);
    if (dib_size != 40 && dib_size != 52 && dib_size != 56 && dib_size != 108 && dib_size != 124)
        return Err(Error::UnsupportedBmp());
    const auto header_end = usize(14 + dib_size);
    const auto data_start = u64(little_endian(data + 10, 4));
    if (data_start < u64(header_end.to_primitive())) return Err(Error::InvalidBmp());
    if (data_start > limit) return Err(Error::LimitExceeded());
    read =
        read_bytes(reader, bytes.as_mut_slice().subslice(fixed_prefix, header_end - fixed_prefix));
    if (read.is_err()) return Err(read.unwrap_err());
    position = u64(header_end.to_primitive());

    const auto width         = static_cast<rstd::int32_t>(little_endian(data + 18, 4));
    const auto signed_height = static_cast<rstd::int32_t>(little_endian(data + 22, 4));
    const auto bits          = little_endian(data + 28, 2);
    const auto compression   = little_endian(data + 30, 4);
    const bool masks         = compression == 3 || compression == 6;
    if (width <= 0 || signed_height == 0 || little_endian(data + 26, 2) != 1)
        return Err(Error::InvalidBmp());
    if (compression != 0 && ! masks) return Err(Error::UnsupportedBmp());
    if (masks ? bits != 16 && bits != 32
              : bits != 1 && bits != 4 && bits != 8 && bits != 16 && bits != 24 && bits != 32)
        return Err(Error::UnsupportedBmp());

    Bitmap bmp {};
    bmp.top_down      = signed_height < 0;
    const auto height = bmp.top_down ? -rstd::int64_t(signed_height) : rstd::int64_t(signed_height);
    bmp.info          = { u32(width), u32(height), licolor::PixelFormat::Rgb8, Format::Bmp };
    bmp.bits          = bits;
    bmp.pixel_offset  = data_start;
    bmp.stride        = ((u64(width) * u64(bits) + u64(31)) / u64(32)) * u64(4);
    const auto pixel_end = data_start + bmp.stride * u64(height);
    const auto declared  = u64(little_endian(data + 2, 4));
    if (declared != u64() && declared < pixel_end) return Err(Error::InvalidBmp());
    bmp.file_end = declared == u64() ? pixel_end : declared;
    if (bmp.file_end > limit) return Err(Error::LimitExceeded());

    if (bits <= 8) {
        const auto declared_colors = little_endian(data + 46, 4);
        const auto max_colors      = 1u << bits;
        bmp.color_count            = declared_colors == 0 ? max_colors : declared_colors;
        if (bmp.color_count > max_colors || u64(bmp.color_count * 4) > data_start - position)
            return Err(Error::InvalidBmp());
        array<u8, 1024> table {};
        auto entries = table.as_mut_slice().subslice(usize(), usize(bmp.color_count * 4));
        read         = read_bytes(reader, entries);
        if (read.is_err()) return Err(read.unwrap_err());
        const auto* p = table.as_slice().as_raw_ptr();
        for (unsigned i = 0; i < bmp.color_count; ++i, p += 4) bmp.colors[i] = { p[2], p[1], p[0] };
        position += u64(bmp.color_count * 4);
        return Ok(bmp);
    }

    unsigned values[4] { 0xff0000, 0x00ff00, 0x0000ff, 0 };
    if (bits == 16) {
        values[0] = 0x7c00;
        values[1] = 0x03e0;
        values[2] = 0x001f;
    }
    if (masks) {
        array<u8, 16> external {};
        unsigned      count  = dib_size >= 56 ? 4 : 3;
        const byte*   fields = data + 54;
        if (dib_size == 40) {
            count           = compression == 6 ? 4 : 3;
            const auto size = usize(count * 4);
            if (u64(size.to_primitive()) > data_start - position) return Err(Error::InvalidBmp());
            read = read_bytes(reader, external.as_mut_slice().subslice(usize(), size));
            if (read.is_err()) return Err(read.unwrap_err());
            fields = external.as_slice().as_raw_ptr();
            position += u64(size.to_primitive());
        }
        for (unsigned i = 0; i < count; ++i) values[i] = little_endian(fields + 4 * i, 4);
        if (compression == 6 && values[3] == 0) return Err(Error::InvalidBmp());
    } else if (dib_size >= 108 && (bits == 16 || bits == 32)) {
        values[3] = little_endian(data + 66, 4);
    }

    unsigned used = 0;
    for (unsigned i = 0; i < 4; ++i) {
        const auto mask = values[i];
        if (i == 3 && mask == 0) break;
        if (mask == 0 || (used & mask) != 0 || (rstd::uint64_t(mask) >> bits) != 0)
            return Err(Error::InvalidBmp());
        const auto shift   = unsigned(__builtin_ctz(mask));
        const auto maximum = mask >> shift;
        if ((maximum & (maximum + 1)) != 0) return Err(Error::InvalidBmp());
        bmp.channels[i] = { shift, maximum };
        used |= mask;
    }
    if (values[3] != 0) bmp.info.pixel_format = licolor::PixelFormat::Rgba8;
    bmp.bgr = bits >= 24 && ! masks && values[3] == 0;
    return Ok(bmp);
}

class BmpProducer : public ProducerDefaults {
    Bitmap                       bitmap_;
    Limits                       limits_;
    Option<io::ReadRange>        range_;
    Option<Box<dyn<io::Read>>>   stream_;
    Option<licolor::PixelBuffer> pixels_;
    u64                          position_;
    u32                          next_row_ {};

    auto skip_to(u64 offset) -> ImageResult<empty> {
        array<u8, 512> scratch {};
        while (position_ < offset) {
            const auto count   = rstd::min(offset - position_, u64(512));
            auto       skipped = read_bytes(
                *stream_, scratch.as_mut_slice().subslice(usize(), usize(count.to_primitive())));
            if (skipped.is_err()) return skipped;
            position_ += count;
        }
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
        auto read = read_bytes(*stream_, output);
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
        auto*      output    = destination.as_raw_ptr();
        const auto has_alpha = bitmap_.info.pixel_format == licolor::PixelFormat::Rgba8;
        array<u8, 1024> scratch {};
        while (remaining != 0) {
            const auto groups =
                rstd::min(batch_groups, (remaining + skip + group_pixels - 1) / group_pixels);
            const auto bytes = usize(groups * group_bytes);
            auto       read  = read_at(offset, scratch.as_mut_slice().subslice(usize(), bytes));
            if (read.is_err()) return read;
            const auto* source = scratch.as_slice().as_raw_ptr();
            const auto  pixels = rstd::min(remaining, groups * group_pixels - skip);
            for (size_t i = skip; i < pixels + skip; ++i) {
                if (bitmap_.color_count != 0) {
                    const auto packed = unsigned(source[i / group_pixels]);
                    const auto index =
                        (packed >> (8 - bits * (i % group_pixels + 1))) & ((1u << bits) - 1);
                    if (index >= bitmap_.color_count) return Err(Error::InvalidBmp());
                    const auto color = bitmap_.colors[index];
                    *output++        = color.red;
                    *output++        = color.green;
                    *output++        = color.blue;
                } else if (bitmap_.bgr) {
                    const auto* pixel = source + i * group_bytes;
                    *output++         = pixel[2];
                    *output++         = pixel[1];
                    *output++         = pixel[0];
                } else {
                    const auto pixel = little_endian(source + i * group_bytes, group_bytes);
                    for (unsigned c = 0; c < (has_alpha ? 4u : 3u); ++c)
                        *output++ = bitmap_.channels[c].sample(pixel);
                }
            }
            skip = 0;
            remaining -= pixels;
            offset += u64(bytes.to_primitive());
        }
        return Ok(empty {});
    }

    auto load() -> ImageResult<empty> {
        if (pixels_.is_some()) return Ok(empty {});
        if (! limits_.allow_full_decode_fallback) return Err(Error::UnsupportedAccess());
        const auto info = bitmap_.info;
        auto created = raster(info.width, info.height, info.pixel_format, limits_.max_raster_bytes);
        if (created.is_err()) return Err(created.unwrap_err());
        auto pixels = created.unwrap();
        for (auto y = info.height; y != u32();) {
            --y;
            auto row = pixels.view_mut().row(y);
            if (row.is_err()) return Err(pixel_error(row.unwrap_err()));
            auto read = read_row(u32(), y, info.width, row.unwrap());
            if (read.is_err()) return read;
        }
        auto done = skip_to(bitmap_.file_end);
        if (done.is_err()) return done;
        pixels_             = Some(rstd::move(pixels));
        bitmap_.info.access = Access::Random;
        return Ok(empty {});
    }

public:
    BmpProducer(Bitmap                bitmap,
                Limits                limits,
                Option<io::ReadRange> range,
                Box<dyn<io::Read>>    stream,
                u64                   position)
        : bitmap_(bitmap), limits_(limits), range_(rstd::move(range)), position_(position) {
        if (range_.is_none()) {
            stream_             = Some(rstd::move(stream));
            bitmap_.info.access = bitmap_.top_down ? Access::ForwardRows : Access::Materialize;
        }
    }

    auto status() const -> ProducerStatus {
        return { .image = bitmap_.info, .first_row = next_row_ };
    }

    auto prepare(Rect rect, licolor::PixelViewMut destination) -> ImageResult<empty> {
        if (bitmap_.info.access == Access::Materialize) {
            auto ready = load();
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
        if (range_.is_some()) {
            array<u8, 1> tail {};
            return read_at(bitmap_.file_end - u64(1), tail.as_mut_slice());
        }
        return skip_to(bitmap_.file_end);
    }

    auto take_pixels(usize limit) -> ImageResult<Option<licolor::PixelBuffer>> {
        if (bitmap_.info.access == Access::Materialize) {
            auto ready = load();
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

auto open_bmp(Box<dyn<io::Read>>    input,
              slice<u8>             prefix,
              Option<io::ReadRange> range,
              Limits                limits) -> ImageResult<Producer> {
    u64  position {};
    auto parsed = read_bitmap(input, prefix, u64(limits.max_input_bytes.to_primitive()), position);
    if (parsed.is_err()) return Err(parsed.unwrap_err());
    auto bitmap = parsed.unwrap();
    if (range.is_some() && bitmap.file_end > range->len()) return Err(unexpected_eof());
    return make_producer<BmpProducer>(
        bitmap, limits, rstd::move(range), rstd::move(input), position);
}
} // namespace liimage
