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
auto pixel_image(u32                  width,
                 u32                  height,
                 licolor::PixelFormat format,
                 slice<u8>            bytes,
                 liimage::Limits      limits = {}) -> liimage::Image {
    auto pixels = licolor::PixelBuffer::make(width, height, format, bytes.len()).unwrap();
    rstd::slice_::copy_from_slice(pixels.view_mut().bytes, bytes);
    return liimage::Image::from_pixels(rstd::move(pixels), limits).unwrap();
}

#if LITO_FEAT_PNG
auto gray_png(u32 height) -> Vec<u8> {
    lipng::Image image;
    image.header = { u32(11), height, lipng::ColorType::Grayscale, u8(8), lipng::Interlace::None };
    for (u32 y {}; y < height; ++y) image.pixels.extend_from_slice("77777777777"_bytes);
    return lipng::encode(image, { .idat_chunk_bytes = u32(13) }).unwrap();
}
#endif

} // namespace

TEST(ImageResize, FiltersPixelCentersAcrossCropsAndRepeatedReads) {
    auto image = pixel_image(
        u32(3), u32(3), licolor::PixelFormat::Gray8, "\x07\x08\x09\x0a\x11\xa1\x0b\x57\xe7"_bytes);
    auto cropped = rstd::move(image).crop({ u32(1), u32(1), u32(2), u32(2) });
    ASSERT_TRUE(cropped.is_ok());
    auto scaled = rstd::move(cropped.unwrap()).resize(u32(3), u32(3));
    ASSERT_TRUE(scaled.is_ok());
    auto right = rstd::move(scaled.unwrap()).crop({ u32(1), u32(), u32(2), u32(3) });
    ASSERT_TRUE(right.is_ok());
    auto region = rstd::move(right.unwrap()).region().unwrap();
    EXPECT_TRUE(region.info().access == liimage::Access::Random);
    auto output =
        licolor::PixelBuffer::make(u32(2), u32(2), licolor::PixelFormat::Gray8, usize(4)).unwrap();
    const liimage::Rect rect { u32(), u32(1), u32(2), u32(2) };
    ASSERT_TRUE(region.prepare_to(rect, output.view_mut()).is_ok());
    EXPECT_EQ(output.bytes(), "\x7c\xd6\xa8\xff"_bytes);
    ASSERT_TRUE(region.prepare_to(rect, output.view_mut()).is_ok());
    EXPECT_EQ(output.bytes(), "\x7c\xd6\xa8\xff"_bytes);
    EXPECT_TRUE(region.finish().is_ok());
}

TEST(ImageResize, PreparesNarrowRectanglesWithoutFullWidthScratch) {
    liimage::Limits limits;
    limits.max_working_bytes = usize(1024);
    limits.max_raster_bytes  = usize();
    auto pixels =
        licolor::PixelBuffer::make(u32(2048), u32(40), licolor::PixelFormat::Gray8, usize(81920))
            .unwrap();
    auto bytes = pixels.view_mut().bytes;
    for (usize i {}; i < bytes.len(); ++i) {
        const auto n = i.to_primitive();
        bytes[i]     = u8((n * 17 + (n / 2048) * 23 + (n % 2048) / 7 * 19) % 251 + 1);
    }
    auto image = liimage::Image::from_pixels(rstd::move(pixels), limits).unwrap();
    auto crop  = rstd::move(image).crop({ u32(11), u32(2), u32(2003), u32(32) });
    ASSERT_TRUE(crop.is_ok());
    auto resize = rstd::move(crop.unwrap()).resize(u32(2389), u32(41));
    ASSERT_TRUE(resize.is_ok());
    auto region = rstd::move(resize.unwrap()).region();
    ASSERT_TRUE(region.is_ok());
    auto evaluation = region.unwrap();
    EXPECT_TRUE(evaluation.info().access == liimage::Access::Random);

    array<u8, 27> storage;
    for (usize i {}; i < usize(27); ++i) storage[i] = u8(0xa5);
    const liimage::Rect edge { u32(2384), u32(38), u32(5), u32(3) };
    auto                destination = licolor::PixelViewMut {
        edge.width, edge.height, licolor::PixelFormat::Gray8, usize(9), storage.as_mut_slice()
    };
    // Reference bytes from a direct two-dimensional Lanczos3 sum.
    const auto edge_pixels = "\x8d\x95\xb2\xda\xe3\xa5\xa5\xa5\xa5"
                             "\x62\x70\x7a\x85\x92\xa5\xa5\xa5\xa5"
                             "\x44\x50\x5e\x6e\x7a\xa5\xa5\xa5\xa5"_bytes;
    ASSERT_TRUE(evaluation.prepare_to(edge, destination).is_ok());
    EXPECT_EQ(storage.as_slice(), edge_pixels);
    EXPECT_LE(evaluation.resize_buffer_bytes(), limits.max_working_bytes);

    const liimage::Rect earlier { u32(200), u32(3), u32(7), u32(1) };
    auto                earlier_pixels = licolor::PixelBuffer::make(
                                             earlier.width, earlier.height, licolor::PixelFormat::Gray8, usize(7))
                                             .unwrap();
    ASSERT_TRUE(evaluation.prepare_to(earlier, earlier_pixels.view_mut()).is_ok());
    EXPECT_EQ(earlier_pixels.bytes(), "\x30\x20\x34\x46\x73\x85\x8b"_bytes);
    ASSERT_TRUE(evaluation.prepare_to(edge, destination).is_ok());
    EXPECT_EQ(storage.as_slice(), edge_pixels);
    EXPECT_TRUE(evaluation.finish().is_ok());
}

#if LITO_FEAT_PNG
TEST(ImageResize, ReducesNonuniformStripsInBothEvaluationModes) {
    const auto pixels =
        "\x13\xc9\x04\xe6\x07\x2c\x5f\x12\x99\xf1\xc9\x0b\x0e\x68\x77\x59\x93"_bytes;
    lipng::Image fixture;
    fixture.header = {
        u32(1), u32(17), lipng::ColorType::Grayscale, u8(8), lipng::Interlace::None
    };
    fixture.pixels.extend_from_slice(pixels);
    auto encoded = lipng::encode(fixture).unwrap();
    for (const bool stream : { false, true }) {
        auto image   = stream ? liimage::Image::open(encoded.as_slice()).unwrap()
                              : pixel_image(u32(1), u32(17), licolor::PixelFormat::Gray8, pixels);
        auto reduced = rstd::move(image).resize(u32(1), u32(9));
        ASSERT_TRUE(reduced.is_ok());
        auto region = rstd::move(reduced.unwrap()).region().unwrap();
        EXPECT_TRUE(region.info().access ==
                    (stream ? liimage::Access::Windowed : liimage::Access::Random));
        auto output =
            licolor::PixelBuffer::make(u32(1), u32(9), licolor::PixelFormat::Gray8, usize(9))
                .unwrap();
        const auto first = output.view_mut().subview(u32(), u32(), u32(1), u32(6)).unwrap();
        ASSERT_TRUE(region.prepare_to({ u32(), u32(), u32(1), u32(6) }, first).is_ok());
        const auto last = output.view_mut().subview(u32(), u32(6), u32(1), u32(3)).unwrap();
        ASSERT_TRUE(region.prepare_to({ u32(), u32(6), u32(1), u32(3) }, last).is_ok());
        EXPECT_EQ(output.bytes(), "\x57\x7f\x42\x29\x98\xbb\x0d\x6d\x78"_bytes);
        EXPECT_TRUE(region.finish().is_ok());
    }
}

#endif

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

#if LITO_FEAT_PNG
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
        EXPECT_TRUE(image.info().access == liimage::Access::Windowed);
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
    auto scaled              = rstd::move(memory).resize(u32(3), u32(2));
    ASSERT_TRUE(scaled.is_ok());
    auto region = rstd::move(scaled.unwrap()).region().unwrap();
    auto output =
        licolor::PixelBuffer::make(u32(3), u32(2), licolor::PixelFormat::Gray8, usize(6)).unwrap();
    auto limited = region.prepare_to({ u32(), u32(), u32(3), u32(2) }, output.view_mut());
    ASSERT_TRUE(limited.is_err());
    EXPECT_TRUE(limited.unwrap_err().is_LimitExceeded());
}

#endif

#if LITO_FEAT_PNG && LITO_FEAT_JPEG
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
    EXPECT_TRUE(source.info().access == liimage::Access::Windowed);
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

#endif

#if LITO_FEAT_PNG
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

#endif
