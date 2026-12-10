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
struct BmpOutput {
    Vec<u8>  bytes;
    unsigned flushes {};
    bool     stall {};
};
} // namespace

namespace rstd
{
template<>
struct Impl<io::Write, BmpOutput> : ImplBase<BmpOutput> {
    auto write(slice<u8> data) -> io::Result<usize> {
        auto& output = this->self();
        if (output.stall) return Ok(usize());
        const auto count = rstd::min(data.len(), usize(3));
        if (output.bytes.try_reserve(count).is_err())
            return Err(io::Error::from_kind({ io::ErrorKind::OutOfMemory }));
        output.bytes.extend_from_slice(data.subslice(usize(), count));
        return Ok(count);
    }

    auto flush() -> io::Result<empty> {
        ++this->self().flushes;
        return Ok(empty {});
    }
};
} // namespace rstd

namespace
{
using PixelFormat = licolor::PixelFormat;

auto image(u32 width, u32 height, PixelFormat format, slice<u8> bytes, liimage::Limits limits = {})
    -> liimage::Image {
    auto buffer = licolor::PixelBuffer::make(width, height, format, bytes.len()).unwrap();
    rstd::slice_::copy_from_slice(buffer.view_mut().bytes, bytes);
    return liimage::Image::from_pixels(rstd::move(buffer), limits).unwrap();
}
} // namespace

TEST(BmpWriter, WritesTopDownRgbWithZeroPaddingThroughShortWrites) {
    BmpOutput  output;
    const auto input   = "\x01\x02\x03\x04\x05\x06\x07\x08\x09"
                         "\x0a\x0b\x0c\x0d\x0e\x0f\x10\x11\x12"_bytes;
    auto       source  = image(u32(3),
                               u32(2),
                               PixelFormat::Rgb8,
                               input,
                               { .max_raster_bytes = usize(), .max_working_bytes = usize(9) });
    auto       written = rstd::move(source).write_bmp(dyn<io::Write>::from_ref(output), usize(78));
    ASSERT_TRUE(written.is_ok());
    EXPECT_EQ(output.flushes, 1u);
    const auto bytes = output.bytes.as_slice();
    ASSERT_EQ(bytes.len(), usize(78));
    EXPECT_EQ(bytes.subslice(usize(), usize(6)), "BM\x4e\x00\x00\x00"_bytes);
    EXPECT_EQ(bytes.subslice(usize(22), usize(4)), "\xfe\xff\xff\xff"_bytes);
    EXPECT_EQ(bytes.subslice(usize(54), usize(24)),
              "\x03\x02\x01\x06\x05\x04\x09\x08\x07\0\0\0"
              "\x0c\x0b\x0a\x0f\x0e\x0d\x12\x11\x10\0\0\0"_bytes);
    auto restored = liimage::Image::open(bytes).unwrap().materialize().unwrap();
    EXPECT_EQ(restored.bytes(), input);
}

TEST(BmpWriter, WritesIndexedGrayscale) {
    BmpOutput output;
    auto      source = image(u32(3), u32(1), PixelFormat::Gray8, "\x00\x7f\xff"_bytes);
    ASSERT_TRUE(rstd::move(source).write_bmp(dyn<io::Write>::from_ref(output)).is_ok());
    const auto bytes = output.bytes.as_slice();
    ASSERT_EQ(bytes.len(), usize(1082));
    EXPECT_EQ(bytes.subslice(usize(28), usize(2)), "\x08\x00"_bytes);
    EXPECT_EQ(bytes.subslice(usize(54 + 127 * 4), usize(4)), "\x7f\x7f\x7f\x00"_bytes);
    EXPECT_EQ(bytes.subslice(usize(1078), usize(4)), "\x00\x7f\xff\x00"_bytes);
    auto restored = liimage::Image::open(bytes).unwrap().materialize().unwrap();
    EXPECT_EQ(restored.bytes(), "\0\0\0\x7f\x7f\x7f\xff\xff\xff"_bytes);
}

TEST(BmpWriter, PreservesStraightAlphaInV4Bitfields) {
    struct Case {
        PixelFormat format;
        slice<u8>   input, bgra, rgba;
    };
    const Case cases[] {
        { PixelFormat::GrayAlpha8,
          "\x34\x00\x55\x7f"_bytes,
          "\x34\x34\x34\x00\x55\x55\x55\x7f"_bytes,
          "\x34\x34\x34\x00\x55\x55\x55\x7f"_bytes },
        { PixelFormat::Rgba8,
          "\x10\x20\x30\x00\x40\x50\x60\x7f"_bytes,
          "\x30\x20\x10\x00\x60\x50\x40\x7f"_bytes,
          "\x10\x20\x30\x00\x40\x50\x60\x7f"_bytes },
    };
    for (const auto& entry : cases) {
        BmpOutput output;
        auto      source =
            image(u32(2), u32(1), entry.format, entry.input, { .max_working_bytes = usize(8) });
        ASSERT_TRUE(rstd::move(source).write_bmp(dyn<io::Write>::from_ref(output)).is_ok());
        const auto bytes = output.bytes.as_slice();
        ASSERT_EQ(bytes.len(), usize(130));
        EXPECT_EQ(bytes.subslice(usize(14), usize(4)), "\x6c\x00\x00\x00"_bytes);
        EXPECT_EQ(bytes.subslice(usize(30), usize(4)), "\x03\x00\x00\x00"_bytes);
        EXPECT_EQ(bytes.subslice(usize(66), usize(4)), "\x00\x00\x00\xff"_bytes);
        EXPECT_EQ(bytes.subslice(usize(122), usize(8)), entry.bgra);
        auto restored = liimage::Image::open(bytes).unwrap().materialize().unwrap();
        EXPECT_TRUE(restored.format() == PixelFormat::Rgba8);
        EXPECT_EQ(restored.bytes(), entry.rgba);
    }
}

TEST(BmpWriter, PreflightsBudgetsAndPropagatesWriteErrors) {
    BmpOutput  output;
    auto       sink    = dyn<io::Write>::from_ref(output);
    const auto rgb     = "\x01\x02\x03"_bytes;
    auto       limited = image(u32(1), u32(1), PixelFormat::Rgb8, rgb).write_bmp(sink, usize(57));
    ASSERT_TRUE(limited.is_err());
    EXPECT_TRUE(limited.unwrap_err().is_LimitExceeded());
    auto row_limit =
        image(u32(1), u32(1), PixelFormat::Rgb8, rgb, { .max_working_bytes = usize(2) })
            .write_bmp(sink);
    ASSERT_TRUE(row_limit.is_err());
    EXPECT_TRUE(row_limit.unwrap_err().is_LimitExceeded());
    auto precision = image(u32(1), u32(1), PixelFormat::Gray16, "\x12\x34"_bytes).write_bmp(sink);
    ASSERT_TRUE(precision.is_err());
    EXPECT_TRUE(precision.unwrap_err().is_UnsupportedPixels());
    EXPECT_TRUE(output.bytes.is_empty());
    EXPECT_EQ(output.flushes, 0u);

    output.stall = true;
    auto stopped = image(u32(1), u32(1), PixelFormat::Rgb8, rgb).write_bmp(sink);
    ASSERT_TRUE(stopped.is_err());
    EXPECT_TRUE(stopped.unwrap_err().is_Io());
    EXPECT_EQ(output.flushes, 0u);
}

#if LITO_FEAT_PNG
TEST(BmpWriter, StreamsPngAndOnlyFlushesAfterSourceValidation) {
    lipng::Image png;
    png.header        = { u32(2), u32(2), lipng::ColorType::Rgb, u8(8), lipng::Interlace::None };
    const auto pixels = "\x01\x02\x03\x04\x05\x06\x07\x08\x09\x0a\x0b\x0c"_bytes;
    png.pixels.extend_from_slice(pixels);
    auto                  source = lipng::encode(png).unwrap();
    const liimage::Limits limits { .max_raster_bytes           = usize(),
                                   .max_working_bytes          = usize(1024),
                                   .allow_full_decode_fallback = false };
    BmpOutput             output;
    auto                  decoded = liimage::Image::open(source.as_slice(), limits).unwrap();
    ASSERT_TRUE(rstd::move(decoded).write_bmp(dyn<io::Write>::from_ref(output)).is_ok());
    EXPECT_EQ(output.flushes, 1u);
    auto restored = liimage::Image::open(output.bytes.as_slice()).unwrap().materialize().unwrap();
    EXPECT_EQ(restored.bytes(), pixels);

    const auto checksum = source.len() - usize(1);
    source[checksum]    = u8(source[checksum].get().to_primitive() ^ 1u);
    BmpOutput invalid;
    auto      corrupted = liimage::Image::open(source.as_slice(), limits).unwrap();
    auto      result    = rstd::move(corrupted).write_bmp(dyn<io::Write>::from_ref(invalid));
    ASSERT_TRUE(result.is_err());
    EXPECT_TRUE(result.unwrap_err().is_Png());
    EXPECT_EQ(invalid.flushes, 0u);
}

#endif
