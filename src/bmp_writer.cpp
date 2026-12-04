module liimage;

using namespace rstd::prelude;

namespace liimage
{
namespace
{
namespace io      = rstd::io;
using PixelFormat = licolor::PixelFormat;

void put_le(mut_ref<u8[]> dest, usize offset, rstd::uint32_t value, unsigned length) noexcept {
    for (unsigned i = 0; i < length; ++i) dest[offset + usize(i)] = u8((value >> (i * 8)) & 255);
}

void pack_bmp_row(licolor::PixelBuffer& row, PixelFormat source) noexcept {
    if (source == PixelFormat::Gray8) return;
    const auto width  = usize(row.width().to_primitive());
    auto       pixels = row.view_mut().bytes;
    if (source == PixelFormat::GrayAlpha8) {
        // Expand from the last pixel so the packed row can reuse the input storage.
        for (auto x = width; x != usize();) {
            --x;
            const auto gray        = pixels[x * usize(2)].get();
            const auto alpha       = pixels[x * usize(2) + usize(1)].get();
            const auto out         = x * usize(4);
            pixels[out]            = gray;
            pixels[out + usize(1)] = gray;
            pixels[out + usize(2)] = gray;
            pixels[out + usize(3)] = alpha;
        }
        return;
    }
    const auto channels = licolor::pixel_bytes(source);
    for (usize x {}; x < width; ++x)
        rstd::slice_::swap(pixels, x * channels, x * channels + usize(2));
}
} // namespace

auto write_bmp_pixels(Region                        region,
                      mut_ref<dyn<rstd::io::Write>> sink,
                      usize                         max_working_bytes,
                      usize                         max_output_bytes) -> ImageResult<empty> {
    const auto info = region.info();
    const bool gray = info.pixel_format == PixelFormat::Gray8;
    const bool alpha =
        info.pixel_format == PixelFormat::Rgba8 || info.pixel_format == PixelFormat::GrayAlpha8;
    if (! gray && ! alpha && info.pixel_format != PixelFormat::Rgb8)
        return Err(Error::UnsupportedPixels());
    if (info.width == u32() || info.height == u32()) return Err(Error::InvalidPixels());
    constexpr u32 max_dimension(rstd::uint32_t(0x7fffffff));
    if (info.width > max_dimension || info.height > max_dimension)
        return Err(Error::LimitExceeded());

    const auto     row_format    = alpha ? PixelFormat::Rgba8 : info.pixel_format;
    const auto     channels      = licolor::pixel_bytes(row_format);
    const auto     row_bytes     = u64(info.width.to_primitive()) * u64(channels.to_primitive());
    const auto     stride        = (row_bytes + u64(3)) / u64(4) * u64(4);
    const auto     payload_bytes = stride * u64(info.height.to_primitive());
    const unsigned dib_size      = alpha ? 108 : 40;
    const unsigned header_size   = 14 + dib_size;
    const unsigned pixel_offset  = header_size + (gray ? 1024 : 0);
    if (payload_bytes > u64(u32::MAX.to_primitive() - pixel_offset))
        return Err(Error::LimitExceeded());
    const auto file_size = u64(pixel_offset) + payload_bytes;
    if (file_size > u64(max_output_bytes.to_primitive()) ||
        row_bytes > u64(max_working_bytes.to_primitive()))
        return Err(Error::LimitExceeded());

    auto buffer = raster(info.width, u32(1), row_format, max_working_bytes);
    if (buffer.is_err()) return Err(buffer.unwrap_err());
    auto       row = buffer.unwrap();
    const auto input_stride =
        usize(info.width.to_primitive()) * licolor::pixel_bytes(info.pixel_format);
    auto send = [&](slice<u8> bytes) -> ImageResult<empty> {
        auto written = io::write_all(*sink, bytes);
        if (written.is_err()) return Err(Error::Io(written.unwrap_err()));
        return Ok(empty {});
    };

    array<u8, 122> header {};
    auto           h = header.as_mut_slice();
    h[usize(0)]      = u8('B');
    h[usize(1)]      = u8('M');
    put_le(h, usize(2), static_cast<rstd::uint32_t>(file_size.to_primitive()), 4);
    put_le(h, usize(10), pixel_offset, 4);
    put_le(h, usize(14), dib_size, 4);
    put_le(h, usize(18), info.width.to_primitive(), 4);
    put_le(h, usize(22), rstd::uint32_t(0) - info.height.to_primitive(), 4);
    put_le(h, usize(26), 1, 2);
    put_le(h, usize(28), static_cast<rstd::uint32_t>(channels.to_primitive() * 8), 2);
    put_le(h, usize(30), alpha ? 3 : 0, 4);
    put_le(h, usize(34), static_cast<rstd::uint32_t>(payload_bytes.to_primitive()), 4);
    if (gray) put_le(h, usize(46), 256, 4);
    if (alpha) {
        put_le(h, usize(54), 0x00ff0000, 4);
        put_le(h, usize(58), 0x0000ff00, 4);
        put_le(h, usize(62), 0x000000ff, 4);
        put_le(h, usize(66), 0xff000000, 4);
        put_le(h, usize(70), 0x73524742, 4); // LCS_sRGB
    }
    auto head = send(header.as_slice().subslice(usize(), usize(header_size)));
    if (head.is_err()) return head;
    if (gray) {
        array<u8, 1024> palette {};
        auto            entries = palette.as_mut_slice();
        for (unsigned i = 0; i < 256; ++i) {
            const auto at          = usize(i * 4);
            entries[at]            = u8(i);
            entries[at + usize(1)] = u8(i);
            entries[at + usize(2)] = u8(i);
        }
        auto table = send(palette.as_slice());
        if (table.is_err()) return table;
    }

    const array<u8, 3> zeros {};
    const auto         padding =
        zeros.as_slice().subslice(usize(), usize((stride - row_bytes).to_primitive()));
    for (u32 y {}; y < info.height; ++y) {
        licolor::PixelViewMut input { info.width,
                                      u32(1),
                                      info.pixel_format,
                                      input_stride,
                                      row.view_mut().bytes.subslice(usize(), input_stride) };
        auto                  prepared = region.prepare_to({ u32(), y, info.width, u32(1) }, input);
        if (prepared.is_err()) return prepared;
        pack_bmp_row(row, info.pixel_format);
        auto written = send(row.bytes());
        if (written.is_err()) return written;
        auto padded = send(padding);
        if (padded.is_err()) return padded;
    }
    auto finished = region.finish();
    if (finished.is_err()) return finished;
    auto flushed = sink->flush();
    if (flushed.is_err()) return Err(Error::Io(flushed.unwrap_err()));
    return Ok(empty {});
}
} // namespace liimage
