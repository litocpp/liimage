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
constexpr auto partial_animation =
    "GIF89a\x02\x00\x02\x00\x81\x00\x00\x00\x00\x00\xff\x00\x00\x00\xff\x00\x00\x00\xff"
    "\x21\xff\x0bNETSCAPE2.0\x03\x01\x02\x00\x00"
    "\x21\xf9\x04\x04\x03\x00\x00\x00\x2c\x00\x00\x00\x00\x02\x00\x02\x00\x00"
    "\x02\x04\x0c\xc3\x30\x05\x00"
    "\x21\xf9\x04\x0c\x07\x00\x00\x00\x2c\x01\x00\x00\x00\x01\x00\x01\x00\x00"
    "\x02\x02\x54\x01\x00"
    "\x21\xf9\x04\x04\x02\x00\x00\x00\x2c\x00\x00\x01\x00\x01\x00\x01\x00\x00"
    "\x02\x02\x5c\x01\x00\x3b"_bytes;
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

TEST(GifAnimation, ExposesMetadataAndIndependentFrameImages) {
    auto opened = liimage::Animation::open(partial_animation);
    ASSERT_TRUE(opened.is_ok());
    auto animation = opened.unwrap();
    EXPECT_EQ(animation.loop_count(), u32(3));
    EXPECT_EQ(animation.info().width, u32(2));
    EXPECT_EQ(animation.info().height, u32(2));
    EXPECT_TRUE(animation.info().pixel_format == licolor::PixelFormat::Rgba8);

    auto first = animation.next_frame().unwrap().unwrap();
    EXPECT_EQ(first.delay_ms, u32(30));
    EXPECT_TRUE(first.disposal == liimage::Disposal::Keep);
    EXPECT_TRUE(first.image.info().format == liimage::Format::Gif);
    EXPECT_TRUE(first.image.info().access == liimage::Access::Random);

    auto second = animation.next_frame().unwrap().unwrap();
    EXPECT_EQ(second.delay_ms, u32(70));
    EXPECT_TRUE(second.disposal == liimage::Disposal::Previous);
    EXPECT_EQ(second.source_rect.x, u32(1));
    EXPECT_EQ(second.source_rect.y, u32());
    EXPECT_EQ(second.source_rect.width, u32(1));
    EXPECT_EQ(second.source_rect.height, u32(1));

    auto third = animation.next_frame().unwrap().unwrap();
    EXPECT_EQ(third.delay_ms, u32(20));
    EXPECT_TRUE(animation.next_frame().unwrap().is_none());

    auto first_pixels = rstd::move(first.image).materialize().unwrap();
    EXPECT_EQ(first_pixels.bytes(),
              "\xff\x00\x00\xff\xff\x00\x00\xff"
              "\xff\x00\x00\xff\xff\x00\x00\xff"_bytes);
    auto         region = rstd::move(second.image).tile_cache().unwrap().region().unwrap();
    array<u8, 4> storage {};
    auto         output = licolor::PixelViewMut {
        u32(1), u32(1), licolor::PixelFormat::Rgba8, usize(4), storage.as_mut_slice()
    };
    ASSERT_TRUE(region.prepare_to({ u32(1), u32(), u32(1), u32(1) }, output).is_ok());
    EXPECT_EQ(storage.as_slice(), "\x00\xff\x00\xff"_bytes);
    EXPECT_TRUE(region.finish().is_ok());

    auto third_pixels = rstd::move(third.image).materialize().unwrap();
    EXPECT_EQ(third_pixels.bytes(),
              "\xff\x00\x00\xff\xff\x00\x00\xff"
              "\x00\x00\xff\xff\xff\x00\x00\xff"_bytes);
}

TEST(GifAnimation, LeavesReaderAtTrailer) {
    Vec<u8> bytes;
    bytes.extend_from_slice(animated);
    bytes.extend_from_slice("next image"_bytes);
    usize position {};
    auto  opened = liimage::Animation::open(
        CountingInput { bytes.as_slice(), mut_ref<usize>::from_ref(position) });
    ASSERT_TRUE(opened.is_ok());
    auto animation = opened.unwrap();
    EXPECT_EQ(animation.loop_count(), u32());
    ASSERT_TRUE(animation.next_frame().unwrap().is_some());
    EXPECT_LT(position, animated.len());
    ASSERT_TRUE(animation.next_frame().unwrap().is_some());
    EXPECT_TRUE(animation.next_frame().unwrap().is_none());
    EXPECT_EQ(position, animated.len());
    EXPECT_TRUE(animation.next_frame().unwrap().is_none());
    EXPECT_EQ(position, animated.len());
}

TEST(GifSource, CanDisableStillDecodeWithoutDisablingAnimation) {
    liimage::Limits limits { .allow_gif_first_frame = false };
    auto            still = liimage::Image::open(animated, limits);
    ASSERT_TRUE(still.is_err());
    EXPECT_TRUE(still.unwrap_err().kind() == liimage::ErrorKind::Unsupported);
    auto playback = liimage::Animation::open(animated, limits);
    ASSERT_TRUE(playback.is_ok());
    EXPECT_TRUE(playback->next_frame().unwrap().is_some());
}

TEST(GifAnimation, ReportsTruncatedTrailerAfterFrames) {
    auto opened = liimage::Animation::open(animated.subslice(usize(), animated.len() - usize(1)));
    ASSERT_TRUE(opened.is_ok());
    auto animation = opened.unwrap();
    ASSERT_TRUE(animation.next_frame().unwrap().is_some());
    ASSERT_TRUE(animation.next_frame().unwrap().is_some());
    auto truncated = animation.next_frame();
    ASSERT_TRUE(truncated.is_err());
    EXPECT_TRUE(truncated.unwrap_err().is_Gif());
    auto again = animation.next_frame();
    ASSERT_TRUE(again.is_err());
    EXPECT_TRUE(again.unwrap_err().is_InvalidState());
}

TEST(GifAnimation, ProbesSignatureAndHonorsLimits) {
    auto unknown = liimage::Animation::open("not a GIF"_bytes);
    ASSERT_TRUE(unknown.is_err());
    EXPECT_TRUE(unknown.unwrap_err().is_UnknownFormat());

    auto fallback = liimage::Animation::open(animated, { .allow_full_decode_fallback = false });
    ASSERT_TRUE(fallback.is_err());
    EXPECT_TRUE(fallback.unwrap_err().is_UnsupportedAccess());

    auto limited =
        liimage::Animation::open(animated, { .max_input_bytes = animated.len() - usize(1) });
    ASSERT_TRUE(limited.is_err());
    EXPECT_TRUE(limited.unwrap_err().is_LimitExceeded());
}

TEST(GifAnimation, SessionsShareScratchBudgetAndReleaseItOnFailure) {
    auto  measurement = rstd::alloc::BudgetAllocator<>::try_make(usize(128 * 1024)).unwrap();
    usize idle {}, peak {};
    {
        auto allocator = rstd::alloc::SharedAllocator::make(measurement.clone());
        auto animation =
            liimage::Animation::open(partial_animation, {}, rstd::move(allocator)).unwrap();
        idle = measurement.statistics().live_bytes;
        ASSERT_TRUE(animation.next_frame().unwrap().is_some());
        peak = measurement.statistics().peak_bytes;
    }
    ASSERT_GT(peak, idle + usize(16));
    ASSERT_EQ(measurement.statistics().live_bytes, usize());

    auto budget    = rstd::alloc::BudgetAllocator<>::try_make(peak + idle - usize(1)).unwrap();
    auto allocator = rstd::alloc::SharedAllocator::make(budget.clone());
    auto first     = liimage::Animation::open(partial_animation, {}, allocator.clone()).unwrap();
    auto second    = liimage::Animation::open(partial_animation, {}, allocator.clone()).unwrap();
    ASSERT_EQ(budget.statistics().live_bytes, idle + idle);

    auto blocked = second.next_frame();
    ASSERT_TRUE(blocked.is_err());
    EXPECT_TRUE(blocked.unwrap_err().kind() == liimage::ErrorKind::Allocation);
    EXPECT_EQ(budget.statistics().failures, usize(1));
    EXPECT_EQ(budget.statistics().live_bytes, idle);
    EXPECT_TRUE(first.next_frame().unwrap().is_some());
}

TEST(GifAnimation, OnlyRetainedFrameRemainsChargedAfterTrailer) {
    using rstd::alloc::BudgetAllocator;
    using rstd::alloc::SharedAllocator;
    auto work      = BudgetAllocator<>::try_make(usize(128 * 1024)).unwrap();
    auto output    = BudgetAllocator<>::try_make(usize(4096)).unwrap();
    auto animation = liimage::Animation::open(partial_animation,
                                              {},
                                              { SharedAllocator::make(work.clone()),
                                                SharedAllocator::make(output.clone()) })
                         .unwrap();
    {
        auto retained = animation.next_frame().unwrap().unwrap();
        ASSERT_TRUE(animation.next_frame().unwrap().is_some());
        ASSERT_TRUE(animation.next_frame().unwrap().is_some());
        EXPECT_TRUE(animation.next_frame().unwrap().is_none());
        EXPECT_EQ(animation.loop_count(), u32(3));
        EXPECT_EQ(animation.info().width, u32(2));
        EXPECT_EQ(output.statistics().live_bytes, usize(16));
        auto pixels = rstd::move(retained.image).materialize().unwrap();
        EXPECT_EQ(pixels.bytes().len(), usize(16));
        EXPECT_EQ(work.statistics().live_bytes, usize());
        EXPECT_EQ(output.statistics().live_bytes, usize(16));
    }
    EXPECT_EQ(output.statistics().live_bytes, usize());
}
