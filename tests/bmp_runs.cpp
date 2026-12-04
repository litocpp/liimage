#include <rstd/test/gtest.hpp>
import liimage;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace
{
void append_le(Vec<u8>& bytes, unsigned value, unsigned count = 4) {
    for (unsigned i = 0; i < count; ++i) bytes.push(u8((value >> (8 * i)) & 255));
}

auto compressed(unsigned  width,
                unsigned  height,
                unsigned  depth,
                unsigned  compression,
                slice<u8> payload,
                slice<u8> palette = {},
                unsigned  header  = 40) -> Vec<u8> {
    Vec<u8>    bytes;
    const auto offset = 14 + header + unsigned(palette.len().to_primitive());
    bytes.extend_from_slice("BM"_bytes);
    append_le(bytes, offset + unsigned(payload.len().to_primitive()));
    append_le(bytes, 0);
    append_le(bytes, offset);
    append_le(bytes, header);
    append_le(bytes, width);
    append_le(bytes, height);
    append_le(bytes, 1, 2);
    append_le(bytes, depth, 2);
    append_le(bytes, compression);
    append_le(bytes, unsigned(payload.len().to_primitive()));
    append_le(bytes, 0);
    append_le(bytes, 0);
    append_le(bytes, unsigned(palette.len().to_primitive() / 4));
    append_le(bytes, 0);
    bytes.resize(usize(14 + header), u8());
    bytes.extend_from_slice(palette);
    bytes.extend_from_slice(payload);
    return bytes;
}

constexpr auto palette  = "\xff\0\0\0\0\0\xff\0\0\xff\0\0"_bytes;
constexpr auto bi_level = "\xff\xff\xff\0\0\0\0\0"_bytes;
} // namespace

TEST(BmpRuns, Rle8CombinesEncodedAbsoluteAndDeltaCommands) {
    const auto payload = "\x02\x01\0\x02\x01\0\0\x03\x02\x01\x02\0\0\0"
                         "\0\x02\x01\x01\x02\x02\0\x01"_bytes;
    auto       encoded = compressed(6, 3, 8, 1, payload, palette);
    auto       opened  = liimage::Image::open(encoded.as_slice());
    ASSERT_TRUE(opened.is_ok());
    auto image = opened.unwrap();
    EXPECT_TRUE(image.info().access == liimage::Access::Materialize);
    auto result = rstd::move(image).materialize();
    ASSERT_TRUE(result.is_ok());
    auto pixels = result.unwrap();

    EXPECT_EQ(pixels.view().row(u32()).unwrap(), "\0\0\0\0\xff\0\0\xff\0\0\0\0\0\0\0\0\0\0"_bytes);
    EXPECT_EQ(pixels.view().row(u32(1)).unwrap(), "\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0"_bytes);
    EXPECT_EQ(pixels.view().row(u32(2)).unwrap(),
              "\xff\0\0\xff\0\0\0\0\0\0\xff\0\xff\0\0\0\xff\0"_bytes);

    liimage::Limits limits;
    limits.allow_full_decode_fallback = false;
    auto denied = liimage::Image::open(encoded.as_slice(), limits).unwrap().materialize();
    ASSERT_TRUE(denied.is_err());
    EXPECT_TRUE(denied.unwrap_err().is_UnsupportedAccess());
    limits.allow_full_decode_fallback = true;
    limits.max_raster_bytes           = usize(53);
    auto limited = liimage::Image::open(encoded.as_slice(), limits).unwrap().materialize();
    ASSERT_TRUE(limited.is_err());
    EXPECT_TRUE(limited.unwrap_err().is_LimitExceeded());
}

TEST(BmpRuns, Rle4AlternatesNibblesAndConsumesAbsolutePadding) {
    const auto data    = "\0\x05\x12\x12\x1f\x97\x03\x21\0\x01"_bytes;
    auto       encoded = compressed(8, 1, 4, 2, data, palette);
    auto       result  = liimage::Image::open(encoded.as_slice()).unwrap().materialize();
    ASSERT_TRUE(result.is_ok());
    auto pixels = result.unwrap();
    EXPECT_EQ(pixels.bytes(),
              "\xff\0\0\0\xff\0\xff\0\0\0\xff\0"
              "\xff\0\0\0\xff\0\xff\0\0\0\xff\0"_bytes);
}

TEST(BmpRuns, Os2Rle24ReadsLiteralByteAndPixelCountVariants) {
    const slice<u8> cases[] { "\0\x06\xff\0\0\0\xff\0\x01\0\0\xff\0\x01"_bytes,
                              "\0\x03\xff\0\0\0\xff\0\0\0\xff\0\0\x01"_bytes };
    for (auto body : cases) {
        auto encoded = compressed(3, 1, 24, 4, body, {}, 64);
        auto result  = liimage::Image::open(encoded.as_slice()).unwrap().materialize();
        ASSERT_TRUE(result.is_ok());
        auto pixels = result.unwrap();
        EXPECT_EQ(pixels.bytes(), "\0\0\xff\0\xff\0\xff\0\0"_bytes);

        liimage::Limits limits;
        limits.max_working_bytes = body.len() - usize(1);
        auto limited = liimage::Image::open(encoded.as_slice(), limits).unwrap().materialize();
        ASSERT_TRUE(limited.is_err());
        EXPECT_TRUE(limited.unwrap_err().is_LimitExceeded());
    }
}

TEST(BmpRuns, Os2HuffmanUsesPaletteAndDecodesTerminatingAndMakeupRuns) {
    // File rows are W0 B2 W65 and W3 B64, with and without T.4 EOL markers.
    const slice<u8> cases[] { "\x00\x04\xd7\xd8\xe0\x03\x00\x78\x6e"_bytes,
                              "\x35\xf6\x3c\x01\xe1\xb8"_bytes };
    for (auto body : cases) {
        auto encoded = compressed(67, 2, 1, 3, body, bi_level, 64);
        auto result  = liimage::Image::open(encoded.as_slice()).unwrap().materialize();
        ASSERT_TRUE(result.is_ok());
        auto       pixels = result.unwrap();
        const auto black  = "\0\0\0"_bytes;
        const auto white  = "\xff\xff\xff"_bytes;
        const auto top    = pixels.view().row(u32()).unwrap();
        const auto bottom = pixels.view().row(u32(1)).unwrap();
        for (usize x {}; x < usize(67); ++x) {
            EXPECT_EQ(top.subslice(x * usize(3), usize(3)), x < usize(3) ? white : black);
            EXPECT_EQ(bottom.subslice(x * usize(3), usize(3)), x < usize(2) ? black : white);
        }
    }
}

TEST(BmpRuns, RejectsOutOfBoundsCommandsAndTruncatedRuns) {
    const slice<u8> invalid_rle[] { "\x03\x01\0\x01"_bytes,
                                    "\0\x02\x01\x01\0\x01"_bytes,
                                    "\x01\x03\0\x01"_bytes };
    for (auto body : invalid_rle) {
        auto encoded = compressed(2, 1, 8, 1, body, palette);
        auto result  = liimage::Image::open(encoded.as_slice()).unwrap().materialize();
        ASSERT_TRUE(result.is_err());
        EXPECT_TRUE(result.unwrap_err().is_InvalidBmp());
    }

    auto huffman = compressed(1, 1, 1, 3, "\xe0"_bytes, bi_level, 64);
    auto overrun = liimage::Image::open(huffman.as_slice()).unwrap().materialize();
    ASSERT_TRUE(overrun.is_err());
    EXPECT_TRUE(overrun.unwrap_err().is_InvalidBmp());

    auto truncated = compressed(3, 1, 8, 1, "\0\x03\x01\x01"_bytes, palette);
    auto missing   = liimage::Image::open(truncated.as_slice()).unwrap().materialize();
    ASSERT_TRUE(missing.is_err());
    EXPECT_TRUE(missing.unwrap_err().is_Io());
}
