module liimage;

using namespace rstd::prelude;

namespace liimage
{
namespace io = rstd::io;

auto little_endian(slice<u8> bytes, usize offset, unsigned count) noexcept -> unsigned {
    unsigned value = 0;
    for (unsigned i = 0; i < count; ++i)
        value |= unsigned(bytes[offset + usize(i)].to_primitive()) << (i * 8);
    return value;
}

namespace
{
constexpr unsigned bi_rgb            = 0;
constexpr unsigned bi_rle8           = 1;
constexpr unsigned bi_rle4           = 2;
constexpr unsigned bi_bitfields      = 3;
constexpr unsigned bi_jpeg           = 4;
constexpr unsigned bi_png            = 5;
constexpr unsigned bi_alphabitfields = 6;
constexpr unsigned os2_huffman1d     = 3;
constexpr unsigned os2_rle24         = 4;

auto os2_info_size(unsigned size) noexcept -> bool {
    return size >= 16 && size <= 64 && (size % 4 == 0 || size == 42 || size == 46);
}

auto windows_info_size(unsigned size) noexcept -> bool {
    return size == 40 || size == 52 || size == 56 || size == 108 || size == 124;
}

auto identify_encoding(unsigned compression, unsigned bits, bool os2) -> ImageResult<BmpEncoding> {
    switch (compression) {
    case bi_rgb:
        if (bits == 1 || bits == 2 || bits == 4 || bits == 8 || bits == 16 || bits == 24 ||
            bits == 32)
            return Ok(BmpEncoding::Dib);
        break;
    case bi_rle8:
        if (bits == 8) return Ok(BmpEncoding::Rle8);
        break;
    case bi_rle4:
        if (bits == 4) return Ok(BmpEncoding::Rle4);
        break;
    case bi_bitfields:
        if (os2 && bits == 1) return Ok(BmpEncoding::Huffman1d);
        if (! os2 && (bits == 16 || bits == 32)) return Ok(BmpEncoding::Dib);
        break;
    case bi_jpeg:
        if (os2 && bits == 24) return Ok(BmpEncoding::Rle24);
        if (! os2 && bits == 0) return Ok(BmpEncoding::Jpeg);
        break;
    case bi_png:
        if (! os2 && bits == 0) return Ok(BmpEncoding::Png);
        break;
    case bi_alphabitfields:
        if (! os2 && (bits == 16 || bits == 32)) return Ok(BmpEncoding::Dib);
        break;
    }
    return Err(Error::UnsupportedBmp());
}

auto set_extent(Bitmap& bmp, u64 declared, unsigned compressed_size, u64 limit)
    -> ImageResult<empty> {
    if (bmp.encoding == BmpEncoding::Dib) {
        const auto width  = u64(bmp.info.width.to_primitive());
        bmp.stride        = ((width * u64(bmp.bits) + u64(31)) / u64(32)) * u64(4);
        const auto height = u64(bmp.info.height.to_primitive());
        if (height > (u64::MAX - bmp.pixel_offset) / bmp.stride) return Err(Error::LimitExceeded());
        bmp.payload_end = bmp.pixel_offset + bmp.stride * height;
    } else if (compressed_size != 0) {
        bmp.payload_end = bmp.pixel_offset + u64(compressed_size);
    } else {
        if (bmp.encoding == BmpEncoding::Jpeg || bmp.encoding == BmpEncoding::Png)
            return Err(Error::InvalidBmp());
        bmp.payload_end = declared;
    }
    if (declared != u64() && (declared <= bmp.pixel_offset || declared < bmp.payload_end))
        return Err(Error::InvalidBmp());
    bmp.file_end = declared == u64() ? bmp.payload_end : declared;
    if (bmp.file_end > limit) return Err(Error::LimitExceeded());
    return Ok(empty {});
}

auto read_palette(Bitmap&                                           bmp,
                  Box<dyn<io::Read>, rstd::alloc::SharedAllocator>& reader,
                  u64&                                              position,
                  unsigned                                          declared_colors,
                  bool                                              core,
                  bool                                              os2) -> ImageResult<empty> {
    const auto entry_size = core ? 3u : 4u;
    const auto max_colors = 1u << bmp.bits;
    const auto available  = (bmp.pixel_offset - position).to_primitive() / entry_size;
    bmp.color_count       = declared_colors;
    if (bmp.color_count == 0) {
        bmp.color_count =
            core || os2 ? unsigned(rstd::min(rstd::uint64_t(max_colors), available)) : max_colors;
    }
    if (bmp.color_count == 0 || bmp.color_count > max_colors || bmp.color_count > available)
        return Err(Error::InvalidBmp());

    array<u8, 1024> table {};
    const auto      size = usize(bmp.color_count * entry_size);
    auto            read = read_bmp_bytes(reader, table.as_mut_slice().subslice(usize(), size));
    if (read.is_err()) return read;
    const auto bytes = table.as_slice();
    for (unsigned i = 0; i < bmp.color_count; ++i) {
        const auto at        = usize(i * entry_size);
        bmp.colors[usize(i)] = { bytes[at + usize(2)], bytes[at + usize(1)], bytes[at] };
    }
    position += u64(size.to_primitive());
    return Ok(empty {});
}

auto read_masks(Bitmap&                                           bmp,
                Box<dyn<io::Read>, rstd::alloc::SharedAllocator>& reader,
                u64&                                              position,
                slice<u8>                                         data,
                unsigned                                          dib_size,
                unsigned compression) -> ImageResult<empty> {
    const auto         bits = bmp.bits;
    array<unsigned, 4> values { 0xff0000u, 0x00ff00u, 0x0000ffu, 0u };
    if (bits == 16) {
        values[usize(0)] = 0x7c00;
        values[usize(1)] = 0x03e0;
        values[usize(2)] = 0x001f;
    }

    const bool masked = compression == bi_bitfields || compression == bi_alphabitfields;
    if (masked) {
        array<u8, 16> external {};
        auto          count  = dib_size >= 56 ? 4u : 3u;
        auto          fields = data.subslice(usize(54), usize(count * 4));
        if (dib_size == 40) {
            count           = compression == bi_alphabitfields ? 4 : 3;
            const auto size = usize(count * 4);
            if (u64(size.to_primitive()) > bmp.pixel_offset - position)
                return Err(Error::InvalidBmp());
            auto read = read_bmp_bytes(reader, external.as_mut_slice().subslice(usize(), size));
            if (read.is_err()) return read;
            fields = external.as_slice();
            position += u64(size.to_primitive());
        }
        for (unsigned i = 0; i < count; ++i)
            values[usize(i)] = little_endian(fields, usize(4 * i), 4);
        if (compression == bi_alphabitfields && values[usize(3)] == 0)
            return Err(Error::InvalidBmp());
    } else if (dib_size >= 108 && (bits == 16 || bits == 32)) {
        values[usize(3)] = little_endian(data, usize(66), 4);
    }

    unsigned used = 0;
    for (unsigned i = 0; i < 4; ++i) {
        const auto mask = values[usize(i)];
        if (i == 3 && mask == 0) break;
        if (mask == 0 || (used & mask) != 0 || (rstd::uint64_t(mask) >> bits) != 0)
            return Err(Error::InvalidBmp());
        const auto shift   = unsigned(__builtin_ctz(mask));
        const auto maximum = mask >> shift;
        if ((maximum & (maximum + 1)) != 0) return Err(Error::InvalidBmp());
        bmp.channels[usize(i)] = { shift, maximum };
        used |= mask;
    }
    if (values[usize(3)] != 0) bmp.info.pixel_format = licolor::PixelFormat::Rgba8;
    bmp.bgr = bits >= 24 && ! masked && values[usize(3)] == 0;
    return Ok(empty {});
}
} // namespace

auto read_bitmap(Box<dyn<io::Read>, rstd::alloc::SharedAllocator>& reader,
                 slice<u8>                                         prefix,
                 u64                                               limit,
                 u64& position) -> ImageResult<Bitmap> {
    constexpr usize fixed_prefix(18);
    if (limit < u64(fixed_prefix.to_primitive())) return Err(Error::LimitExceeded());
    if (prefix.len() > fixed_prefix) return Err(Error::InvalidBmp());
    array<u8, 138> bytes {};
    rstd::slice_::copy_from_slice(bytes.as_mut_slice().subslice(usize(), prefix.len()), prefix);
    auto read = read_bmp_bytes(
        reader, bytes.as_mut_slice().subslice(prefix.len(), fixed_prefix - prefix.len()));
    if (read.is_err()) return Err(read.unwrap_err());
    const auto dib_size = little_endian(bytes.as_slice(), usize(14), 4);
    const auto core     = dib_size == 12;
    if (! core && ! windows_info_size(dib_size) && ! os2_info_size(dib_size))
        return Err(Error::UnsupportedBmp());
    const auto header_end = usize(14 + dib_size);
    const auto data_start = u64(little_endian(bytes.as_slice(), usize(10), 4));
    if (data_start < u64(header_end.to_primitive())) return Err(Error::InvalidBmp());
    if (data_start > limit) return Err(Error::LimitExceeded());
    read = read_bmp_bytes(reader,
                          bytes.as_mut_slice().subslice(fixed_prefix, header_end - fixed_prefix));
    if (read.is_err()) return Err(read.unwrap_err());
    position        = u64(header_end.to_primitive());
    const auto data = bytes.as_slice();

    // Missing OS/2 Info fields are zero in the initialized header buffer.
    const auto compression = core ? bi_rgb : little_endian(data, usize(30), 4);
    const auto bits        = little_endian(data, usize((core ? 24 : 28)), 2);
    auto       declared    = u64(little_endian(data, usize(2), 4));
    const auto legacy_compression =
        (compression == os2_huffman1d && bits == 1) || (compression == os2_rle24 && bits == 24);
    const auto os2 = os2_info_size(dib_size) &&
                     (! windows_info_size(dib_size) || declared == position || legacy_compression);
    // OS/2 records the size of its file header structure in cbSize.
    if ((core || os2) && declared == position) declared = u64();
    if (little_endian(data, usize((core ? 22 : 26)), 2) != 1) return Err(Error::InvalidBmp());
    if (os2 && ((dib_size >= 46 && little_endian(data, usize(58), 2) != 0) ||
                (dib_size >= 60 && little_endian(data, usize(70), 4) != 0)))
        return Err(Error::UnsupportedBmp());

    const auto raw_width     = little_endian(data, usize(18), core ? 2 : 4);
    const auto raw_height    = little_endian(data, usize((core ? 20 : 22)), core ? 2 : 4);
    const auto width         = core || os2 ? rstd::int64_t(raw_width)
                                           : rstd::int64_t(static_cast<rstd::int32_t>(raw_width));
    const auto signed_height = core || os2 ? rstd::int64_t(raw_height)
                                           : rstd::int64_t(static_cast<rstd::int32_t>(raw_height));
    if (width <= 0 || signed_height == 0) return Err(Error::InvalidBmp());
    auto encoding = identify_encoding(compression, bits, os2);
    if (encoding.is_err()) return Err(encoding.unwrap_err());

    Bitmap bmp {};
    bmp.encoding = encoding.unwrap();
    bmp.top_down = signed_height < 0;
    if (bmp.top_down && bmp.encoding != BmpEncoding::Dib) return Err(Error::InvalidBmp());
    const auto height     = bmp.top_down ? -signed_height : signed_height;
    bmp.info              = { u32(width), u32(height), licolor::PixelFormat::Rgb8, Format::Bmp };
    bmp.bits              = bits;
    bmp.pixel_offset      = data_start;
    const auto image_size = core ? 0 : little_endian(data, usize(34), 4);
    auto       extent     = set_extent(bmp, declared, image_size, limit);
    if (extent.is_err()) return Err(extent.unwrap_err());

    if (bits != 0 && bits <= 8) {
        const auto colors  = core ? 0 : little_endian(data, usize(46), 4);
        auto       palette = read_palette(bmp, reader, position, colors, core, os2);
        if (palette.is_err()) return Err(palette.unwrap_err());
    } else if (bmp.encoding == BmpEncoding::Dib) {
        auto masks = read_masks(bmp, reader, position, data, dib_size, compression);
        if (masks.is_err()) return Err(masks.unwrap_err());
    }
    return Ok(bmp);
}
} // namespace liimage
