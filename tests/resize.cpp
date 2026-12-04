#include <rstd/test/gtest.hpp>
import liimage;
import lipng;

using namespace rstd::prelude;
using namespace rstd::literals;
namespace io = rstd::io;

namespace
{
auto pixel_image(u32                  width,
                 u32                  height,
                 licolor::PixelFormat format,
                 slice<u8>            bytes,
                 liimage::Limits      limits = {}) -> liimage::Image {
    auto pixels = licolor::PixelBuffer::make(width, height, format, bytes.len()).unwrap();
    rstd::mem::memcpy(pixels.bytes_mut().as_raw_ptr(), bytes.as_raw_ptr(), bytes.len());
    return liimage::Image::from_pixels(rstd::move(pixels), limits).unwrap();
}

auto gray_png(u32 height) -> Vec<u8> {
    lipng::Image image;
    image.header = { u32(11), height, lipng::ColorType::Grayscale, u8(8), lipng::Interlace::None };
    for (u32 y {}; y < height; ++y) image.pixels.extend_from_slice("77777777777"_bytes);
    return lipng::encode(image, { .idat_chunk_bytes = u32(13) }).unwrap();
}
} // namespace

TEST(ImageResize, FiltersPixelCentersAcrossCropsAndSkippedRows) {
    auto image = pixel_image(
        u32(3), u32(3), licolor::PixelFormat::Gray8, "\x07\x08\x09\x0a\x11\xa1\x0b\x57\xe7"_bytes);
    auto cropped = rstd::move(image).crop({ u32(1), u32(1), u32(2), u32(2) });
    ASSERT_TRUE(cropped.is_ok());
    auto scaled = rstd::move(cropped.unwrap()).resize(u32(3), u32(3));
    ASSERT_TRUE(scaled.is_ok());
    auto right = rstd::move(scaled.unwrap()).crop({ u32(1), u32(), u32(2), u32(3) });
    ASSERT_TRUE(right.is_ok());
    auto region = rstd::move(right.unwrap()).region().unwrap();
    EXPECT_TRUE(region.info().access == liimage::Access::ForwardRows);
    auto output =
        licolor::PixelBuffer::make(u32(2), u32(2), licolor::PixelFormat::Gray8, usize(4)).unwrap();
    const liimage::Rect rect { u32(), u32(1), u32(2), u32(2) };
    ASSERT_TRUE(region.prepare_to(rect, output.view_mut()).is_ok());
    EXPECT_EQ(output.bytes(), "\x7c\xd6\xa8\xff"_bytes);
    auto overlap = region.prepare_to(rect, output.view_mut());
    ASSERT_TRUE(overlap.is_err());
    EXPECT_TRUE(overlap.unwrap_err().is_UnsupportedAccess());
    EXPECT_TRUE(region.finish().is_ok());
}

TEST(ImageResize, ReducesNonuniformStripsAcrossAccumulatorReuse) {
    auto image =
        pixel_image(u32(1),
                    u32(17),
                    licolor::PixelFormat::Gray8,
                    "\x13\xc9\x04\xe6\x07\x2c\x5f\x12\x99\xf1\xc9\x0b\x0e\x68\x77\x59\x93"_bytes);
    auto reduced = rstd::move(image).resize(u32(1), u32(9));
    ASSERT_TRUE(reduced.is_ok());
    auto region = rstd::move(reduced.unwrap()).region().unwrap();
    auto output =
        licolor::PixelBuffer::make(u32(1), u32(9), licolor::PixelFormat::Gray8, usize(9)).unwrap();
    const auto first = output.view_mut().subview(u32(), u32(), u32(1), u32(6)).unwrap();
    ASSERT_TRUE(region.prepare_to({ u32(), u32(), u32(1), u32(6) }, first).is_ok());
    const auto last = output.view_mut().subview(u32(), u32(6), u32(1), u32(3)).unwrap();
    ASSERT_TRUE(region.prepare_to({ u32(), u32(6), u32(1), u32(3) }, last).is_ok());
    EXPECT_EQ(output.bytes(), "\x57\x7f\x42\x29\x98\xbb\x0d\x6d\x78"_bytes);
    EXPECT_TRUE(region.finish().is_ok());
}

TEST(ImageResize, PremultipliesSixteenBitAlphaBeforeResampling) {
    auto image  = pixel_image(u32(2),
                              u32(1),
                              licolor::PixelFormat::GrayAlpha16,
                              "\x12\x34\xff\xff\xa0\x01\x00\x00"_bytes);
    auto scaled = rstd::move(image).resize(u32(3), u32(1));
    ASSERT_TRUE(scaled.is_ok());
    auto output = rstd::move(scaled.unwrap()).materialize();
    ASSERT_TRUE(output.is_ok());
    auto pixels = output.unwrap();
    EXPECT_TRUE(pixels.format() == licolor::PixelFormat::GrayAlpha16);
    EXPECT_EQ(pixels.bytes(), "\x12\x34\xff\xff\x12\x34\x80\x00\x00\x00\x00\x00"_bytes);
}

TEST(ImageResize, ThumbnailFitsBoundsAndKeepsUnchangedPixels) {
    const auto bytes = "\xff\x01\x02\x00\xff\x02\x02\x00\xff\x03\x02\x00"
                       "\xff\x04\x02\x00\xff\x05\x02\x00\xff\x06\x02\x00"_bytes;
    auto       unchanged =
        pixel_image(u32(3), u32(2), licolor::PixelFormat::Rgba8, bytes).thumbnail(u32(5), u32(4));
    ASSERT_TRUE(unchanged.is_ok());
    auto original = unchanged.unwrap();
    EXPECT_TRUE(original.info().access == liimage::Access::Random);
    auto output = rstd::move(original).materialize();
    ASSERT_TRUE(output.is_ok());
    auto pixels = output.unwrap();
    EXPECT_EQ(pixels.width(), u32(3));
    EXPECT_EQ(pixels.height(), u32(2));
    EXPECT_EQ(pixels.bytes(), bytes);

    auto fitted =
        pixel_image(u32(3), u32(2), licolor::PixelFormat::Rgba8, bytes).thumbnail(u32(2), u32(2));
    ASSERT_TRUE(fitted.is_ok());
    auto thumbnail = fitted.unwrap();
    EXPECT_EQ(thumbnail.info().width, u32(2));
    EXPECT_EQ(thumbnail.info().height, u32(1));
    auto narrow = pixel_image(u32(1), u32(8), licolor::PixelFormat::Gray8, "12345678"_bytes)
                      .thumbnail(u32(3), u32(2));
    ASSERT_TRUE(narrow.is_ok());
    auto clamped = narrow.unwrap();
    EXPECT_EQ(clamped.info().width, u32(1));
    EXPECT_EQ(clamped.info().height, u32(2));
    auto empty =
        pixel_image(u32(3), u32(2), licolor::PixelFormat::Rgba8, bytes).thumbnail(u32(), u32(2));
    ASSERT_TRUE(empty.is_err());
    EXPECT_TRUE(empty.unwrap_err().is_InvalidRegion());
}

TEST(ImageResize, BoundsVerticalReductionBuffersForPngStrips) {
    liimage::Limits limits;
    limits.max_raster_bytes           = usize(1);
    limits.max_working_bytes          = usize(1024);
    limits.allow_full_decode_fallback = false;
    usize used {};
    for (const auto height : { u32(17), u32(8193) }) {
        auto bytes  = gray_png(height);
        auto opened = liimage::Image::open(bytes.as_slice(), limits);
        ASSERT_TRUE(opened.is_ok());
        auto image = opened.unwrap();
        EXPECT_TRUE(image.info().access == liimage::Access::ForwardRows);
        auto scaled = rstd::move(image).resize(u32(3), u32(2));
        ASSERT_TRUE(scaled.is_ok());
        auto region = rstd::move(scaled.unwrap()).region().unwrap();
        EXPECT_TRUE(region.info().format == liimage::Format::Png);
        auto strip =
            licolor::PixelBuffer::make(u32(3), u32(1), licolor::PixelFormat::Gray8, usize(3))
                .unwrap();
        for (u32 y {}; y < u32(2); ++y) {
            ASSERT_TRUE(region.prepare_to({ u32(), y, u32(3), u32(1) }, strip.view_mut()).is_ok());
            EXPECT_EQ(strip.bytes(), "777"_bytes);
        }
        const auto current = region.resize_buffer_bytes();
        EXPECT_LT(usize(), current);
        EXPECT_LE(current, limits.max_working_bytes);
        if (used != usize()) EXPECT_EQ(current, used);
        used = current;
        EXPECT_TRUE(region.finish().is_ok());
        EXPECT_EQ(region.resize_buffer_bytes(), usize());
    }

    limits.max_working_bytes = usize(1);
    auto bytes               = gray_png(u32(17));
    auto native              = lipng::to_pixels(lipng::decode(bytes.as_slice()).unwrap()).unwrap();
    auto memory              = liimage::Image::from_pixels(rstd::move(native), limits).unwrap();
    auto limited             = rstd::move(memory).resize(u32(3), u32(2));
    ASSERT_TRUE(limited.is_err());
    EXPECT_TRUE(limited.unwrap_err().is_LimitExceeded());
}

TEST(ImageResize, WritesResizedBaselineJpegAsPng) {
    Vec<u8> jpeg;
    jpeg.extend_from_slice("\xff\xd8\xff\xdb\x00\x43\x00"_bytes);
    for (u32 i {}; i < u32(64); ++i) jpeg.push(u8(8));
    jpeg.extend_from_slice("\xff\xc0\x00\x0b\x08\x00\x11\x00\x01\x01\x01\x11\x00"
                           "\xff\xda\x00\x08\x01\x01\x00\x00\x3f\x00\x28\xa2\xbf\xff\xd9"_bytes);
    liimage::Limits limits;
    limits.allow_full_decode_fallback = false;
    limits.max_raster_bytes           = usize(1);
    limits.max_jpeg_coefficient_bytes = usize(256);
    auto opened                       = liimage::Image::open(jpeg.as_slice(), limits);
    ASSERT_TRUE(opened.is_ok());
    auto source = opened.unwrap();
    EXPECT_TRUE(source.info().access == liimage::Access::ForwardRows);
    auto resized = rstd::move(source).thumbnail(u32(1), u32(5));
    ASSERT_TRUE(resized.is_ok());
    auto image = resized.unwrap();
    EXPECT_TRUE(image.info().format == liimage::Format::Jpeg);
    auto writer = io::Cursor(Vec<u8> {});
    auto sink   = dyn<io::Write>::from_ref(writer);
    ASSERT_TRUE(rstd::move(image).write_png(sink).is_ok());
    auto decoded = lipng::decode(writer.get_ref().as_slice());
    ASSERT_TRUE(decoded.is_ok());
    auto png = decoded.unwrap();
    EXPECT_EQ(png.header.width, u32(1));
    EXPECT_EQ(png.header.height, u32(5));
    EXPECT_EQ(png.pixels.as_slice(), "\x80\x80\x80\x80\x80"_bytes);
}

TEST(ImageResize, FinishStillValidatesUnreadSourceRows) {
    auto bytes  = gray_png(u32(61));
    auto last   = bytes.len() - usize(1);
    bytes[last] = u8(bytes[last].get().to_primitive() ^ 1u);
    auto opened = liimage::Image::open(bytes.as_slice());
    ASSERT_TRUE(opened.is_ok());
    auto resized = rstd::move(opened.unwrap()).resize(u32(3), u32(19));
    ASSERT_TRUE(resized.is_ok());
    auto region = rstd::move(resized.unwrap()).region().unwrap();
    auto strip =
        licolor::PixelBuffer::make(u32(3), u32(1), licolor::PixelFormat::Gray8, usize(3)).unwrap();
    ASSERT_TRUE(region.prepare_to({ u32(), u32(), u32(3), u32(1) }, strip.view_mut()).is_ok());
    auto finished = region.finish();
    ASSERT_TRUE(finished.is_err());
    EXPECT_TRUE(finished.unwrap_err().is_Png());
}
