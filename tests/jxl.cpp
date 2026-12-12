#include <rstd/test/gtest.hpp>
import liimage;
import lijxl;

using namespace rstd::prelude;
using namespace rstd::literals;
namespace io = rstd::io;

namespace
{
struct JxlInput {
    slice<u8> bytes;
    usize&    position;
};
struct JxlOutput {
    Vec<u8> bytes;
    bool    stall {};
};
constexpr auto pixels = "\x01\x02\x03\x04\x05\x06\x07\x08\x09\x0a\x0b\x0c"_bytes;
auto           encoded(bool container = false) -> lijxl::EncodedImage {
    return lijxl::encode({ 2_u32, 2_u32, licolor::PixelFormat::Rgb8, 6_usize, pixels },
                         { .container = container })
        .unwrap();
}
constexpr auto timeline = "\xff\x0a\x08\x40\xc1\xbf\xd4\x01\x80\x5a\x04\xc5\x2d\x01\x08\x04"
                          "\x11\x0c\x08\x04\x48\x65\x96\x26\x37\x47\x07\x00\x34\x00\x4b\x18"
                          "\x8b\x15\x42\x39\xdd\x0f\x43\xd3\x7b\x31\x0a\x08\x24\x02\x00\x10"
                          "\x40\x00\x01\x00\x00\x00\xc0\x0c\x2d\x8d\x8c\xac\xcc\x0d\x00\x20"
                          "\x00\x4b\x18\x8b\x15\x42\x39\x3e\x38\x08\x24\x01\x00\x20\x80\x40"
                          "\x9a\x60\x30\x20\x10\x30\x62\x0b\x9b\xa3\x03\x00\x34\x00\x4b\x18"
                          "\x8b\x15\x52\x5c\xae\x25\x0f\x74\xcd\xa2\x0d"_bytes;
} // namespace

namespace rstd
{
template<>
struct Impl<io::Read, JxlInput> : DefaultInImpl<io::Read, JxlInput> {
    auto read(mut_ref<u8[]> output) -> io::Result<usize> {
        auto& input = this->self();
        if (input.position == input.bytes.len() || output.is_empty()) return Ok(usize());
        output[usize()] = input.bytes[input.position++];
        return Ok(usize(1));
    }
};

template<>
struct Impl<io::Write, JxlOutput> : ImplBase<JxlOutput> {
    auto write(slice<u8> bytes) -> io::Result<usize> {
        auto& output = this->self();
        if (output.stall) return Ok(usize());
        auto count = rstd::min(bytes.len(), usize(3));
        output.bytes.extend_from_slice(bytes.subslice(usize(), count));
        return Ok(count);
    }
    auto flush() -> io::Result<empty> { return Ok(empty {}); }
};
} // namespace rstd

TEST(JxlImage, ProbesBothSignaturesAndDefersReadingTheRaster) {
    for (bool container : { false, true }) {
        auto  data = encoded(container);
        usize position {};
        auto  image = liimage::Image::open(JxlInput { data.as_slice(), position }).unwrap();
        EXPECT_TRUE(position < data.len());
        auto info = image.info();
        EXPECT_EQ(info.width, 2_u32);
        EXPECT_EQ(info.height, 2_u32);
        EXPECT_TRUE(info.format == liimage::Format::Jxl);
        EXPECT_TRUE(info.metadata.srgb);
        EXPECT_FALSE(info.metadata.animated);
        auto frame = rstd::move(image).materialize().unwrap();
        EXPECT_EQ(frame.bytes(), pixels);
        EXPECT_EQ(position, data.len());
        auto cropped = liimage::Image::open(data.as_slice())
                           .unwrap()
                           .crop({ 1_u32, 0_u32, 1_u32, 2_u32 })
                           .unwrap();
        auto column  = rstd::move(cropped).materialize().unwrap();
        EXPECT_EQ(column.bytes(), "\x04\x05\x06\x0a\x0b\x0c"_bytes);
    }
}

TEST(JxlImage, CollectsTrailingMetadataFromShortReads) {
    auto bytes = encoded(true);
    bytes.extend_from_slice("\0\0\0\x0c"
                            "xml <x/>"_bytes);
    auto  metadata = limediameta::Metadata::collect().unwrap();
    usize position {};
    auto  image =
        liimage::Image::open(JxlInput { bytes.as_slice(), position }, { .metadata = metadata })
            .unwrap();
    EXPECT_TRUE(metadata.bytes(limediameta::PacketKind::Xmp).is_none());
    auto result = rstd::move(image).materialize().unwrap();
    EXPECT_EQ(result.bytes(), pixels);
    EXPECT_EQ(metadata.bytes(limediameta::PacketKind::Xmp).unwrap(), "<x/>"_bytes);
}

TEST(JxlImage, ReportsErrorsAndHonorsAccessAndRasterLimits) {
    auto bytes = encoded();
    auto data  = bytes.as_slice();
    EXPECT_TRUE(
        liimage::Image::open(data, { .png_jpeg_only = true }).unwrap_err().is_UnknownFormat());
    auto limited = liimage::Image::open(data, { .max_raster_bytes = 11_usize });
    EXPECT_TRUE(limited.unwrap_err().kind() == liimage::ErrorKind::Limit);
    auto denied = liimage::Image::open(data, { .allow_full_decode_fallback = false }).unwrap();
    EXPECT_TRUE(rstd::move(denied).materialize().unwrap_err().is_UnsupportedAccess());
    auto truncated = liimage::Image::open(data.subslice(0_usize, data.len() - 1_usize)).unwrap();
    auto cause     = rstd::move(truncated).materialize().unwrap_err();
    EXPECT_TRUE(cause.is_Jxl());
    EXPECT_TRUE(cause.kind() == liimage::ErrorKind::InvalidInput);
    EXPECT_TRUE(liimage::Animation::open(data).unwrap_err().is_UnsupportedAccess());
}

TEST(JxlImage, ExposesVisibleAnimationFramesWithRoundedMilliseconds) {
    auto still = liimage::Image::open(timeline).unwrap();
    EXPECT_TRUE(still.info().metadata.animated);
    auto first_pixels = rstd::move(still).materialize().unwrap();
    auto decoder      = liimage::Animation::open(timeline).unwrap();
    EXPECT_TRUE(decoder.info().format == liimage::Format::Jxl);
    EXPECT_TRUE(decoder.info().metadata.animated);
    EXPECT_EQ(decoder.loop_count(), 3_u32);
    auto first = decoder.next_frame().unwrap().unwrap();
    auto last  = decoder.next_frame().unwrap().unwrap();
    EXPECT_EQ(first.delay_ms, 17_u32);
    EXPECT_EQ(last.delay_ms, 150_u32);
    EXPECT_EQ(first.source_rect.width, decoder.info().width);
    EXPECT_TRUE(decoder.next_frame().unwrap().is_none());
    EXPECT_TRUE(decoder.next_frame().unwrap().is_none());
    auto a = rstd::move(first.image).materialize().unwrap();
    auto b = rstd::move(last.image).materialize().unwrap();
    EXPECT_EQ(a.bytes(), first_pixels.bytes());
    EXPECT_EQ(b.bytes(), "\x95\x3c\x4d\xff\x73\x90"_bytes);
}

TEST(JxlImage, WritesCroppedImagesAndPropagatesShortWrites) {
    auto      bytes = encoded();
    JxlOutput output;
    auto      image = liimage::Image::open(bytes.as_slice())
                          .unwrap()
                          .crop({ 0_u32, 0_u32, 2_u32, 1_u32 })
                          .unwrap();
    ASSERT_TRUE(rstd::move(image).write_jxl(dyn<io::Write>::from_ref(output)).is_ok());
    auto decoded = lijxl::decode(output.bytes.as_slice()).unwrap();
    EXPECT_EQ(decoded.pixels.bytes(), pixels.subslice(0_usize, 6_usize));
    auto limited = liimage::Image::open(bytes.as_slice())
                       .unwrap()
                       .write_jxl(dyn<io::Write>::from_ref(output), 2_usize);
    EXPECT_TRUE(limited.unwrap_err().kind() == liimage::ErrorKind::Limit);
    output.stall = true;
    auto failed =
        liimage::Image::open(bytes.as_slice()).unwrap().write_jxl(dyn<io::Write>::from_ref(output));
    EXPECT_TRUE(failed.unwrap_err().is_Io());
}
