#include <rstd/test/gtest.hpp>
import liimage;

using namespace rstd::prelude;
using namespace rstd::literals;
namespace io = rstd::io;

namespace
{
struct CountingInput {
    slice<u8> bytes;
    usize&    position;
};
} // namespace

namespace rstd
{
template<>
struct Impl<io::Read, CountingInput> : DefaultInImpl<io::Read, CountingInput> {
    auto read(mut_ref<u8[]> output) -> io::Result<usize> {
        auto& input    = this->self();
        auto& position = input.position;
        auto  count    = rstd::min(output.len(), input.bytes.len() - position);
        for (usize i {}; i < count; ++i) output[i] = input.bytes[position + i];
        position += count;
        return Ok(count);
    }
};
} // namespace rstd

namespace
{
constexpr auto encoded = "\x52\x49\x46\x46\x44\x00\x00\x00\x57\x45\x42\x50\x56\x50\x38\x4c"
                         "\x38\x00\x00\x00\x2f\x02\x40\x00\x10\x2f\x20\x16\x4c\x43\x04\x5d"
                         "\x89\x4c\x20\x9b\x38\x44\x72\x7f\xb8\x26\x16\x4c\x43\x12\x9d\x41"
                         "\x8c\x40\xd2\x06\x96\x6c\xd5\x96\xec\xcd\x4e\x5c\xef\x81\x18\x42"
                         "\x20\x10\xa0\x8c\x15\x4b\x7c\x12\xd1\xff\x58\x0f"_bytes;

constexpr auto rgba = "\x10\x20\x30\x00\x40\x50\x60\x40\x70\x80\x90\xff"
                      "\xa0\xb0\xc0\x80\xd0\xe0\xf0\x01\x12\x13\x14\xfe"_bytes;

constexpr auto animated = "\x52\x49\x46\x46\x88\x00\x00\x00\x57\x45\x42\x50\x56\x50\x38\x58"
                          "\x0a\x00\x00\x00\x12\x00\x00\x00\x03\x00\x00\x01\x00\x00\x41\x4e"
                          "\x49\x4d\x06\x00\x00\x00\xf4\x72\x35\x67\x03\x00\x41\x4e\x4d\x46"
                          "\x2a\x00\x00\x00\x00\x00\x00\x00\x00\x00\x01\x00\x00\x01\x00\x00"
                          "\x11\x00\x00\x02\x56\x50\x38\x4c\x11\x00\x00\x00\x2f\x01\x40\x00"
                          "\x00\x07\x50\x88\x82\x16\xa4\xff\x81\x88\xe8\x7f\x00\x00\x41\x4e"
                          "\x4d\x46\x2a\x00\x00\x00\x01\x00\x00\x00\x00\x00\x01\x00\x00\x01"
                          "\x00\x00\x1d\x00\x00\x03\x56\x50\x38\x4c\x11\x00\x00\x00\x2f\x01"
                          "\x40\x00\x10\x07\x50\x91\x4a\x74\xb5\x80\x81\x88\xe8\x7f\x00\x00"_bytes;
} // namespace

TEST(WebpAnimation, ExposesFramesAsIndependentImages) {
    using rstd::alloc::BudgetAllocator;
    using rstd::alloc::SharedAllocator;
    auto    work   = BudgetAllocator<>::try_make(usize(128 * 1024)).unwrap();
    auto    output = BudgetAllocator<>::try_make(usize(64)).unwrap();
    Vec<u8> bytes;
    bytes.extend_from_slice(animated);
    bytes.extend_from_slice("next stream"_bytes);
    usize position {};
    auto  opened = liimage::Animation::open(
        CountingInput { bytes.as_slice(), position },
        {},
        { SharedAllocator::make(work.clone()), SharedAllocator::make(output.clone()) });
    ASSERT_TRUE(opened.is_ok());
    auto animation = opened.unwrap();
    EXPECT_TRUE(animation.info().format == liimage::Format::Webp);
    EXPECT_TRUE(animation.info().metadata.animated);
    EXPECT_EQ(animation.loop_count(), u32(3));
    EXPECT_EQ(position, usize(44));

    auto first  = animation.next_frame().unwrap().unwrap();
    auto second = animation.next_frame().unwrap().unwrap();
    EXPECT_TRUE(animation.next_frame().unwrap().is_none());
    EXPECT_EQ(position, animated.len());
    EXPECT_EQ(first.delay_ms, u32(17));
    EXPECT_EQ(second.delay_ms, u32(29));
    EXPECT_EQ(second.source_rect.x, u32(2));
    EXPECT_EQ(second.source_rect.width, u32(2));
    EXPECT_TRUE(second.disposal == liimage::Disposal::Background);
    EXPECT_TRUE(second.image.info().format == liimage::Format::Webp);
    EXPECT_EQ(output.statistics().live_bytes, usize(64));
    auto first_pixels = rstd::move(first.image).materialize().unwrap();
    EXPECT_EQ(first_pixels.bytes().subslice(usize(8), usize(4)), "\0\0\0\0"_bytes);
    auto         region = rstd::move(second.image).tile_cache().unwrap().region().unwrap();
    array<u8, 8> row {};
    auto         prepared = region.prepare_to(
        { u32(2), u32(), u32(2), u32(1) },
        { u32(2), u32(1), licolor::PixelFormat::Rgba8, usize(8), row.as_mut_slice() });
    ASSERT_TRUE(prepared.is_ok());
    EXPECT_EQ(row.as_slice(), "\x12\x22\xab\x80\x12\x22\xab\x80"_bytes);
}

TEST(WebpAnimation, PublishesTrailingMetadataWhenAnimationEnds) {
    Vec<u8> input;
    input.extend_from_slice(animated);
    input.extend_from_slice("XMP \x03\0\0\0abc\0"_bytes);
    input[4_usize]  = 0x94_u8;
    input[20_usize] = 0x16_u8;
    auto metadata   = limediameta::Metadata::collect().unwrap();
    auto animation  = liimage::Animation::open(input.as_slice(), { .metadata = metadata }).unwrap();
    EXPECT_TRUE(metadata.bytes(limediameta::PacketKind::Xmp).is_none());
    EXPECT_TRUE(animation.next_frame().unwrap().is_some());
    EXPECT_TRUE(animation.next_frame().unwrap().is_some());
    EXPECT_TRUE(animation.next_frame().unwrap().is_none());
    EXPECT_EQ(metadata.bytes(limediameta::PacketKind::Xmp).unwrap(), "abc"_bytes);
}

TEST(WebpAnimation, PreservesStillEntryAndDecodePolicy) {
    auto still = liimage::Image::open(animated);
    ASSERT_TRUE(still.is_err());
    EXPECT_TRUE(still.unwrap_err().kind() == liimage::ErrorKind::Unsupported);
    auto disabled = liimage::Animation::open(animated, { .allow_full_decode_fallback = false });
    ASSERT_TRUE(disabled.is_err());
    EXPECT_TRUE(disabled.unwrap_err().is_UnsupportedAccess());
    auto static_webp = liimage::Animation::open(encoded);
    ASSERT_TRUE(static_webp.is_err());
    EXPECT_TRUE(static_webp.unwrap_err().kind() == liimage::ErrorKind::Unsupported);
}

TEST(WebpSource, MaterializesStaticImage) {
    auto opened = liimage::Image::open(encoded);
    ASSERT_TRUE(opened.is_ok());
    auto image = opened.unwrap();
    EXPECT_TRUE(image.info().format == liimage::Format::Webp);
    EXPECT_TRUE(image.info().access == liimage::Access::Materialize);
    EXPECT_TRUE(image.info().pixel_format == licolor::PixelFormat::Rgba8);
    EXPECT_EQ(image.info().width, u32(3));
    EXPECT_EQ(image.info().height, u32(2));
    auto decoded = rstd::move(image).materialize();
    ASSERT_TRUE(decoded.is_ok());
    auto pixels = decoded.unwrap();
    EXPECT_EQ(pixels.bytes(), rgba);
}

TEST(WebpSource, MovesPixelsWithoutCopyFromSeparateAllocator) {
    using rstd::alloc::BudgetAllocator;
    using rstd::alloc::SharedAllocator;
    auto work   = BudgetAllocator<>::try_make(usize(128 * 1024)).unwrap();
    auto output = BudgetAllocator<>::try_make(usize(4096)).unwrap();
    auto opened = liimage::Image::open(
        encoded,
        {},
        { SharedAllocator::make(work.clone()), SharedAllocator::make(output.clone()) });
    ASSERT_TRUE(opened.is_ok());
    EXPECT_GT(work.statistics().live_bytes, usize());
    {
        auto pixels  = opened.unwrap().materialize_rgba8().unwrap();
        auto address = pixels.bytes().as_raw_ptr();
        EXPECT_EQ(work.statistics().live_bytes, usize());
        EXPECT_EQ(output.statistics().live_bytes, rgba.len());
        auto frozen = rstd::bytes::Bytes::from_vec(rstd::move(pixels).into_bytes());
        EXPECT_EQ(frozen.as_slice().as_raw_ptr(), address);
        EXPECT_EQ(frozen.as_slice(), rgba);
    }
    EXPECT_EQ(output.statistics().live_bytes, usize());
}

TEST(WebpSource, ReaderDoesNotConsumeBytesAfterRiff) {
    Vec<u8> source;
    source.extend_from_slice(encoded);
    source.extend_from_slice("next image"_bytes);
    usize position {};
    auto  opened = liimage::Image::open(CountingInput { source.as_slice(), position });
    ASSERT_TRUE(opened.is_ok());
    EXPECT_LT(position, encoded.len());
    auto decoded = opened.unwrap().materialize();
    ASSERT_TRUE(decoded.is_ok());
    auto pixels = decoded.unwrap();
    EXPECT_EQ(pixels.bytes(), rgba);
    EXPECT_EQ(position, encoded.len());
}

TEST(WebpSource, PreparesPaddedRectanglesInReverseOrder) {
    auto opened = liimage::Image::open(encoded);
    ASSERT_TRUE(opened.is_ok());
    auto evaluation = opened.unwrap().region();
    ASSERT_TRUE(evaluation.is_ok());
    auto region = evaluation.unwrap();
    EXPECT_TRUE(region.info().access == liimage::Access::Materialize);
    array<u8, 12> storage {};
    const auto    destination = licolor::PixelViewMut {
        u32(2), u32(1), licolor::PixelFormat::Rgba8, usize(12), storage.as_mut_slice()
    };
    ASSERT_TRUE(region.prepare_to({ u32(1), u32(1), u32(2), u32(1) }, destination).is_ok());
    EXPECT_EQ(storage.as_slice(), "\xd0\xe0\xf0\x01\x12\x13\x14\xfe\0\0\0\0"_bytes);
    EXPECT_TRUE(region.info().access == liimage::Access::Random);
    ASSERT_TRUE(region.prepare_to({ u32(), u32(), u32(2), u32(1) }, destination).is_ok());
    EXPECT_EQ(storage.as_slice(), "\x10\x20\x30\x00\x40\x50\x60\x40\0\0\0\0"_bytes);
    EXPECT_TRUE(region.finish().is_ok());
}

TEST(WebpSource, ThumbnailsMatchMemoryInput) {
    auto pixels =
        licolor::PixelBuffer::make(u32(3), u32(2), licolor::PixelFormat::Rgba8, rgba.len())
            .unwrap();
    rstd::slice_::copy_from_slice(pixels.view_mut().bytes, rgba);
    auto memory   = liimage::Image::from_pixels(rstd::move(pixels)).unwrap();
    auto expected = rstd::move(memory).thumbnail(u32(2), u32(2)).unwrap().materialize().unwrap();

    auto opened = liimage::Image::open(encoded);
    ASSERT_TRUE(opened.is_ok());
    auto thumbnail = opened.unwrap().thumbnail(u32(2), u32(2));
    ASSERT_TRUE(thumbnail.is_ok());
    auto decoded = thumbnail.unwrap().materialize();
    ASSERT_TRUE(decoded.is_ok());
    auto output = decoded.unwrap();
    EXPECT_EQ(output.width(), u32(2));
    EXPECT_EQ(output.height(), u32(1));
    EXPECT_EQ(output.bytes(), expected.bytes());
}

TEST(WebpSource, RespectsFullDecodePolicy) {
    const auto limits = liimage::Limits { .allow_full_decode_fallback = false };
    auto       opened = liimage::Image::open(encoded, limits);
    ASSERT_TRUE(opened.is_ok());
    auto decoded = opened.unwrap().materialize();
    ASSERT_TRUE(decoded.is_err());
    EXPECT_TRUE(decoded.unwrap_err().is_UnsupportedAccess());
}

TEST(WebpSource, KeepsCodecErrorOnTruncatedInput) {
    auto opened = liimage::Image::open(encoded.subslice(usize(), encoded.len() - usize(1)));
    ASSERT_TRUE(opened.is_ok());
    auto region   = opened.unwrap().region().unwrap();
    auto finished = region.finish();
    ASSERT_TRUE(finished.is_err());
    EXPECT_TRUE(finished.unwrap_err().is_Webp());
}
