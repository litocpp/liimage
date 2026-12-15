module;
#include <rstd/enum.hpp>
export module liimage;
export import rstd;
export import licolor;
export import limediameta;
#if LITO_FEAT_JXL && ! LITO_FEAT_LIBJXL
import lijxl;
#endif
#if LITO_FEAT_GIF
import ligif;
#endif
#if LITO_FEAT_JPEG
import lijpeg;
#endif
#if LITO_FEAT_PNG
import lipng;
#endif
#if LITO_FEAT_WEBP
import liwebp;
#endif

using namespace rstd::prelude;

namespace liimage
{
struct ImageState;
struct RegionState;
struct PipelineAccess;
} // namespace liimage

export namespace liimage
{
enum class Format
{
    Memory,
    Png,
    Jpeg,
    Bmp,
    Webp,
    Gif,
    Jxl
};

enum class ErrorKind
{
    InvalidInput,
    Unsupported,
    Limit,
    Allocation,
    Io,
    Decode
};

#if LITO_FEAT_PNG
#define LIIMAGE_PNG_ERROR (Png, (lipng::Error cause;)),
#else
#define LIIMAGE_PNG_ERROR
#endif
#if LITO_FEAT_JPEG
#define LIIMAGE_JPEG_ERROR (Jpeg, (lijpeg::Error cause;)),
#else
#define LIIMAGE_JPEG_ERROR
#endif
#if LITO_FEAT_WEBP
#define LIIMAGE_WEBP_ERROR (Webp, (liwebp::Error cause;)),
#else
#define LIIMAGE_WEBP_ERROR
#endif
#if LITO_FEAT_GIF
#define LIIMAGE_GIF_ERROR (Gif, (ligif::Error cause;)),
#else
#define LIIMAGE_GIF_ERROR
#endif

#if LITO_FEAT_LIBJXL
#define LIIMAGE_JXL_ERROR (Jxl),
#elif LITO_FEAT_JXL
#define LIIMAGE_JXL_ERROR (Jxl, (lijxl::Error cause;)),
#else
#define LIIMAGE_JXL_ERROR
#endif

class Error {
    RSTD_ENUM(Error,
              (UnknownFormat),
              (InvalidState),
              (InvalidRegion),
              (InvalidPixels),
              (UnsupportedAccess),
              (UnsupportedPixels),
              (LimitExceeded),
              (Allocation),
              (Io, (rstd::io::Error cause;)),
              LIIMAGE_PNG_ERROR LIIMAGE_JPEG_ERROR(InvalidBmp),
              (UnsupportedBmp),
              LIIMAGE_WEBP_ERROR LIIMAGE_GIF_ERROR LIIMAGE_JXL_ERROR(UnsupportedFormat,
                                                                     (Format format;)))

public:
    auto kind() const noexcept -> ErrorKind;
};

#undef LIIMAGE_PNG_ERROR
#undef LIIMAGE_JPEG_ERROR
#undef LIIMAGE_WEBP_ERROR
#undef LIIMAGE_GIF_ERROR
#undef LIIMAGE_JXL_ERROR

template<typename T>
using ImageResult = Result<T, Error>;

enum class Access
{
    Random,
    ForwardRows,
    Materialize,
    Windowed
};

struct Rect {
    u32 x {}, y {}, width {}, height {};
};

struct TileOptions {
    u32   width { 128 }, height { 128 };
    usize max_tiles { 16 }, max_bands { 2 };
};

// Color and animation flags reported by the source codec.
struct ImageMetadata {
    bool srgb {}, has_icc_profile {}, has_gamma_or_chromaticities {}, animated {};
};

struct ImageInfo {
    u32                  width {}, height {};
    licolor::PixelFormat pixel_format  = licolor::PixelFormat::Gray8;
    Format               format        = Format::Memory;
    Access               access        = Access::Random;
    bool                 cmyk_inverted = false;
    ImageMetadata        metadata {};
};

struct Limits {
    usize max_input_bytes { 256 * 1024 * 1024 };
    usize max_raster_bytes { 256 * 1024 * 1024 };
    usize max_png_image_bytes { 256 * 1024 * 1024 };
    // Applies to codec scratch, resize, caches, and standalone raster rows.
    usize max_working_bytes { 256 * 1024 * 1024 };
    usize max_jpeg_coefficient_bytes { 256 * 1024 * 1024 };
    usize max_png_chunks { 65536 };
    bool  allow_full_decode_fallback = true;
    bool  require_jpeg_eof           = false;
    bool  png_jpeg_only              = false;
    // Charges fixed PNG/JPEG decoder allocations and forward resize buffers to the working limit.
    bool account_fixed_working_bytes = false;
    // Disable still-image access to GIF when the caller will use Animation instead.
    bool allow_gif_first_frame = true;
    // Keep a Metadata::collect() handle for the source packets. Trailing packets appear at EOF.
    limediameta::Metadata metadata {};
};

using rstd::alloc::SharedAllocator;

struct DecodeAllocators {
    SharedAllocator working;
    SharedAllocator pixels;

    auto clone() const -> DecodeAllocators { return { working.clone(), pixels.clone() }; }
};

class Region {
    using Storage = Box<RegionState, SharedAllocator>;
    Option<Storage> state_;
    explicit Region(Storage state) noexcept;
    friend struct PipelineAccess;

public:
    Region(Region&&) noexcept;
    auto operator=(Region&&) noexcept -> Region&;
    ~Region();

    auto info() const noexcept -> ImageInfo;
    // Retained row and filter buffers owned by this resize node.
    auto resize_buffer_bytes() const noexcept -> usize;
    // Retained buffers and slot metadata of the active tile cache or line window.
    auto tile_buffer_bytes() const noexcept -> usize;
    // The visible height denotes an exhausted or ended session.
    auto first_available_row() const noexcept -> u32;
    // Zero-based grid coordinates in the visible view, clipped to its edges.
    auto tile_rect(u32 column, u32 row) const noexcept -> ImageResult<Rect>;
    // Windowed accepts rectangles starting at or below first_available_row().
    // A failed request may invalidate pixels already written to the destination.
    auto prepare_to(Rect rect, licolor::PixelViewMut destination) -> ImageResult<empty>;
    // Validates the remainder of the source and ends the session.
    auto finish() -> ImageResult<empty>;
};

class Image {
    using Storage = Box<ImageState, SharedAllocator>;
    Option<Storage> state_;
    explicit Image(Storage state) noexcept;
    friend struct PipelineAccess;

public:
    Image(Image&&) noexcept;
    auto operator=(Image&&) noexcept -> Image&;
    ~Image();

    // The slice must remain valid until the image or its region session is finished.
    static auto open(slice<u8> bytes, Limits limits = {}, DecodeAllocators allocators = {})
        -> ImageResult<Image>;
    // A reader supplies one encoded image. A PNG source must end at IEND.
    static auto open(Box<dyn<rstd::io::Read>, rstd::alloc::SharedAllocator> input,
                     Limits                                                 limits = {},
                     DecodeAllocators allocators = {}) -> ImageResult<Image>;

    template<typename R>
        requires rstd::Impled<R, rstd::io::Read>
    static auto open(R input, Limits limits = {}, DecodeAllocators allocators = {})
        -> ImageResult<Image> {
        auto source = Box<dyn<rstd::io::Read>, SharedAllocator>::try_make_in(
            allocators.working.clone(), rstd::move(input));
        if (source.is_err()) return Err(Error::Allocation());
        return open(source.unwrap(), limits, rstd::move(allocators));
    }

    // Uncompressed BMP can read pixel rectangles directly from the range.
    static auto open(rstd::io::ReadRange input,
                     Limits              limits     = {},
                     DecodeAllocators    allocators = {}) -> ImageResult<Image>;
    static auto from_pixels(licolor::PixelBuffer pixels, Limits limits = {}) -> ImageResult<Image>;

    auto info() const noexcept -> ImageInfo;
    auto crop(Rect rect) && -> ImageResult<Image>;
    // Uses pixel-centered Lanczos3 with premultiplied alpha.
    auto resize(u32 width, u32 height) && -> ImageResult<Image>;
    // Fits within the box, preserving aspect ratio to the nearest pixel without enlarging.
    // JPEG may decode at reduced resolution. Shrinking a static WebP uses forward rows.
    auto thumbnail(u32 max_width, u32 max_height) && -> ImageResult<Image>;
    // Random sources cache rectangles. Forward sources cache full-width tile bands.
    // The working limit can reduce the number of retained tiles or bands.
    auto tile_cache(TileOptions options = {}) && -> ImageResult<Image>;
    auto region() && -> ImageResult<Region>;
    auto materialize() && -> ImageResult<licolor::PixelBuffer>;
    // Converts channel layout and bit depth, preserving straight alpha and color encoding.
    auto materialize_rgba8() && -> ImageResult<licolor::PixelBuffer>;

    // On error the sink can contain an incomplete PNG.
    auto write_png(mut_ref<dyn<rstd::io::Write>> sink,
                   usize max_output_bytes = usize(256 * 1024 * 1024)) && -> ImageResult<empty>;
    // Encodes a single lossless JPEG XL image, treating the samples as sRGB.
    auto write_jxl(mut_ref<dyn<rstd::io::Write>> sink,
                   usize max_output_bytes = usize(256 * 1024 * 1024)) && -> ImageResult<empty>;
    // Writes uncompressed top-down BMP, preserving 8-bit samples and straight alpha.
    auto write_bmp(mut_ref<dyn<rstd::io::Write>> sink,
                   usize max_output_bytes = usize(256 * 1024 * 1024)) && -> ImageResult<empty>;
};

enum class Disposal
{
    Unspecified,
    Keep,
    Background,
    Previous
};

struct AnimationFrame {
    Image    image;
    Rect     source_rect;
    u32      delay_ms {};
    Disposal disposal = Disposal::Unspecified;
};

} // namespace liimage

namespace liimage
{
using BufferedSource =
    rstd::io::BufReader<Box<dyn<rstd::io::Read>, SharedAllocator>, SharedAllocator>;
} // namespace liimage

#if LITO_FEAT_LIBJXL
#include "libjxl.hpp"
#elif LITO_FEAT_JXL
namespace liimage
{
using JxlStream = lijxl::Decoder;
} // namespace liimage
#endif

export namespace liimage
{
class Animation {
#if LITO_FEAT_GIF || LITO_FEAT_WEBP || LITO_FEAT_JXL
    using Decoder = rstd::Choice<
#if LITO_FEAT_GIF
        rstd::choice_case<Format::Gif, ligif::AnimationDecoder>
#endif
#if LITO_FEAT_GIF && LITO_FEAT_WEBP
        ,
#endif
#if LITO_FEAT_WEBP
        rstd::choice_case<Format::Webp, liwebp::AnimationDecoder>
#endif
#if LITO_FEAT_JXL
#if LITO_FEAT_GIF || LITO_FEAT_WEBP
        ,
#endif
        rstd::choice_case<Format::Jxl, JxlStream>
#endif
        >;
    Option<Decoder>  decoder_;
    Limits           limits_;
    DecodeAllocators allocators_;
    explicit Animation(Decoder decoder, Limits limits, DecodeAllocators allocators) noexcept;
#endif

public:
    Animation(Animation&&) noexcept;
    auto operator=(Animation&&) noexcept -> Animation&;
    ~Animation();

    // The slice must remain valid for the duration of decoding.
    static auto open(slice<u8> bytes, Limits limits = {}, DecodeAllocators allocators = {})
        -> ImageResult<Animation>;
    // A reader supplies one GIF, animated WebP or animated JPEG XL stream.
    static auto open(Box<dyn<rstd::io::Read>, rstd::alloc::SharedAllocator> input,
                     Limits                                                 limits = {},
                     DecodeAllocators allocators = {}) -> ImageResult<Animation>;

    template<typename R>
        requires rstd::Impled<R, rstd::io::Read>
    static auto open(R input, Limits limits = {}, DecodeAllocators allocators = {})
        -> ImageResult<Animation> {
        auto source = Box<dyn<rstd::io::Read>, SharedAllocator>::try_make_in(
            allocators.working.clone(), rstd::move(input));
        if (source.is_err()) return Err(Error::Allocation());
        return open(source.unwrap(), limits, rstd::move(allocators));
    }

    template<typename R>
    static auto open(R input, Limits limits, SharedAllocator allocator) -> ImageResult<Animation> {
        auto working = allocator.clone();
        return open(rstd::move(input),
                    limits,
                    DecodeAllocators { rstd::move(working), rstd::move(allocator) });
    }

    // Full canvas dimensions and the pixel format and access of each returned frame.
    auto info() const noexcept -> ImageInfo;
    // Total plays so far specified by the stream, including the first. Zero means infinite.
    auto loop_count() const noexcept -> u32;
    // Each returned image owns its fully composed canvas. None indicates the end of the stream.
    auto next_frame() -> ImageResult<Option<AnimationFrame>>;
};
} // namespace liimage

export namespace rstd
{
template<>
struct Impl<fmt::Display, liimage::Error> : ImplBase<liimage::Error> {
    auto fmt(fmt::Formatter& f) const -> bool {
        using namespace rstd::literals;
        RSTD_MATCH(this->self()) {
            RSTD_CASE(UnknownFormat) {
                return f.write_str("unknown image format"_str);
            }
            RSTD_CASE(UnsupportedFormat) {
                return f.write_str("image format support is disabled"_str);
            }
            RSTD_CASE(InvalidState) {
                return f.write_str("invalid image state"_str);
            }
            RSTD_CASE(InvalidRegion) {
                return f.write_str("invalid image region"_str);
            }
            RSTD_CASE(InvalidPixels) {
                return f.write_str("invalid pixel view"_str);
            }
            RSTD_CASE(UnsupportedAccess) {
                return f.write_str("unsupported pixel access"_str);
            }
            RSTD_CASE(UnsupportedPixels) {
                return f.write_str("unsupported pixel format"_str);
            }
            RSTD_CASE(LimitExceeded) {
                return f.write_str("image limit exceeded"_str);
            }
            RSTD_CASE(Allocation) {
                return f.write_str("image allocation failed"_str);
            }
            RSTD_CASE(Io, cause) {
                return f.write_fmt(fmt::Arguments::make("image I/O: {}", cause));
            }
#if LITO_FEAT_PNG
            RSTD_CASE(Png, cause) {
                return f.write_fmt(fmt::Arguments::make("{}", cause));
            }
#endif
#if LITO_FEAT_JPEG
            RSTD_CASE(Jpeg, cause) {
                return f.write_fmt(fmt::Arguments::make("{}", cause));
            }
#endif
            RSTD_CASE(InvalidBmp) {
                return f.write_str("invalid BMP data"_str);
            }
            RSTD_CASE(UnsupportedBmp) {
                return f.write_str("unsupported BMP encoding"_str);
            }
#if LITO_FEAT_WEBP
            RSTD_CASE(Webp, cause) {
                return f.write_fmt(fmt::Arguments::make("{}", cause));
            }
#endif
#if LITO_FEAT_LIBJXL
            RSTD_CASE(Jxl) {
                return f.write_str("invalid JPEG XL data"_str);
            }
#elif LITO_FEAT_JXL
            RSTD_CASE(Jxl, cause) {
                return f.write_fmt(fmt::Arguments::make("{}", cause));
            }
#endif
#if LITO_FEAT_GIF
            RSTD_CASE(Gif, cause) {
                return f.write_fmt(fmt::Arguments::make("{}", cause));
            }
#endif
        }
        return false;
    }
};

template<>
struct Impl<fmt::Debug, liimage::Error> : Impl<fmt::Display, liimage::Error> {};

template<>
struct Impl<error::Error, liimage::Error> : DefaultInImpl<error::Error, liimage::Error> {
    auto source() const noexcept -> Option<error::ErrorRef> {
        RSTD_MATCH(this->self()) {
            RSTD_CASE(Io, cause) {
                return Some(dyn<error::Error>::from_ref(cause));
            }
#if LITO_FEAT_PNG
            RSTD_CASE(Png, cause) {
                return Some(dyn<error::Error>::from_ref(cause));
            }
#endif
#if LITO_FEAT_JPEG
            RSTD_CASE(Jpeg, cause) {
                return Some(dyn<error::Error>::from_ref(cause));
            }
#endif
#if LITO_FEAT_WEBP
            RSTD_CASE(Webp, cause) {
                return Some(dyn<error::Error>::from_ref(cause));
            }
#endif
#if LITO_FEAT_JXL && ! LITO_FEAT_LIBJXL
            RSTD_CASE(Jxl, cause) {
                return Some(dyn<error::Error>::from_ref(cause));
            }
#endif
#if LITO_FEAT_GIF
            RSTD_CASE(Gif, cause) {
                return Some(dyn<error::Error>::from_ref(cause));
            }
#endif
        default: return None();
        }
    }
};
} // namespace rstd

#include "node.hpp"
#include "bmp.hpp"
#include "resize.hpp"
#include "tile.hpp"
