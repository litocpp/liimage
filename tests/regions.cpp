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
#if LITO_FEAT_JPEG || LITO_FEAT_PNG
constexpr auto tagged_tiff = "II\x2a\0\x08\0\0\0\x01\0\x12\x01\x03\0"
                             "\x01\0\0\0\x06\0\0\0\0\0\0\0"_bytes;
#endif

struct ShortReader {
    slice<u8> bytes;
    usize&    position;
    usize     fragment;
};

struct ShortWriter {
    Vec<u8>  bytes;
    unsigned flushes = 0;
    bool     stall   = false;
};
} // namespace

namespace rstd
{
template<>
struct Impl<io::Read, ShortReader> : DefaultInImpl<io::Read, ShortReader> {
    auto read(mut_ref<u8[]> output) -> io::Result<usize> {
        auto& input = this->self();
        auto  count = rstd::min(output.len(), input.bytes.len() - input.position);
        count       = rstd::min(count, input.fragment);
        for (usize i {}; i < count; ++i) output[i] = input.bytes[input.position + i];
        input.position += count;
        return Ok(count);
    }
};

template<>
struct Impl<io::Write, ShortWriter> : ImplBase<ShortWriter> {
    auto write(slice<u8> input) -> io::Result<usize> {
        if (this->self().stall) return Ok(usize());
        const auto count  = rstd::min(input.len(), usize(3));
        auto&      output = this->self().bytes;
        if (output.try_reserve(count).is_err())
            return Err(io::Error::from_kind({ io::ErrorKind::OutOfMemory }));
        output.extend_from_slice(input.subslice(usize(), count));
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
#if LITO_FEAT_PNG
auto sample_png(u32 width, u32 height, lipng::Interlace interlace) -> lipng::Image {
    lipng::Image image;
    image.header = { width, height, lipng::ColorType::Rgba, u8(8), interlace };
    for (u32 y {}; y < height; ++y) {
        for (u32 x {}; x < width; ++x) {
            image.pixels.push(u8((x.to_primitive() * 7 + y.to_primitive()) & 255));
            image.pixels.push(u8((x.to_primitive() + y.to_primitive() * 13) & 255));
            image.pixels.push(u8((x.to_primitive() * 19 + y.to_primitive() * 3) & 255));
            image.pixels.push(u8((x.to_primitive() * 29 + y.to_primitive() * 11) & 255));
        }
    }
    return image;
}
#endif

#if LITO_FEAT_JPEG
auto jpeg_with_quantizer() -> Vec<u8> {
    Vec<u8> bytes;
    bytes.extend_from_slice("\xff\xd8\xff\xdb\x00\x43\x00"_bytes);
    for (usize i {}; i < usize(64); ++i) bytes.push(u8(8));
    return bytes;
}

auto vertical_jpeg(bool progressive = false) -> Vec<u8> {
    auto bytes = jpeg_with_quantizer();
    if (progressive) {
        bytes.extend_from_slice("\xff\xc2\x00\x0b\x08\x00\x11\x00\x01\x01\x01\x11\x00"
                                "\xff\xc4\x00\x14\x00\x01\x00\x00\x00\x00\x00\x00\x00"
                                "\x00\x00\x00\x00\x00\x00\x00\x00\x00"
                                "\xff\xda\x00\x08\x01\x01\x00\x00\x00\x00\x1f\xff\xd9"_bytes);
    } else {
        bytes.extend_from_slice(
            "\xff\xc0\x00\x0b\x08\x00\x11\x00\x01\x01\x01\x11\x00"
            "\xff\xda\x00\x08\x01\x01\x00\x00\x3f\x00\x28\xa2\xbf\xff\xd9"_bytes);
    }
    return bytes;
}
#endif

} // namespace

#if LITO_FEAT_JPEG
TEST(ImageRegions, ThumbnailStreamsProgressiveJpegAndChecksEoi) {
    auto            bytes = vertical_jpeg(true);
    liimage::Limits limits;
    limits.max_raster_bytes           = usize(8);
    limits.allow_full_decode_fallback = false;
    limits.require_jpeg_eof           = true;
    usize position {};
    auto  opened =
        liimage::Image::open(ShortReader { bytes.as_slice(), position, usize(1) }, limits);
    ASSERT_TRUE(opened.is_ok());
    auto thumb = opened.unwrap().thumbnail(u32(1), u32(2));
    ASSERT_TRUE(thumb.is_ok());
    EXPECT_TRUE(thumb->info().access == liimage::Access::Windowed);
    EXPECT_LT(position, bytes.len());
    auto output = thumb.unwrap().materialize_rgba8();
    ASSERT_TRUE(output.is_ok());
    EXPECT_EQ(output->bytes(), "\x80\x80\x80\xff\x80\x80\x80\xff"_bytes);
    EXPECT_EQ(position, bytes.len());

    auto medium = liimage::Image::open(bytes.as_slice(), limits).unwrap().thumbnail(u32(1), u32(8));
    ASSERT_TRUE(medium.is_ok());
    EXPECT_TRUE(medium->info().access == liimage::Access::Windowed);
    auto rows = medium.unwrap().materialize();
    ASSERT_TRUE(rows.is_ok());
    EXPECT_EQ(rows->height(), u32(8));
    EXPECT_EQ(rows->bytes(), "\x80\x80\x80\x80\x80\x80\x80\x80"_bytes);

    bytes.truncate(bytes.len() - usize(2));
    auto bad = liimage::Image::open(bytes.as_slice(), limits).unwrap().thumbnail(u32(1), u32(2));
    ASSERT_TRUE(bad.is_ok());
    auto failed = bad.unwrap().materialize();
    ASSERT_TRUE(failed.is_err());
    EXPECT_TRUE(failed.unwrap_err().is_Jpeg());
}

TEST(ImageRegions, ThumbnailUsesReducedJpegBandsWithinWorkingLimit) {
    auto bytes = jpeg_with_quantizer();
    bytes.extend_from_slice(
        "\xff\xc0\x00\x0b\x08\x00\x23\x00\x21\x01\x01\x11\x00"
        "\xff\xda\x00\x08\x01\x01\x00\x00\x3f\x00"
        "\x28\xa2\x8a\x28\xa2\x8a\x28\xa2\x8a\x28\xa2\x8a\x28\xa2\x8a\x28\xa2\x8a\x2b"
        "\xff\xd9"_bytes);
    liimage::Limits limits;
    limits.max_raster_bytes           = usize();
    limits.max_working_bytes          = usize(1800);
    limits.allow_full_decode_fallback = false;
    constexpr liimage::Rect rect { u32(), u32(), u32(2), u32(2) };
    auto                    output =
        licolor::PixelBuffer::make(rect.width, rect.height, licolor::PixelFormat::Gray8, usize(4))
            .unwrap();
    usize position {};
    auto  opened =
        liimage::Image::open(ShortReader { bytes.as_slice(), position, usize(1) }, limits);
    ASSERT_TRUE(opened.is_ok());
    auto thumb = opened.unwrap().thumbnail(rect.width, rect.height);
    ASSERT_TRUE(thumb.is_ok());
    auto region = thumb.unwrap().region().unwrap();
    EXPECT_TRUE(region.info().access == liimage::Access::Windowed);
    ASSERT_TRUE(region.prepare_to(rect, output.view_mut()).is_ok());
    EXPECT_EQ(output.bytes(), "\x80\x80\x80\x80"_bytes);
    EXPECT_TRUE(region.finish().is_ok());
    EXPECT_EQ(position, bytes.len());

    auto full_source = liimage::Image::open(bytes.as_slice(), limits);
    ASSERT_TRUE(full_source.is_ok());
    auto full_resize = full_source.unwrap().resize(rect.width, rect.height);
    ASSERT_TRUE(full_resize.is_ok());
    auto full_region = full_resize.unwrap().region().unwrap();
    auto full        = full_region.prepare_to(rect, output.view_mut());
    ASSERT_TRUE(full.is_err());
    EXPECT_TRUE(full.unwrap_err().is_Jpeg());
}

#endif

#if LITO_FEAT_PNG
TEST(ImageRegions, ThumbnailStreamsAdam7PassesWithinWorkingLimit) {
    auto            input = sample_png(u32(257), u32(131), lipng::Interlace::Adam7);
    auto            bytes = lipng::encode(input).unwrap();
    liimage::Limits limits;
    limits.max_working_bytes          = usize(32 * 1024);
    limits.max_raster_bytes           = usize(23 * 12 * 4);
    limits.allow_full_decode_fallback = false;
    usize position {};
    auto  opened =
        liimage::Image::open(ShortReader { bytes.as_slice(), position, usize(17) }, limits);
    ASSERT_TRUE(opened.is_ok());
    auto first = opened.unwrap().thumbnail(u32(92), u32(92));
    ASSERT_TRUE(first.is_ok());
    auto thumb = first.unwrap().thumbnail(u32(23), u32(23));
    ASSERT_TRUE(thumb.is_ok());
    EXPECT_LT(position, bytes.len());
    auto output = thumb.unwrap().materialize_rgba8();
    ASSERT_TRUE(output.is_ok());
    EXPECT_EQ(position, bytes.len());
    EXPECT_EQ(output->width(), u32(23));
    EXPECT_EQ(output->height(), u32(12));

    input.header.interlace = lipng::Interlace::None;
    auto plain             = lipng::encode(input).unwrap();
    auto reference         = liimage::Image::open(plain.as_slice(), limits)
                                 .unwrap()
                                 .thumbnail(u32(23), u32(23))
                                 .unwrap()
                                 .materialize_rgba8()
                                 .unwrap();
    EXPECT_EQ(output->bytes(), reference.bytes());

    limits.max_working_bytes = usize(4096);
    auto limited =
        liimage::Image::open(bytes.as_slice(), limits).unwrap().thumbnail(u32(23), u32(23));
    ASSERT_TRUE(limited.is_ok());
    auto rejected = limited.unwrap().materialize();
    ASSERT_TRUE(rejected.is_err());
    EXPECT_TRUE(rejected.unwrap_err().kind() == liimage::ErrorKind::Limit);

    const auto last = bytes.len() - usize(1);
    bytes[last]     = u8(bytes[last].get().to_primitive() ^ 1u);
    auto bad        = liimage::Image::open(bytes.as_slice()).unwrap().thumbnail(u32(23), u32(23));
    ASSERT_TRUE(bad.is_ok());
    auto failed = bad.unwrap().materialize();
    ASSERT_TRUE(failed.is_err());
    EXPECT_TRUE(failed.unwrap_err().is_Png());
}

TEST(ImageRegions, ThumbnailStreamsSingleAxisAdam7With16BitAlpha) {
    for (auto width : { u32(1), u32(19) }) {
        lipng::Image input;
        input.header = { width,
                         u32(19) / width,
                         lipng::ColorType::GrayscaleAlpha,
                         u8(16),
                         lipng::Interlace::Adam7 };
        for (u32 i {}; i < u32(19); ++i) input.pixels.extend_from_slice("\x42\x35\x61\x78"_bytes);
        auto bytes = lipng::encode(input).unwrap();
        auto output =
            liimage::Image::open(bytes.as_slice(), { .allow_full_decode_fallback = false })
                .unwrap()
                .thumbnail(u32(2), u32(2))
                .unwrap()
                .materialize();
        ASSERT_TRUE(output.is_ok());
        EXPECT_EQ(output->bytes(), "\x42\x35\x61\x78\x42\x35\x61\x78"_bytes);
    }
}

TEST(ImageRegions, ShortStreamCropsTallPngWithRowBuffers) {
    auto input      = sample_png(u32(19), u32(700), lipng::Interlace::None);
    auto compressed = lipng::encode(input, { .idat_chunk_bytes = u32(13) });
    ASSERT_TRUE(compressed.is_ok());
    auto            bytes = compressed.unwrap();
    usize           position {};
    liimage::Limits limits;
    limits.max_raster_bytes           = usize(256);
    limits.max_working_bytes          = usize(1024);
    limits.allow_full_decode_fallback = false;
    auto opened =
        liimage::Image::open(ShortReader { bytes.as_slice(), position, usize(1) }, limits);
    ASSERT_TRUE(opened.is_ok());
    EXPECT_LT(position, bytes.len());
    auto image = opened.unwrap();
    EXPECT_TRUE(image.info().access == liimage::Access::Windowed);
    auto cropped = rstd::move(image).crop({ u32(3), u32(17), u32(11), u32(641) });
    ASSERT_TRUE(cropped.is_ok());
    auto        crop = cropped.unwrap();
    ShortWriter writer;
    auto        sink  = dyn<io::Write>::from_ref(writer);
    auto        wrote = rstd::move(crop).write_png(sink);
    ASSERT_TRUE(wrote.is_ok());
    EXPECT_EQ(writer.flushes, 1u);
    EXPECT_EQ(position, bytes.len());

    auto expected = lipng::to_pixels(input);
    ASSERT_TRUE(expected.is_ok());
    auto native    = expected.unwrap();
    auto reference = native.view().subview(u32(3), u32(17), u32(11), u32(641));
    ASSERT_TRUE(reference.is_ok());
    auto decoded = liimage::Image::open(writer.bytes.as_slice());
    ASSERT_TRUE(decoded.is_ok());
    auto output = rstd::move(decoded.unwrap()).materialize();
    ASSERT_TRUE(output.is_ok());
    auto pixels = output.unwrap();
    EXPECT_EQ(pixels.width(), u32(11));
    EXPECT_EQ(pixels.height(), u32(641));
    auto reference_view = reference.unwrap();
    for (u32 y {}; y < pixels.height(); ++y)
        EXPECT_EQ(pixels.view().row(y).unwrap(), reference_view.row(y).unwrap());

    auto limited = liimage::Image::open(bytes.as_slice(), limits);
    ASSERT_TRUE(limited.is_ok());
    auto entire = rstd::move(limited.unwrap()).materialize();
    ASSERT_TRUE(entire.is_err());
    EXPECT_TRUE(entire.unwrap_err().is_LimitExceeded());
}

TEST(ImageRegions, MatchesIndexedAndSixteenBitPixels) {
    lipng::Image indexed;
    indexed.header = { u32(4), u32(2), lipng::ColorType::Indexed, u8(2), lipng::Interlace::None };
    indexed.pixels.extend_from_slice("\x19\xe4"_bytes);
    indexed.palette.push({ u8(255), u8(), u8() });
    indexed.palette.push({ u8(), u8(255), u8() });
    indexed.palette.push({ u8(), u8(), u8(255) });
    indexed.palette.push({ u8(127), u8(127), u8(127) });
    indexed.palette_alpha.extend_from_slice("\x00\x7f"_bytes);

    lipng::Image sixteen;
    sixteen.header = {
        u32(3), u32(2), lipng::ColorType::GrayscaleAlpha, u8(16), lipng::Interlace::None
    };
    sixteen.pixels.extend_from_slice("\x12\x34\xff\xff\xa0\x01\x00\x20\xab\x19\x00\x00"
                                     "\x8f\x23\xff\x08\x00\x07\x91\x11\xee\x99\x01\x00"_bytes);
    for (const auto input :
         { ref<lipng::Image>::from_ref(indexed), ref<lipng::Image>::from_ref(sixteen) }) {
        auto compressed = lipng::encode(*input, { .idat_chunk_bytes = u32(1) });
        ASSERT_TRUE(compressed.is_ok());
        auto bytes  = compressed.unwrap();
        auto native = lipng::to_pixels(*input);
        ASSERT_TRUE(native.is_ok());
        auto expected = native.unwrap();
        auto opened   = liimage::Image::open(bytes.as_slice());
        ASSERT_TRUE(opened.is_ok());
        auto image = opened.unwrap();
        EXPECT_TRUE(image.info().pixel_format == expected.format());
        ShortWriter writer;
        auto        sink = dyn<io::Write>::from_ref(writer);
        ASSERT_TRUE(rstd::move(image).write_png(sink).is_ok());
        auto saved = lipng::decode(writer.bytes.as_slice());
        ASSERT_TRUE(saved.is_ok());
        auto expanded = lipng::to_pixels(saved.unwrap());
        ASSERT_TRUE(expanded.is_ok());
        auto pixels = expanded.unwrap();
        EXPECT_TRUE(pixels.format() == expected.format());
        EXPECT_EQ(pixels.bytes(), expected.bytes());
    }
}

TEST(ImageRegions, ReadsInsertedPngMetadataBeforePixelRows) {
    lipng::Image input;
    input.header = { 1_u32, 1_u32, lipng::ColorType::Grayscale, 8_u8 };
    input.pixels.push(42_u8);
    EXPECT_TRUE(input.exif().unwrap().is_none());
    auto exif = limediameta::Exif::parse(tagged_tiff).unwrap();
    input.set_exif(exif).unwrap();
    auto bytes    = lipng::encode(input).unwrap();
    auto metadata = limediameta::Metadata::collect().unwrap();
    auto image    = liimage::Image::open(bytes.as_slice(), { .metadata = metadata }).unwrap();
    EXPECT_EQ(metadata.bytes(limediameta::PacketKind::Exif).unwrap(), tagged_tiff);
    auto pixels = rstd::move(image).materialize().unwrap();
    EXPECT_EQ(pixels.bytes(), "\x2a"_bytes);
}

TEST(ImageRegions, Rgba8UsesTheOpenedPngMetadataAndPreservesStraightAlpha) {
    for (auto interlace : { lipng::Interlace::None, lipng::Interlace::Adam7 }) {
        lipng::Image input;
        input.header = { u32(2), u32(1), lipng::ColorType::GrayscaleAlpha, u8(16), interlace };
        input.pixels.extend_from_slice("\x12\xff\x00\x42\x91\x11\x7f\xff"_bytes);
        lipng::Chunk srgb { { u8('s'), u8('R'), u8('G'), u8('B') },
                            {},
                            lipng::ChunkLocation::BeforePalette };
        srgb.data.push(u8());
        input.ancillary.push(rstd::move(srgb));
        auto encoded = lipng::encode(input);
        ASSERT_TRUE(encoded.is_ok());
        auto bytes  = encoded.unwrap();
        auto opened = liimage::Image::open(bytes.as_slice());
        ASSERT_TRUE(opened.is_ok());
        auto image = opened.unwrap();
        EXPECT_TRUE(image.info().metadata.srgb);
        auto converted = rstd::move(image).materialize_rgba8();
        ASSERT_TRUE(converted.is_ok());
        EXPECT_TRUE(converted->format() == licolor::PixelFormat::Rgba8);
        EXPECT_EQ(converted->stride(), usize(8));
        EXPECT_EQ(converted->bytes(), "\x12\x12\x12\x00\x91\x91\x91\x7f"_bytes);
    }
}

#endif

#if LITO_FEAT_JPEG
TEST(ImageRegions, RetainsJpegMetadataAcrossMaterialization) {
    auto    original = vertical_jpeg();
    Vec<u8> tagged;
    tagged.extend_from_slice("\xff\xd8\xff\xe1\x00\x22"
                             "Exif\0\0"_bytes);
    tagged.extend_from_slice(tagged_tiff);
    tagged.extend_from_slice(original.as_slice().subslice(2_usize, original.len() - 2_usize));
    auto  metadata = limediameta::Metadata::collect().unwrap();
    usize position {};
    auto  image = liimage::Image::open(ShortReader { tagged.as_slice(), position, 1_usize },
                                       { .metadata = metadata })
                      .unwrap();
    EXPECT_EQ(image.info().width, 1_u32);
    EXPECT_EQ(image.info().height, 17_u32);
    EXPECT_TRUE(metadata.bytes(limediameta::PacketKind::Exif).is_some());
    auto pixels = rstd::move(image).materialize().unwrap();
    EXPECT_EQ(pixels.bytes().len(), 17_usize);
    auto exif = metadata.exif().unwrap().unwrap();
    EXPECT_EQ(*exif.orientation(), 6_u16);
}

TEST(ImageRegions, Rgba8EnforcesCombinedProgressiveJpegWorkingBytes) {
    auto bytes  = vertical_jpeg(true);
    auto opened = liimage::Image::open(bytes.as_slice());
    ASSERT_TRUE(opened.is_ok());
    auto converted = opened.unwrap().materialize_rgba8();
    ASSERT_TRUE(converted.is_ok());
    EXPECT_EQ(converted->stride(), usize(4));
    EXPECT_EQ(converted->bytes().len(), usize(68));
    EXPECT_EQ(converted->bytes().subslice(usize(), usize(4)), "\x80\x80\x80\xff"_bytes);

    liimage::Limits limits;
    limits.max_working_bytes = usize(256);
    auto bounded             = liimage::Image::open(bytes.as_slice(), limits);
    ASSERT_TRUE(bounded.is_ok());
    auto rejected = bounded.unwrap().materialize_rgba8();
    ASSERT_TRUE(rejected.is_err());
    EXPECT_TRUE(rejected.unwrap_err().kind() == liimage::ErrorKind::Limit);
}

#endif

#if LITO_FEAT_PNG
TEST(ImageRegions, FinishingChecksLateChecksumAndWriterErrors) {
    auto no_sink = lipng::RowEncoder::open({}, u32(1), u32(1), licolor::PixelFormat::Gray8);
    ASSERT_TRUE(no_sink.is_err());

    auto input      = sample_png(u32(7), u32(11), lipng::Interlace::None);
    auto compressed = lipng::encode(input, { .idat_chunk_bytes = u32(2) });
    ASSERT_TRUE(compressed.is_ok());
    auto bytes = compressed.unwrap();
    auto good  = liimage::Image::open(bytes.as_slice());
    ASSERT_TRUE(good.is_ok());
    ShortWriter stalled;
    stalled.stall     = true;
    auto stalled_sink = dyn<io::Write>::from_ref(stalled);
    auto error        = rstd::move(good.unwrap()).write_png(stalled_sink);
    ASSERT_TRUE(error.is_err());
    EXPECT_EQ(stalled.flushes, 0u);

    auto last   = bytes.len() - usize(1);
    bytes[last] = u8(bytes[last].get().to_primitive() ^ 1u);
    auto opened = liimage::Image::open(bytes.as_slice());
    ASSERT_TRUE(opened.is_ok());
    auto bounded = rstd::move(opened.unwrap()).crop({ u32(2), u32(1), u32(3), u32(1) });
    ASSERT_TRUE(bounded.is_ok());
    ShortWriter writer;
    auto        sink     = dyn<io::Write>::from_ref(writer);
    auto        finished = rstd::move(bounded.unwrap()).write_png(sink);
    ASSERT_TRUE(finished.is_err());
    EXPECT_TRUE(finished.unwrap_err().is_Png());
    EXPECT_EQ(writer.flushes, 0u);
    EXPECT_TRUE(lipng::decode(writer.bytes.as_slice()).is_err());
}

#endif

#if LITO_FEAT_PNG && LITO_FEAT_JPEG
TEST(ImageRegions, RandomAccessUsesPreparedProgressiveJpegAndAdam7Decoders) {
    auto jpeg      = vertical_jpeg(true);
    auto jpeg_open = liimage::Image::open(jpeg.as_slice());
    ASSERT_TRUE(jpeg_open.is_ok());
    auto jpeg_image = jpeg_open.unwrap();
    EXPECT_TRUE(jpeg_image.info().format == liimage::Format::Jpeg);
    EXPECT_TRUE(jpeg_image.info().access == liimage::Access::Materialize);
    auto region = rstd::move(jpeg_image).region().unwrap();
    auto gray =
        licolor::PixelBuffer::make(u32(1), u32(1), licolor::PixelFormat::Gray8, usize(1)).unwrap();
    EXPECT_TRUE(region.prepare_to({ u32(), u32(16), u32(1), u32(1) }, gray.view_mut()).is_ok());
    EXPECT_TRUE(region.info().access == liimage::Access::Random);
    EXPECT_TRUE(region.prepare_to({ u32(), u32(), u32(1), u32(1) }, gray.view_mut()).is_ok());
    EXPECT_EQ(gray.bytes(), "\x80"_bytes);
    EXPECT_TRUE(region.finish().is_ok());

    auto input      = sample_png(u32(9), u32(11), lipng::Interlace::Adam7);
    auto compressed = lipng::encode(input);
    ASSERT_TRUE(compressed.is_ok());
    auto  bytes = compressed.unwrap();
    usize position {};
    auto  opened = liimage::Image::open(ShortReader { bytes.as_slice(), position, usize(2) });
    ASSERT_TRUE(opened.is_ok());
    auto interlaced = opened.unwrap();
    EXPECT_LT(position, bytes.len());
    EXPECT_TRUE(interlaced.info().access == liimage::Access::Materialize);
    auto pixels = rstd::move(interlaced).materialize();
    ASSERT_TRUE(pixels.is_ok());
    auto full = pixels.unwrap();
    EXPECT_EQ(full.bytes(), input.pixels.as_slice());
    EXPECT_EQ(position, bytes.len());

    liimage::Limits limits;
    limits.allow_full_decode_fallback = false;
    auto limited                      = liimage::Image::open(bytes.as_slice(), limits);
    ASSERT_TRUE(limited.is_ok());
    auto result = rstd::move(limited.unwrap()).materialize();
    ASSERT_TRUE(result.is_err());
    EXPECT_TRUE(result.unwrap_err().is_UnsupportedAccess());
}

TEST(ImageRegions, BaselineJpegCropsShortReadStripsWithoutMaterializing) {
    auto            jpeg = vertical_jpeg();
    usize           position {};
    liimage::Limits limits;
    limits.allow_full_decode_fallback = false;
    limits.max_raster_bytes           = usize(1);
    limits.max_jpeg_coefficient_bytes = usize(256);
    auto opened = liimage::Image::open(ShortReader { jpeg.as_slice(), position, usize(1) }, limits);
    ASSERT_TRUE(opened.is_ok());
    EXPECT_LT(position, jpeg.len());
    auto image = opened.unwrap();
    EXPECT_TRUE(image.info().access == liimage::Access::Windowed);
    auto cropped = rstd::move(image).crop({ u32(), u32(7), u32(1), u32(8) });
    ASSERT_TRUE(cropped.is_ok());
    ShortWriter writer;
    auto        sink = dyn<io::Write>::from_ref(writer);
    ASSERT_TRUE(rstd::move(cropped.unwrap()).write_png(sink).is_ok());
    EXPECT_EQ(position, jpeg.len());
    auto decoded = lipng::decode(writer.bytes.as_slice());
    ASSERT_TRUE(decoded.is_ok());
    auto png = decoded.unwrap();
    EXPECT_EQ(png.header.height, u32(8));
    EXPECT_EQ(png.pixels.as_slice(), "\x80\x80\x80\x80\x80\x80\x80\x80"_bytes);

    jpeg.truncate(jpeg.len() - usize(2));
    auto truncated = liimage::Image::open(jpeg.as_slice(), limits);
    ASSERT_TRUE(truncated.is_ok());
    auto first_row = rstd::move(truncated.unwrap()).crop({ u32(), u32(), u32(1), u32(1) });
    ASSERT_TRUE(first_row.is_ok());
    ShortWriter unfinished;
    auto        second_sink = dyn<io::Write>::from_ref(unfinished);
    auto        result      = rstd::move(first_row.unwrap()).write_png(second_sink);
    ASSERT_TRUE(result.is_err());
    EXPECT_TRUE(result.unwrap_err().is_Jpeg());
    EXPECT_EQ(unfinished.flushes, 0u);
}

#endif

#if LITO_FEAT_PNG
TEST(ImageRegions, ValidatesRequestsAndWritesPaddedViews) {
    auto input  = sample_png(u32(4), u32(25), lipng::Interlace::None);
    auto bytes  = lipng::encode(input).unwrap();
    auto opened = liimage::Image::open(bytes.as_slice());
    ASSERT_TRUE(opened.is_ok());
    auto          region = rstd::move(opened.unwrap()).region().unwrap();
    array<u8, 36> storage {};
    auto          view = licolor::PixelViewMut {
        u32(4), u32(2), licolor::PixelFormat::Rgba8, usize(20), storage.as_mut_slice()
    };
    auto wrong_order = region.prepare_to({ u32(1), u32(), u32(3), u32(2) }, view);
    ASSERT_TRUE(wrong_order.is_err());
    EXPECT_TRUE(wrong_order.unwrap_err().is_InvalidPixels());
    auto subview = view.subview(u32(), u32(), u32(3), u32(2)).unwrap();
    ASSERT_TRUE(region.prepare_to({ u32(1), u32(), u32(3), u32(2) }, subview).is_ok());
    ASSERT_TRUE(region.prepare_to({ u32(), u32(2), u32(4), u32(2) }, view).is_ok());
    const auto stored = storage.as_slice();
    const auto source = input.pixels.as_slice();
    EXPECT_EQ(stored.subslice(usize(), usize(16)), source.subslice(usize(32), usize(16)));
    EXPECT_EQ(stored.subslice(usize(20), usize(16)), source.subslice(usize(48), usize(16)));
    EXPECT_EQ(stored.subslice(usize(16), usize(4)), "\x00\x00\x00\x00"_bytes);
    ASSERT_TRUE(region.prepare_to({ u32(), u32(1), u32(4), u32(2) }, view).is_ok());
    ASSERT_TRUE(region.prepare_to({ u32(), u32(22), u32(4), u32(2) }, view).is_ok());
    auto backwards = region.prepare_to({ u32(), u32(1), u32(4), u32(2) }, view);
    ASSERT_TRUE(backwards.is_err());
    EXPECT_TRUE(backwards.unwrap_err().is_UnsupportedAccess());
    EXPECT_TRUE(region.finish().is_ok());
    EXPECT_TRUE(region.finish().is_ok());
}

#endif

#if LITO_FEAT_JPEG
TEST(ImageRegions, OwnsAnEncodedByteRangeAndPreservesCmyk) {
    auto jpeg = jpeg_with_quantizer();
    jpeg.extend_from_slice("\xff\xee\x00\x0e"
                           "Adobe\x00\x64\x00\x00\x00\x00\x00"
                           "\xff\xc0\x00\x14\x08\x00\x01\x00\x01"
                           "\x04\x01\x11\x00\x02\x11\x00\x03\x11\x00\x04\x11\x00"
                           "\xff\xda\x00\x0e\x04\x01\x00\x02\x00\x03\x00\x04\x00\x00\x3f\x00"
                           "\x28\xa2\x8a\xff\xd9"_bytes);
    Vec<u8> wrapped;
    wrapped.extend_from_slice("pre"_bytes);
    wrapped.extend_from_slice(jpeg.as_slice());
    wrapped.extend_from_slice("end"_bytes);
    auto source = io::SharedReadAt::make(io::Cursor(rstd::move(wrapped)));
    auto range  = io::ReadRange::make(rstd::move(source), u64(3), u64(jpeg.len().to_primitive()));
    ASSERT_TRUE(range.is_ok());

    liimage::Limits limits;
    limits.max_input_bytes = jpeg.len();
    auto decoded           = liimage::Image::open(range.unwrap(), limits);
    ASSERT_TRUE(decoded.is_ok());
    auto image = decoded.unwrap();
    EXPECT_TRUE(image.info().cmyk_inverted);
    EXPECT_TRUE(image.info().pixel_format == licolor::PixelFormat::Cmyk8);
    auto pixels = rstd::move(image).materialize();
    ASSERT_TRUE(pixels.is_ok());
    auto full = pixels.unwrap();
    EXPECT_EQ(full.bytes(), "\x80\x80\x80\x80"_bytes);
}

#endif

#if LITO_FEAT_PNG
TEST(ImageRegions, CompletesRowEncoderAndReadsPngWithinItsRange) {
    ShortWriter writer;
    auto        sink = dyn<io::Write>::from_ref(writer);
    auto        made = lipng::RowEncoder::open(
        sink, u32(1), u32(2), licolor::PixelFormat::Gray8, { .idat_chunk_bytes = u32(1) });
    ASSERT_TRUE(made.is_ok());
    auto encoder = made.unwrap();
    ASSERT_TRUE(encoder.write_row("\x11"_bytes).is_ok());
    auto early = encoder.finish();
    ASSERT_TRUE(early.is_err());
    EXPECT_TRUE(early.unwrap_err().is_InvalidState());
    EXPECT_EQ(writer.flushes, 0u);
    ASSERT_TRUE(encoder.write_row("\x22"_bytes).is_ok());
    ASSERT_TRUE(encoder.finish().is_ok());
    ASSERT_TRUE(encoder.finish().is_ok());
    EXPECT_EQ(writer.flushes, 1u);

    auto    size = writer.bytes.len();
    Vec<u8> wrapped;
    wrapped.extend_from_slice("preamble"_bytes);
    wrapped.extend_from_slice(writer.bytes.as_slice());
    wrapped.extend_from_slice("tail"_bytes);
    auto source = io::SharedReadAt::make(io::Cursor(rstd::move(wrapped)));
    auto range  = io::ReadRange::make(rstd::move(source), u64(8), u64(size.to_primitive()));
    ASSERT_TRUE(range.is_ok());
    auto image = liimage::Image::open(range.unwrap());
    ASSERT_TRUE(image.is_ok());
    auto decoded = rstd::move(image.unwrap()).materialize();
    ASSERT_TRUE(decoded.is_ok());
    auto pixels = decoded.unwrap();
    EXPECT_EQ(pixels.bytes(), "\x11\x22"_bytes);
}

#endif
