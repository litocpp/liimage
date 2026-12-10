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
struct ByteReader {
    slice<u8> bytes;
    usize&    position;
};
} // namespace

namespace rstd
{
template<>
struct Impl<io::Read, ByteReader> : DefaultInImpl<io::Read, ByteReader> {
    auto read(mut_ref<u8[]> output) -> io::Result<usize> {
        auto& input = this->self();
        if (output.is_empty() || input.position == input.bytes.len()) return Ok(usize());
        output[usize()] = input.bytes[input.position++];
        return Ok(usize(1));
    }
};
} // namespace rstd

namespace
{
constexpr auto gray = licolor::PixelFormat::Gray8;

auto gray_pixels(u32 width, u32 height) -> licolor::PixelBuffer {
    auto pixels = licolor::PixelBuffer::make(width, height, gray, usize::MAX).unwrap();
    auto bytes  = pixels.view_mut().bytes;
    for (usize i {}; i < bytes.len(); ++i) bytes[i] = u8(i.to_primitive() % 251 + 1);
    return pixels;
}

#if LITO_FEAT_PNG
auto gray_png(const licolor::PixelBuffer& pixels,
              lipng::Interlace            interlace = lipng::Interlace::None) -> Vec<u8> {
    lipng::Image image;
    image.header = {
        pixels.width(), pixels.height(), lipng::ColorType::Grayscale, u8(8), interlace
    };
    image.pixels.extend_from_slice(pixels.bytes());
    return lipng::encode(image, { .idat_chunk_bytes = u32(7) }).unwrap();
}
#endif

#if LITO_FEAT_JPEG
auto gray_jpeg() -> Vec<u8> {
    Vec<u8> bytes;
    bytes.extend_from_slice("\xff\xd8\xff\xdb\x00\x43\x00"_bytes);
    for (usize i {}; i < usize(64); ++i) bytes.push(u8(8));
    bytes.extend_from_slice(
        "\xff\xc0\x00\x0b\x08\x00\x09\x00\x09\x01\x01\x11\x00"
        "\xff\xda\x00\x08\x01\x01\x00\x00\x3f\x00\x29\x69\x69\x6b\xff\xd9"_bytes);
    return bytes;
}
#endif

void expect_rect(liimage::Region& region, liimage::Rect rect, licolor::PixelView pixels) {
    auto scratch =
        licolor::PixelBuffer::make(rect.width, rect.height, pixels.format, usize::MAX).unwrap();
    const auto want = pixels.subview(rect.x, rect.y, rect.width, rect.height).unwrap();
    ASSERT_TRUE(region.prepare_to(rect, scratch.view_mut()).is_ok());
    for (u32 y {}; y < rect.height; ++y)
        EXPECT_EQ(scratch.view().row(y).unwrap(), want.row(y).unwrap());
}
} // namespace

TEST(ImageTiles, RandomRectanglesSpanTilesAndReuseCapacity) {
    auto expected = gray_pixels(u32(7), u32(5));
    auto opened   = liimage::Image::from_pixels(gray_pixels(u32(7), u32(5)));
    ASSERT_TRUE(opened.is_ok());
    auto tiled =
        opened.unwrap().tile_cache({ .width = u32(3), .height = u32(2), .max_tiles = usize(1) });
    ASSERT_TRUE(tiled.is_ok());
    auto region = tiled.unwrap().region().unwrap();
    EXPECT_TRUE(region.info().access == liimage::Access::Random);

    auto edge = region.tile_rect(u32(2), u32(2));
    ASSERT_TRUE(edge.is_ok());
    const auto corner = edge.unwrap();
    EXPECT_EQ(corner.x, u32(6));
    EXPECT_EQ(corner.y, u32(4));
    EXPECT_EQ(corner.width, u32(1));
    EXPECT_EQ(corner.height, u32(1));
    auto outside = region.tile_rect(u32::MAX, u32(2));
    ASSERT_TRUE(outside.is_err());
    EXPECT_TRUE(outside.unwrap_err().is_InvalidRegion());

    expect_rect(region, region.tile_rect(u32(), u32()).unwrap(), expected.view());
    const auto retained = region.tile_buffer_bytes();
    EXPECT_GE(retained, usize(6));
    expect_rect(region, corner, expected.view());

    const liimage::Rect area { u32(1), u32(1), u32(5), u32(4) };
    array<u8, 28>       bytes {};
    auto                dest =
        licolor::PixelViewMut { area.width, area.height, gray, usize(7), bytes.as_mut_slice() };
    ASSERT_TRUE(region.prepare_to(area, dest).is_ok());
    for (u32 y {}; y < area.height; ++y) {
        auto source = expected.view().row(area.y + y).unwrap();
        auto offset = usize(y.to_primitive()) * dest.stride;
        for (usize x {}; x < usize(5); ++x) EXPECT_EQ(bytes[offset + x], source[usize(1) + x]);
        EXPECT_EQ(bytes[offset + usize(5)], u8());
        EXPECT_EQ(bytes[offset + usize(6)], u8());
    }
    expect_rect(region, corner, expected.view());
    EXPECT_LE(region.tile_buffer_bytes(), retained);
    EXPECT_EQ(region.first_available_row(), u32());
    EXPECT_TRUE(region.finish().is_ok());
    EXPECT_EQ(region.tile_buffer_bytes(), usize());
    EXPECT_EQ(region.first_available_row(), u32(5));
}

#if LITO_FEAT_PNG
TEST(ImageTiles, WindowedPngReusesRowsAndRecoversAfterEviction) {
    auto            expected = gray_pixels(u32(7), u32(21));
    auto            bytes    = gray_png(expected);
    usize           position {};
    liimage::Limits limits;
    limits.max_raster_bytes           = usize();
    limits.max_working_bytes          = usize(1024);
    limits.allow_full_decode_fallback = false;
    auto opened = liimage::Image::open(ByteReader { bytes.as_slice(), position }, limits);
    ASSERT_TRUE(opened.is_ok());
    const auto header_end = position;
    auto       tiled      = opened.unwrap().tile_cache({ .width = u32(3), .height = u32(2) });
    ASSERT_TRUE(tiled.is_ok());
    auto region = tiled.unwrap().region().unwrap();
    EXPECT_TRUE(region.info().access == liimage::Access::Windowed);
    EXPECT_TRUE(region.info().format == liimage::Format::Png);
    EXPECT_EQ(position, header_end);

    expect_rect(region, region.tile_rect(u32(2), u32()).unwrap(), expected.view());
    const auto right_read = position;
    EXPECT_LT(right_read, bytes.len());
    expect_rect(region, region.tile_rect(u32(), u32()).unwrap(), expected.view());
    EXPECT_EQ(position, right_read);

    expect_rect(region, { u32(1), u32(2), u32(2), u32(1) }, expected.view());
    EXPECT_EQ(region.first_available_row(), u32());
    expect_rect(region, { u32(2), u32(1), u32(4), u32(9) }, expected.view());
    EXPECT_EQ(region.first_available_row(), u32(6));
    const auto retained = region.tile_buffer_bytes();
    EXPECT_GE(retained, usize(28));
    EXPECT_LE(retained, limits.max_working_bytes);

    auto       outside = licolor::PixelBuffer::make(u32(1), u32(2), gray, usize(2)).unwrap();
    const auto before_rejected = position;
    auto       rejected = region.prepare_to({ u32(), u32(5), u32(1), u32(2) }, outside.view_mut());
    ASSERT_TRUE(rejected.is_err());
    EXPECT_TRUE(rejected.unwrap_err().is_UnsupportedAccess());
    EXPECT_EQ(outside.bytes(), "\x00\x00"_bytes);
    EXPECT_EQ(position, before_rejected);
    expect_rect(region, { u32(2), u32(6), u32(3), u32(1) }, expected.view());
    EXPECT_EQ(position, before_rejected);

    expect_rect(region, { u32(6), u32(16), u32(1), u32(1) }, expected.view());
    EXPECT_EQ(region.first_available_row(), u32(14));
    expect_rect(region, { u32(), u32(14), u32(3), u32(2) }, expected.view());
    EXPECT_EQ(region.tile_buffer_bytes(), retained);
    EXPECT_TRUE(region.finish().is_ok());
    EXPECT_EQ(position, bytes.len());
    EXPECT_EQ(region.tile_buffer_bytes(), usize());
    EXPECT_EQ(region.first_available_row(), u32(21));
}

#endif

TEST(ImageTiles, WorkingLimitReducesCapacityAndRejectsAnOversizedSlot) {
    const liimage::Rect first { u32(), u32(), u32(3), u32(2) };
    auto                expected = gray_pixels(u32(7), u32(5));
    auto                source = liimage::Image::from_pixels(gray_pixels(u32(7), u32(5))).unwrap();
    auto                tiled  = rstd::move(source).tile_cache(
        { .width = first.width, .height = first.height, .max_tiles = usize(1) });
    ASSERT_TRUE(tiled.is_ok());
    auto region = tiled.unwrap().region().unwrap();
    expect_rect(region, first, expected.view());
    const auto one_tile = region.tile_buffer_bytes();
    ASSERT_GE(one_tile, usize(6));
    ASSERT_TRUE(region.finish().is_ok());

    liimage::Limits limits;
    limits.max_working_bytes = one_tile;
    auto bounded = liimage::Image::from_pixels(gray_pixels(u32(7), u32(5)), limits).unwrap();
    auto fitted  = rstd::move(bounded).tile_cache(
        { .width = first.width, .height = first.height, .max_tiles = usize::MAX });
    ASSERT_TRUE(fitted.is_ok());
    auto with_cap = fitted.unwrap().region().unwrap();
    expect_rect(with_cap, { u32(), u32(), u32(7), u32(5) }, expected.view());
    EXPECT_EQ(with_cap.tile_buffer_bytes(), one_tile);
    EXPECT_TRUE(with_cap.finish().is_ok());

    limits.max_working_bytes = one_tile - usize(1);
    auto oversized = liimage::Image::from_pixels(gray_pixels(u32(7), u32(5)), limits).unwrap();
    auto rejected =
        rstd::move(oversized).tile_cache({ .width = first.width, .height = first.height });
    ASSERT_TRUE(rejected.is_err());
    EXPECT_TRUE(rejected.unwrap_err().is_LimitExceeded());
}

#if LITO_FEAT_JPEG
TEST(ImageTiles, JpegRectanglesCrossMcuAndTileBoundaries) {
    auto            jpeg = gray_jpeg();
    liimage::Limits limits;
    limits.max_raster_bytes           = usize();
    limits.allow_full_decode_fallback = false;
    auto opened                       = liimage::Image::open(jpeg.as_slice(), limits);
    ASSERT_TRUE(opened.is_ok());
    auto image = opened.unwrap();
    ASSERT_TRUE(image.info().access == liimage::Access::Windowed);
    auto tiled =
        rstd::move(image).tile_cache({ .width = u32(4), .height = u32(3), .max_bands = usize(1) });
    ASSERT_TRUE(tiled.is_ok());
    auto region = tiled.unwrap().region().unwrap();
    EXPECT_TRUE(region.info().access == liimage::Access::Windowed);
    EXPECT_TRUE(region.info().format == liimage::Format::Jpeg);
    auto output = licolor::PixelBuffer::make(u32(2), u32(2), gray, usize(4)).unwrap();
    ASSERT_TRUE(region.prepare_to({ u32(7), u32(7), u32(2), u32(2) }, output.view_mut()).is_ok());
    EXPECT_EQ(output.bytes(), "\x80\x81\x82\x83"_bytes);
    const auto bottom = region.tile_rect(u32(2), u32(2)).unwrap();
    EXPECT_EQ(bottom.x, u32(8));
    EXPECT_EQ(bottom.y, u32(6));
    EXPECT_EQ(bottom.width, u32(1));
    EXPECT_EQ(bottom.height, u32(3));
    EXPECT_TRUE(region.finish().is_ok());

    usize position {};
    auto  streamed = liimage::Image::open(ByteReader { jpeg.as_slice(), position }, limits);
    ASSERT_TRUE(streamed.is_ok());
    const auto header = position;
    auto       window = streamed.unwrap().region().unwrap();
    EXPECT_EQ(position, header);
    ASSERT_TRUE(window.prepare_to({ u32(7), u32(7), u32(2), u32(2) }, output.view_mut()).is_ok());
    EXPECT_EQ(output.bytes(), "\x80\x81\x82\x83"_bytes);
    const auto end = position;
    ASSERT_TRUE(window.prepare_to({ u32(7), u32(7), u32(2), u32(2) }, output.view_mut()).is_ok());
    EXPECT_EQ(position, end);
    EXPECT_EQ(output.bytes(), "\x80\x81\x82\x83"_bytes);
    EXPECT_TRUE(window.finish().is_ok());
    EXPECT_EQ(position, jpeg.len());
}

#endif

#if LITO_FEAT_PNG
TEST(ImageTiles, ComposesWithCropResizeAndPngWriter) {
    auto                       input = gray_pixels(u32(7), u32(11));
    auto                       png   = gray_png(input);
    const liimage::Rect        source_crop { u32(1), u32(2), u32(5), u32(7) };
    const liimage::Rect        output_crop { u32(2), u32(1), u32(5), u32(3) };
    const liimage::TileOptions tiles { .width = u32(2), .height = u32(2), .max_bands = usize(1) };
    liimage::Limits            limits;
    limits.max_raster_bytes           = usize();
    limits.allow_full_decode_fallback = false;
    auto tiled                        = liimage::Image::open(png.as_slice(), limits)
                                            .unwrap()
                                            .crop(source_crop)
                                            .unwrap()
                                            .tile_cache(tiles)
                                            .unwrap()
                                            .resize(u32(9), u32(5))
                                            .unwrap()
                                            .tile_cache(tiles)
                                            .unwrap()
                                            .crop(output_crop);
    ASSERT_TRUE(tiled.is_ok());
    auto writer = io::Cursor(Vec<u8> {});
    auto sink   = dyn<io::Write>::from_ref(writer);
    ASSERT_TRUE(tiled.unwrap().write_png(sink).is_ok());
    auto actual = lipng::decode(writer.get_ref().as_slice());
    ASSERT_TRUE(actual.is_ok());
    auto decoded = actual.unwrap();

    auto full = liimage::Image::from_pixels(rstd::move(input))
                    .unwrap()
                    .crop(source_crop)
                    .unwrap()
                    .resize(u32(9), u32(5))
                    .unwrap()
                    .crop(output_crop)
                    .unwrap()
                    .materialize();
    ASSERT_TRUE(full.is_ok());
    auto expected = full.unwrap();
    EXPECT_EQ(decoded.header.width, expected.width());
    EXPECT_EQ(decoded.header.height, expected.height());
    EXPECT_EQ(decoded.pixels.as_slice(), expected.bytes());
}

TEST(ImageTiles, CroppedGridKeepsTilesWithinSingleBands) {
    auto expected = gray_pixels(u32(8), u32(17));
    auto bytes    = gray_png(expected);
    auto tiled    = liimage::Image::open(bytes.as_slice())
                        .unwrap()
                        .tile_cache({ .width = u32(4), .height = u32(3), .max_bands = usize(1) });
    ASSERT_TRUE(tiled.is_ok());
    const liimage::Rect crop { u32(1), u32(2), u32(7), u32(13) };
    auto                cropped = tiled.unwrap().crop(crop);
    ASSERT_TRUE(cropped.is_ok());
    auto       region = cropped.unwrap().region().unwrap();
    const auto first  = region.tile_rect(u32(), u32()).unwrap();
    EXPECT_EQ(first.x, u32());
    EXPECT_EQ(first.y, u32());
    EXPECT_EQ(first.width, u32(3));
    EXPECT_EQ(first.height, u32(1));
    const auto edge = region.tile_rect(u32(1), u32(2)).unwrap();
    EXPECT_EQ(edge.x, u32(3));
    EXPECT_EQ(edge.y, u32(4));
    EXPECT_EQ(edge.width, u32(4));
    EXPECT_EQ(edge.height, u32(3));
    const auto view = expected.view().subview(crop.x, crop.y, crop.width, crop.height).unwrap();
    expect_rect(region, edge, view);
    expect_rect(region, region.tile_rect(u32(), u32(2)).unwrap(), view);
    EXPECT_EQ(region.first_available_row(), u32(4));
    EXPECT_TRUE(region.finish().is_ok());
}

TEST(ImageTiles, PreservesMaterializeFallbackAndLateStreamErrors) {
    auto                       input = gray_pixels(u32(7), u32(21));
    auto                       adam7 = gray_png(input, lipng::Interlace::Adam7);
    const liimage::TileOptions tiles { .width = u32(3), .height = u32(2) };
    auto cached = liimage::Image::open(adam7.as_slice()).unwrap().tile_cache(tiles);
    ASSERT_TRUE(cached.is_ok());
    auto region = cached.unwrap().region().unwrap();
    EXPECT_TRUE(region.info().access == liimage::Access::Materialize);
    expect_rect(region, region.tile_rect(u32(2), u32(2)).unwrap(), input.view());
    EXPECT_TRUE(region.info().access == liimage::Access::Random);
    expect_rect(region, region.tile_rect(u32(), u32()).unwrap(), input.view());
    EXPECT_TRUE(region.finish().is_ok());

    liimage::Limits limits;
    limits.allow_full_decode_fallback = false;
    auto restricted = liimage::Image::open(adam7.as_slice(), limits).unwrap().tile_cache(tiles);
    ASSERT_TRUE(restricted.is_ok());
    auto blocked = restricted.unwrap().region().unwrap();
    auto output  = licolor::PixelBuffer::make(u32(1), u32(1), gray, usize(1)).unwrap();
    const liimage::Rect one { u32(), u32(), u32(1), u32(1) };
    auto                missing = blocked.prepare_to(one, output.view_mut());
    ASSERT_TRUE(missing.is_err());
    EXPECT_TRUE(missing.unwrap_err().is_UnsupportedAccess());

    auto       damaged = gray_png(input);
    const auto last    = damaged.len() - usize(1);
    damaged[last]      = u8(damaged[last].get().to_primitive() ^ 1u);
    auto streamed      = liimage::Image::open(damaged.as_slice()).unwrap().tile_cache(tiles);
    ASSERT_TRUE(streamed.is_ok());
    auto pending = streamed.unwrap().region().unwrap();
    ASSERT_TRUE(pending.prepare_to(one, output.view_mut()).is_ok());
    EXPECT_GT(pending.tile_buffer_bytes(), usize());
    auto finished = pending.finish();
    ASSERT_TRUE(finished.is_err());
    EXPECT_TRUE(finished.unwrap_err().is_Png());
    EXPECT_EQ(pending.tile_buffer_bytes(), usize());
}

#endif

#if LITO_FEAT_JPEG
TEST(ImageTiles, ReleasesWindowWhenTheFirstBandFails) {
    auto bytes   = gray_jpeg();
    auto encoded = bytes.as_slice().subslice(usize(), bytes.len() - usize(6));
    auto opened  = liimage::Image::open(encoded);
    ASSERT_TRUE(opened.is_ok());
    auto region = opened.unwrap().region().unwrap();
    auto output = licolor::PixelBuffer::make(u32(1), u32(1), gray, usize(1)).unwrap();
    auto read   = region.prepare_to({ u32(), u32(), u32(1), u32(1) }, output.view_mut());
    ASSERT_TRUE(read.is_err());
    EXPECT_TRUE(read.unwrap_err().is_Jpeg());
    EXPECT_EQ(region.tile_buffer_bytes(), usize());
    EXPECT_EQ(region.first_available_row(), u32(9));
    auto done = region.finish();
    ASSERT_TRUE(done.is_err());
    EXPECT_TRUE(done.unwrap_err().is_InvalidState());
}

#endif

TEST(ImageTiles, ValidatesOptionsAndEnumeratesRegionsWithoutCaching) {
    const liimage::TileOptions invalid[] {
        { .width = u32() },
        { .height = u32() },
        { .max_tiles = usize() },
        { .max_bands = usize() },
    };
    for (const auto& options : invalid) {
        auto source = liimage::Image::from_pixels(gray_pixels(u32(3), u32(2))).unwrap();
        auto tiled  = rstd::move(source).tile_cache(options);
        ASSERT_TRUE(tiled.is_err());
        EXPECT_TRUE(tiled.unwrap_err().is_InvalidRegion());
    }
    auto source = liimage::Image::from_pixels(gray_pixels(u32(129), u32(130))).unwrap();
    auto plain  = rstd::move(source).region().unwrap();
    auto tile   = plain.tile_rect(u32(1), u32(1));
    ASSERT_TRUE(tile.is_ok());
    const auto edge = tile.unwrap();
    EXPECT_EQ(edge.x, u32(128));
    EXPECT_EQ(edge.y, u32(128));
    EXPECT_EQ(edge.width, u32(1));
    EXPECT_EQ(edge.height, u32(2));
    EXPECT_EQ(plain.tile_buffer_bytes(), usize());
    auto missing = plain.tile_rect(u32(2), u32());
    ASSERT_TRUE(missing.is_err());
    EXPECT_TRUE(missing.unwrap_err().is_InvalidRegion());
}
