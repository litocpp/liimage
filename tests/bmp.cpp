#include <rstd/test/gtest.hpp>
import liimage;
#if LITO_FEAT_PNG
import lipng;
#endif

using namespace rstd::prelude;
using namespace rstd::literals;
namespace io = rstd::io;

namespace
{
struct PositionedInput {
    slice<u8> bytes;
    usize&    read;
    u64&      first;
};
struct ShortInput {
    slice<u8> bytes;
    usize     position {};
};
} // namespace

namespace rstd
{
template<>
struct Impl<io::ReadAt, PositionedInput> : DefaultInImpl<io::ReadAt, PositionedInput> {
    auto read_buf_at(io::BorrowedCursor out, u64 offset) const -> io::Result<empty> {
        const auto& input = this->self();
        if (input.read == usize()) input.first = offset;
        if (offset >= u64(input.bytes.len().to_primitive())) return Ok(empty {});
        const auto start = usize(offset.to_primitive());
        const auto count =
            rstd::min(input.bytes.len() - start, rstd::min(out.capacity(), usize(3)));
        out.append(input.bytes.subslice(start, count));
        input.read += count;
        return Ok(empty {});
    }
};

template<>
struct Impl<io::Read, ShortInput> : DefaultInImpl<io::Read, ShortInput> {
    auto read(mut_ref<u8[]> out) -> io::Result<usize> {
        auto& input = this->self();
        if (input.position == input.bytes.len() || out.is_empty()) return Ok(usize());
        out[usize()] = input.bytes[input.position++];
        return Ok(usize(1));
    }
};
} // namespace rstd

namespace
{
void append_le(Vec<u8>& bytes, unsigned value, unsigned count) {
    for (unsigned i = 0; i < count; ++i) bytes.push(u8((value >> (i * 8)) & 255));
}

auto bmp(unsigned  width,
         int       height,
         unsigned  depth,
         unsigned  compression,
         slice<u8> payload,
         slice<u8> extra  = {},
         unsigned  colors = 0) -> Vec<u8> {
    Vec<u8> bytes;
    bytes.extend_from_slice("BM"_bytes);
    const auto offset = 54u + unsigned(extra.len().to_primitive());
    append_le(bytes, offset + unsigned(payload.len().to_primitive()), 4);
    append_le(bytes, 0, 4);
    append_le(bytes, offset, 4);
    append_le(bytes, 40, 4);
    append_le(bytes, width, 4);
    append_le(bytes, unsigned(height), 4);
    append_le(bytes, 1, 2);
    append_le(bytes, depth, 2);
    append_le(bytes, compression, 4);
    append_le(bytes, unsigned(payload.len().to_primitive()), 4);
    append_le(bytes, 0, 4);
    append_le(bytes, 0, 4);
    append_le(bytes, colors, 4);
    append_le(bytes, 0, 4);
    bytes.extend_from_slice(extra);
    bytes.extend_from_slice(payload);
    return bytes;
}

constexpr auto top_row   = "\x03\x02\x01\x06\x05\x04\x09\x08\x07zzz"_bytes;
constexpr auto bottom_up = "\x0c\x0b\x0a\x0f\x0e\x0d\x12\x11\x10xyz"
                           "\x03\x02\x01\x06\x05\x04\x09\x08\x07zzz"_bytes;
constexpr auto top_rgb   = "\x01\x02\x03\x04\x05\x06\x07\x08\x09"_bytes;
constexpr auto all_rgb   = "\x01\x02\x03\x04\x05\x06\x07\x08\x09"
                           "\x0a\x0b\x0c\x0d\x0e\x0f\x10\x11\x12"_bytes;
} // namespace

TEST(Bmp, ReadRangeReadsOnlyRequestedPixels) {
    auto    bytes = bmp(3, 2, 24, 0, bottom_up);
    Vec<u8> input;
    input.extend_from_slice("start"_bytes);
    input.extend_from_slice(bytes.as_slice());
    input.extend_from_slice("end"_bytes);
    usize read {};
    u64   first {};
    auto  source = io::SharedReadAt::make(PositionedInput { input.as_slice(), read, first });
    auto  range =
        io::ReadRange::make(rstd::move(source), u64(5), u64(bytes.len().to_primitive())).unwrap();
    liimage::Limits limits;
    limits.max_raster_bytes           = usize();
    limits.max_working_bytes          = usize(3);
    limits.allow_full_decode_fallback = false;
    auto opened                       = liimage::Image::open(rstd::move(range), limits);
    ASSERT_TRUE(opened.is_ok());
    auto image = opened.unwrap();
    EXPECT_TRUE(image.info().format == liimage::Format::Bmp);
    EXPECT_TRUE(image.info().access == liimage::Access::Random);
    EXPECT_EQ(read, usize(54));
    auto         region = rstd::move(image).region().unwrap();
    array<u8, 9> storage {};
    auto         target = licolor::PixelViewMut {
        u32(2), u32(1), licolor::PixelFormat::Rgb8, usize(9), storage.as_mut_slice()
    };
    read = usize();
    ASSERT_TRUE(region.prepare_to({ u32(1), u32(1), u32(2), u32(1) }, target).is_ok());
    EXPECT_EQ(first, u64(62));
    EXPECT_EQ(read, usize(6));
    EXPECT_EQ(storage.as_slice(), "\x0d\x0e\x0f\x10\x11\x12\0\0\0"_bytes);
    read = usize();
    ASSERT_TRUE(region.prepare_to({ u32(1), u32(), u32(2), u32(1) }, target).is_ok());
    EXPECT_EQ(first, u64(74));
    EXPECT_EQ(read, usize(6));
    EXPECT_EQ(storage.as_slice(), "\x04\x05\x06\x07\x08\x09\0\0\0"_bytes);
    EXPECT_TRUE(region.finish().is_ok());
}

TEST(Bmp, TopDownReadIsWindowedAndBottomUpReadUsesBudgetedFallback) {
    auto top = bmp(3, -1, 24, 0, top_row);
    auto limits =
        liimage::Limits { .max_raster_bytes = usize(), .allow_full_decode_fallback = false };
    auto opened = liimage::Image::open(ShortInput { top.as_slice() }, limits);
    ASSERT_TRUE(opened.is_ok());
    auto image = opened.unwrap();
    EXPECT_TRUE(image.info().access == liimage::Access::Windowed);
    auto region = rstd::move(image).region().unwrap();
    auto output =
        licolor::PixelBuffer::make(u32(3), u32(1), licolor::PixelFormat::Rgb8, usize(9)).unwrap();
    ASSERT_TRUE(region.prepare_to({ u32(), u32(), u32(3), u32(1) }, output.view_mut()).is_ok());
    EXPECT_EQ(output.bytes(), top_rgb);
    EXPECT_TRUE(region.finish().is_ok());

    auto bottom = bmp(3, 2, 24, 0, bottom_up);
    auto blocked =
        liimage::Image::open(ShortInput { bottom.as_slice() }, limits).unwrap().materialize();
    ASSERT_TRUE(blocked.is_err());
    EXPECT_TRUE(blocked.unwrap_err().is_UnsupportedAccess());
    limits.allow_full_decode_fallback = true;
    limits.max_raster_bytes           = usize(18);
    auto fallback = liimage::Image::open(ShortInput { bottom.as_slice() }, limits);
    ASSERT_TRUE(fallback.is_ok());
    auto fallback_image = fallback.unwrap();
    EXPECT_TRUE(fallback_image.info().access == liimage::Access::Materialize);
    auto restored = rstd::move(fallback_image).materialize();
    ASSERT_TRUE(restored.is_ok());
    auto pixels = restored.unwrap();
    EXPECT_EQ(pixels.bytes(), all_rgb);
}

TEST(Bmp, CropsPackedPaletteIndicesAtBitAndNibbleOffsets) {
    const auto palette = "\x03\x02\x01\xff\x09\x08\x07\x01"_bytes;
    struct Case {
        unsigned  depth;
        slice<u8> payload;
    };
    const Case cases[] { { 1, "\xa0\0\0\0"_bytes },
                         { 4, "\x10\x10\0\0"_bytes },
                         { 8, "\x01\0\x01\0"_bytes } };
    for (const auto& test : cases) {
        auto            bytes = bmp(3, 1, test.depth, 0, test.payload, palette, 2);
        liimage::Limits limits;
        limits.max_working_bytes = usize(1);
        auto image               = liimage::Image::open(bytes.as_slice(), limits);
        ASSERT_TRUE(image.is_ok());
        auto cropped =
            image.unwrap().crop({ u32(1), u32(), u32(2), u32(1) }).unwrap().materialize();
        ASSERT_TRUE(cropped.is_ok());
        auto pixels = cropped.unwrap();
        EXPECT_EQ(pixels.bytes(), "\x01\x02\x03\x07\x08\x09"_bytes);
    }
}

TEST(Bmp, ExpandsBitfieldsAndIgnoresReservedByteInBiRgb) {
    const auto mask565   = "\x00\xf8\x00\x00\xe0\x07\x00\x00\x1f\x00\x00\x00"_bytes;
    const auto rgba_mask = "\x00\x00\xff\x00\x00\xff\x00\x00\xff\x00\x00\x00\x00\x00\x00\xff"_bytes;
    auto       rgb       = bmp(2, 1, 16, 3, "\x00\xf8\xe0\x07"_bytes, mask565);
    auto       alpha     = bmp(1, 1, 32, 6, "\x03\x02\x01\x80"_bytes, rgba_mask);
    auto       rgbx      = bmp(1, 1, 32, 0, "\x03\x02\x01\x80"_bytes);
    auto       res       = liimage::Image::open(rgb.as_slice()).unwrap().materialize().unwrap();
    EXPECT_EQ(res.bytes(), "\xff\x00\x00\x00\xff\x00"_bytes);
    auto res_alpha = liimage::Image::open(alpha.as_slice()).unwrap().materialize().unwrap();
    EXPECT_TRUE(res_alpha.format() == licolor::PixelFormat::Rgba8);
    EXPECT_EQ(res_alpha.bytes(), "\x01\x02\x03\x80"_bytes);
    auto res_rgbx = liimage::Image::open(rgbx.as_slice()).unwrap().materialize().unwrap();
    EXPECT_TRUE(res_rgbx.format() == licolor::PixelFormat::Rgb8);
    EXPECT_EQ(res_rgbx.bytes(), "\x01\x02\x03"_bytes);

    Vec<u8> header_fields;
    header_fields.extend_from_slice(rgba_mask);
    header_fields.resize(usize(84), u8());
    auto v5       = bmp(1, -1, 32, 0, "\x03\x02\x01\x80"_bytes, header_fields.as_slice());
    v5[usize(14)] = u8(124);
    auto res_v5   = liimage::Image::open(v5.as_slice()).unwrap().materialize().unwrap();
    EXPECT_TRUE(res_v5.format() == licolor::PixelFormat::Rgba8);
    EXPECT_EQ(res_v5.bytes(), "\x01\x02\x03\x80"_bytes);
}

TEST(Bmp, RejectsUnsupportedLayoutAndTruncatedOrInvalidData) {
    auto bad         = bmp(1, 1, 8, 99, "\x01\x00\0\0"_bytes);
    auto unsupported = liimage::Image::open(bad.as_slice());
    ASSERT_TRUE(unsupported.is_err());
    EXPECT_TRUE(unsupported.unwrap_err().is_UnsupportedBmp());

    auto overlap = bmp(1, 1, 16, 3, "\0\0\0\0"_bytes, "\x00\xf8\0\0\x00\xf8\0\0\x1f\0\0\0"_bytes);
    auto invalid = liimage::Image::open(overlap.as_slice());
    ASSERT_TRUE(invalid.is_err());
    EXPECT_TRUE(invalid.unwrap_err().is_InvalidBmp());

    auto       bytes     = bmp(3, -1, 24, 0, top_row);
    const auto truncated = bytes.as_slice().subslice(usize(), bytes.len() - usize(1));
    auto       ranged    = liimage::Image::open(truncated);
    ASSERT_TRUE(ranged.is_err());
    EXPECT_TRUE(ranged.unwrap_err().is_Io());
    auto opened = liimage::Image::open(ShortInput { truncated });
    ASSERT_TRUE(opened.is_ok());
    auto region = opened.unwrap().region().unwrap();
    auto done   = region.finish();
    ASSERT_TRUE(done.is_err());
    EXPECT_TRUE(done.unwrap_err().is_Io());

    liimage::Limits limits;
    limits.max_input_bytes = usize(54);
    auto limit             = liimage::Image::open(ShortInput { bytes.as_slice() }, limits);
    ASSERT_TRUE(limit.is_err());
    EXPECT_TRUE(limit.unwrap_err().is_LimitExceeded());
}

TEST(Bmp, ReadsCoreRgbTriplesAndShortOs2Header) {
    const auto core       = "BM\x1a\0\0\0\0\0\0\0\x20\0\0\0"
                            "\x0c\0\0\0\x03\0\x01\0\x01\0\x01\0"
                            "\x03\x02\x01\x09\x08\x07\xa0\0\0\0"_bytes;
    auto       core_image = liimage::Image::open(core);
    ASSERT_TRUE(core_image.is_ok());
    auto core_pixels = core_image.unwrap().materialize().unwrap();
    EXPECT_EQ(core_pixels.bytes(), "\x07\x08\x09\x01\x02\x03\x07\x08\x09"_bytes);

    const auto os2       = "BM\x1e\0\0\0\0\0\0\0\x1e\0\0\0"
                           "\x10\0\0\0\x03\0\0\0\x01\0\0\0\x01\0\x18\0"
                           "\x03\x02\x01\x06\x05\x04\x09\x08\x07zzz"_bytes;
    auto       os2_image = liimage::Image::open(os2);
    ASSERT_TRUE(os2_image.is_ok());
    auto os2_pixels = os2_image.unwrap().materialize().unwrap();
    EXPECT_EQ(os2_pixels.bytes(), top_rgb);
}

#if LITO_FEAT_PNG
TEST(Bmp, EmbeddedPngUsesItsDeclaredRangeAndValidatesDimensions) {
    lipng::Image png;
    png.header = { u32(3), u32(1), lipng::ColorType::Rgb, u8(8), lipng::Interlace::None };
    png.pixels.extend_from_slice(top_rgb);
    auto payload = lipng::encode(png).unwrap();
    auto bytes   = bmp(3, 1, 0, 5, payload.as_slice(), "gap"_bytes);
    bytes.extend_from_slice("after the PNG payload"_bytes);
    const auto size = bytes.len().to_primitive();
    for (unsigned i = 0; i < 4; ++i) bytes[usize(2 + i)] = u8((size >> (8 * i)) & 255);

    liimage::Limits limits;
    limits.max_raster_bytes           = usize();
    limits.allow_full_decode_fallback = false;
    auto opened = liimage::Image::open(ShortInput { bytes.as_slice() }, limits);
    ASSERT_TRUE(opened.is_ok());
    auto image = opened.unwrap();
    EXPECT_TRUE(image.info().format == liimage::Format::Bmp);
    EXPECT_TRUE(image.info().access == liimage::Access::Windowed);
    auto region = rstd::move(image).region().unwrap();
    auto output =
        licolor::PixelBuffer::make(u32(3), u32(1), licolor::PixelFormat::Rgb8, usize(9)).unwrap();
    ASSERT_TRUE(region.prepare_to({ u32(), u32(), u32(3), u32(1) }, output.view_mut()).is_ok());
    EXPECT_EQ(output.bytes(), top_rgb);
    EXPECT_TRUE(region.finish().is_ok());

    auto wrong    = bmp(4, 1, 0, 5, payload.as_slice());
    auto mismatch = liimage::Image::open(wrong.as_slice());
    ASSERT_TRUE(mismatch.is_err());
    EXPECT_TRUE(mismatch.unwrap_err().is_InvalidBmp());

    const auto truncated = payload.len().to_primitive() - 1;
    for (unsigned i = 0; i < 4; ++i) bytes[usize(34 + i)] = u8((truncated >> (8 * i)) & 255);
    auto clipped = liimage::Image::open(bytes.as_slice());
    ASSERT_TRUE(clipped.is_ok());
    auto failed = clipped.unwrap().materialize();
    ASSERT_TRUE(failed.is_err());
    EXPECT_TRUE(failed.unwrap_err().is_Png());
}

#endif

#if LITO_FEAT_JPEG
TEST(Bmp, EmbeddedJpegKeepsScaledDecodeForThumbnail) {
    Vec<u8> jpeg;
    jpeg.extend_from_slice("\xff\xd8\xff\xdb\x00\x43\x00"_bytes);
    for (unsigned i = 0; i < 64; ++i) jpeg.push(u8(8));
    jpeg.extend_from_slice(
        "\xff\xc0\x00\x0b\x08\x00\x23\x00\x21\x01\x01\x11\x00"
        "\xff\xda\x00\x08\x01\x01\x00\x00\x3f\x00"
        "\x28\xa2\x8a\x28\xa2\x8a\x28\xa2\x8a\x28\xa2\x8a\x28\xa2\x8a\x28\xa2\x8a\x2b"
        "\xff\xd9"_bytes);
    auto            bytes = bmp(33, 35, 0, 4, jpeg.as_slice());
    liimage::Limits limits;
    limits.max_raster_bytes           = usize();
    limits.max_working_bytes          = usize(1800);
    limits.allow_full_decode_fallback = false;
    auto opened                       = liimage::Image::open(bytes.as_slice(), limits);
    ASSERT_TRUE(opened.is_ok());
    auto thumb = opened.unwrap().thumbnail(u32(2), u32(2));
    ASSERT_TRUE(thumb.is_ok());
    auto region = thumb.unwrap().region().unwrap();
    EXPECT_TRUE(region.info().format == liimage::Format::Bmp);
    auto output =
        licolor::PixelBuffer::make(u32(2), u32(2), licolor::PixelFormat::Gray8, usize(4)).unwrap();
    ASSERT_TRUE(region.prepare_to({ u32(), u32(), u32(2), u32(2) }, output.view_mut()).is_ok());
    EXPECT_EQ(output.bytes(), "\x80\x80\x80\x80"_bytes);
    EXPECT_TRUE(region.finish().is_ok());
}

#endif

#if ! LITO_FEAT_PNG || ! LITO_FEAT_JPEG
TEST(Bmp, ReportsDisabledEmbeddedCodec) {
#if ! LITO_FEAT_PNG
    const auto png_bmp = bmp(1, 1, 0, 5, "\x89PNG\r\n\x1a\n"_bytes);
    auto       png     = liimage::Image::open(png_bmp.as_slice());
    ASSERT_TRUE(png.is_err());
    const auto png_error = png.unwrap_err();
    ASSERT_TRUE(png_error.is_UnsupportedFormat());
    EXPECT_EQ(png_error.as_UnsupportedFormat().format, liimage::Format::Png);
#endif
#if ! LITO_FEAT_JPEG
    const auto jpeg_bmp = bmp(1, 1, 0, 4, "\xff\xd8\xff\xd9"_bytes);
    auto       jpeg     = liimage::Image::open(jpeg_bmp.as_slice());
    ASSERT_TRUE(jpeg.is_err());
    const auto jpeg_error = jpeg.unwrap_err();
    ASSERT_TRUE(jpeg_error.is_UnsupportedFormat());
    EXPECT_EQ(jpeg_error.as_UnsupportedFormat().format, liimage::Format::Jpeg);
#endif
}
#endif
