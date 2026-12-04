#include <rstd/test/gtest.hpp>
import liimage;

using namespace rstd::prelude;
using namespace rstd::literals;
namespace io = rstd::io;

namespace
{
struct CountingInput {
    slice<u8>      bytes;
    mut_ref<usize> position;
};
} // namespace

namespace rstd
{
template<>
struct Impl<io::Read, CountingInput> : DefaultInImpl<io::Read, CountingInput> {
    auto read(mut_ref<u8[]> output) -> io::Result<usize> {
        auto&      input    = this->self();
        auto&      position = input.position.get_mut();
        const auto count    = rstd::min(output.len(), input.bytes.len() - position);
        rstd::slice_::copy_from_slice(output.subslice(usize(), count),
                                      input.bytes.subslice(position, count));
        position += count;
        return Ok(count);
    }
};
} // namespace rstd

namespace
{
constexpr auto animated      = "\x47\x49\x46\x38\x39\x61\x03\x00\x02\x00\x81\x00\x00\x00\x00\x00"
                               "\x11\x22\x33\x44\x55\x66\x77\x88\x99\x21\xff\x0b\x4e\x45\x54\x53"
                               "\x43\x41\x50\x45\x32\x2e\x30\x03\x01\x00\x00\x00\x21\xfe\x0b\x47"
                               "\x49\x46\x20\x63\x6f\x6d\x6d\x65\x6e\x74\x00\x2c\x00\x00\x00\x00"
                               "\x03\x00\x02\x00\x00\x02\x01\x0c\x01\xc5\x01\x11\x01\x1c\x01\x55"
                               "\x00\x2c\x00\x00\x00\x00\x03\x00\x02\x00\x00\x02\x01\x0c\x01\xc3"
                               "\x01\x30\x01\x0c\x01\x53\x00\x3b"_bytes;
constexpr auto opaque_pixels = "\x11\x22\x33\xff\x44\x55\x66\xff\x77\x88\x99\xff\x00\x00\x00\xff"
                               "\x77\x88\x99\xff\x44\x55\x66\xff"_bytes;
} // namespace

TEST(GifSource, DelaysMaterializationAndStopsAtTrailer) {
    Vec<u8> bytes;
    bytes.extend_from_slice(animated);
    bytes.extend_from_slice("next image"_bytes);
    usize position {};
    auto  opened = liimage::Image::open(
        CountingInput { bytes.as_slice(), mut_ref<usize>::from_ref(position) });
    ASSERT_TRUE(opened.is_ok());
    auto image = opened.unwrap();
    EXPECT_TRUE(image.info().format == liimage::Format::Gif);
    EXPECT_TRUE(image.info().access == liimage::Access::Materialize);
    EXPECT_TRUE(image.info().pixel_format == licolor::PixelFormat::Rgba8);
    EXPECT_EQ(image.info().width, u32(3));
    EXPECT_EQ(image.info().height, u32(2));
    EXPECT_LT(position, animated.len());
    auto decoded = rstd::move(image).materialize();
    ASSERT_TRUE(decoded.is_ok());
    auto pixels = decoded.unwrap();
    EXPECT_EQ(pixels.bytes(), opaque_pixels);
    EXPECT_EQ(position, animated.len());
}

TEST(GifSource, PreparesOutOfOrderRectanglesAndPreservesPadding) {
    auto opened = liimage::Image::open(animated);
    ASSERT_TRUE(opened.is_ok());
    auto evaluation = opened.unwrap().region();
    ASSERT_TRUE(evaluation.is_ok());
    auto          region = evaluation.unwrap();
    array<u8, 12> storage {};
    const auto    destination = licolor::PixelViewMut {
        u32(2), u32(1), licolor::PixelFormat::Rgba8, usize(12), storage.as_mut_slice()
    };
    ASSERT_TRUE(region.prepare_to({ u32(1), u32(1), u32(2), u32(1) }, destination).is_ok());
    EXPECT_EQ(storage.as_slice(), "\x77\x88\x99\xff\x44\x55\x66\xff\0\0\0\0"_bytes);
    EXPECT_TRUE(region.info().access == liimage::Access::Random);
    ASSERT_TRUE(region.prepare_to({ u32(), u32(), u32(2), u32(1) }, destination).is_ok());
    EXPECT_EQ(storage.as_slice(), "\x11\x22\x33\xff\x44\x55\x66\xff\0\0\0\0"_bytes);
    EXPECT_TRUE(region.finish().is_ok());
}

TEST(GifSource, ThumbnailMatchesEquivalentMemoryImage) {
    auto expected_pixels =
        licolor::PixelBuffer::make(u32(3), u32(2), licolor::PixelFormat::Rgba8, opaque_pixels.len())
            .unwrap();
    rstd::slice_::copy_from_slice(expected_pixels.view_mut().bytes, opaque_pixels);
    auto expected = liimage::Image::from_pixels(rstd::move(expected_pixels))
                        .unwrap()
                        .thumbnail(u32(2), u32(2))
                        .unwrap()
                        .materialize()
                        .unwrap();
    auto opened   = liimage::Image::open(animated);
    ASSERT_TRUE(opened.is_ok());
    auto thumb = opened.unwrap().thumbnail(u32(2), u32(2));
    ASSERT_TRUE(thumb.is_ok());
    auto decoded = thumb.unwrap().materialize();
    ASSERT_TRUE(decoded.is_ok());
    auto pixels = decoded.unwrap();
    EXPECT_EQ(pixels.width(), u32(2));
    EXPECT_EQ(pixels.height(), u32(1));
    EXPECT_EQ(pixels.bytes(), expected.bytes());
}

TEST(GifSource, HonorsFullDecodeFallbackPolicy) {
    auto opened = liimage::Image::open(animated, { .allow_full_decode_fallback = false });
    ASSERT_TRUE(opened.is_ok());
    auto decoded = opened.unwrap().materialize();
    ASSERT_TRUE(decoded.is_err());
    EXPECT_TRUE(decoded.unwrap_err().is_UnsupportedAccess());
}

TEST(GifSource, FinishReportsTruncatedTrailer) {
    auto opened = liimage::Image::open(animated.subslice(usize(), animated.len() - usize(1)));
    ASSERT_TRUE(opened.is_ok());
    auto region   = opened.unwrap().region().unwrap();
    auto finished = region.finish();
    ASSERT_TRUE(finished.is_err());
    EXPECT_TRUE(finished.unwrap_err().is_Gif());
}
