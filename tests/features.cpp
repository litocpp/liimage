#include <rstd/test/gtest.hpp>
import liimage;

using namespace rstd::prelude;
using namespace rstd::literals;

#if ! LITO_FEAT_PNG || ! LITO_FEAT_JPEG || ! LITO_FEAT_BMP || ! LITO_FEAT_GIF || \
    ! LITO_FEAT_WEBP || ! LITO_FEAT_JXL
TEST(ImageFeatures, DisabledDecodersAreNotSelected) {
    const auto expect_unknown = [](slice<u8> bytes) {
        auto opened = liimage::Image::open(bytes);
        ASSERT_TRUE(opened.is_err());
        EXPECT_TRUE(opened.unwrap_err().is_UnknownFormat());
    };
#if ! LITO_FEAT_PNG
    expect_unknown("\x89PNG\r\n\x1a\n"_bytes);
#endif
#if ! LITO_FEAT_JPEG
    expect_unknown("\xff\xd8\xff\xd9"_bytes);
#endif
#if ! LITO_FEAT_BMP
    expect_unknown("BM"_bytes);
#endif
#if ! LITO_FEAT_GIF
    const auto gif = "GIF89a"_bytes;
    expect_unknown(gif);
    auto gif_animation = liimage::Animation::open(gif);
    ASSERT_TRUE(gif_animation.is_err());
    EXPECT_TRUE(gif_animation.unwrap_err().is_UnknownFormat());
#endif
#if ! LITO_FEAT_JXL
    expect_unknown("\xff\x0a"_bytes);
    expect_unknown("\x00\x00\x00\x0cJXL \x0d\x0a\x87\x0a"_bytes);
    EXPECT_TRUE(liimage::Animation::open("\xff\x0a"_bytes).unwrap_err().is_UnknownFormat());
#endif
#if ! LITO_FEAT_WEBP
    const auto webp = "RIFF\0\0\0\0WEBP"_bytes;
    expect_unknown(webp);
    auto webp_animation = liimage::Animation::open(webp);
    ASSERT_TRUE(webp_animation.is_err());
    EXPECT_TRUE(webp_animation.unwrap_err().is_UnknownFormat());
#endif
}
#endif

#if ! LITO_FEAT_PNG || ! LITO_FEAT_BMP || ! LITO_FEAT_JXL
TEST(ImageFeatures, DisabledWritersReportTheirFormat) {
    const auto make_image = [] {
        auto pixels =
            licolor::PixelBuffer::make(u32(1), u32(1), licolor::PixelFormat::Gray8, usize(1))
                .unwrap();
        return liimage::Image::from_pixels(rstd::move(pixels)).unwrap();
    };
#if ! LITO_FEAT_JXL
    auto jxl = make_image().write_jxl({});
    ASSERT_TRUE(jxl.is_err());
    auto jxl_error = jxl.unwrap_err();
    ASSERT_TRUE(jxl_error.is_UnsupportedFormat());
    EXPECT_EQ(jxl_error.as_UnsupportedFormat().format, liimage::Format::Jxl);
#endif
#if ! LITO_FEAT_PNG
    auto png = make_image().write_png({});
    ASSERT_TRUE(png.is_err());
    const auto png_error = png.unwrap_err();
    ASSERT_TRUE(png_error.is_UnsupportedFormat());
    EXPECT_EQ(png_error.as_UnsupportedFormat().format, liimage::Format::Png);
#endif
#if ! LITO_FEAT_BMP
    auto bmp = make_image().write_bmp({});
    ASSERT_TRUE(bmp.is_err());
    const auto bmp_error = bmp.unwrap_err();
    ASSERT_TRUE(bmp_error.is_UnsupportedFormat());
    EXPECT_EQ(bmp_error.as_UnsupportedFormat().format, liimage::Format::Bmp);
#endif
}
#endif
