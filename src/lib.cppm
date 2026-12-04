module;
#include <rstd/enum.hpp>
export module liimage;
export import rstd;
export import licolor;
import lijpeg;
import lipng;

using namespace rstd::prelude;

namespace liimage
{
struct ImageState;
}

export namespace liimage
{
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
              (Png, (lipng::Error cause;)),
              (Jpeg, (lijpeg::Error cause;)))
};

template<typename T>
using ImageResult = Result<T, Error>;

enum class Format
{
    Memory,
    Png,
    Jpeg
};
enum class Access
{
    Random,
    ForwardRows,
    Materialize
};

struct Rect {
    u32 x {}, y {}, width {}, height {};
};

struct ImageInfo {
    u32                  width {}, height {};
    licolor::PixelFormat pixel_format  = licolor::PixelFormat::Gray8;
    Format               format        = Format::Memory;
    Access               access        = Access::Random;
    bool                 cmyk_inverted = false;
};

struct Limits {
    usize max_input_bytes { 256 * 1024 * 1024 };
    usize max_raster_bytes { 256 * 1024 * 1024 };
    usize max_png_image_bytes { 256 * 1024 * 1024 };
    // Applied to each codec's scratch, each resize node, and standalone raster rows.
    usize max_working_bytes { 256 * 1024 * 1024 };
    usize max_jpeg_coefficient_bytes { 256 * 1024 * 1024 };
    usize max_png_chunks { 65536 };
    bool  allow_full_decode_fallback = true;
};

class Region {
    ImageState* state_;
    explicit Region(ImageState* state) noexcept: state_(state) {}
    friend class Image;

public:
    Region(Region&&) noexcept;
    auto operator=(Region&&) noexcept -> Region&;
    ~Region();

    auto info() const noexcept -> ImageInfo;
    // Retained row and filter buffers owned by this resize node.
    auto resize_buffer_bytes() const noexcept -> usize;
    // ForwardRows accepts full-width rectangles in increasing order without overlap.
    // A failed request may invalidate pixels already written to the destination.
    auto prepare_to(Rect rect, licolor::PixelViewMut destination) -> ImageResult<empty>;
    // Validates the remainder of the source and ends the session.
    auto finish() -> ImageResult<empty>;
};

class Image {
    ImageState* state_;
    explicit Image(ImageState* state) noexcept: state_(state) {}

public:
    Image(Image&&) noexcept;
    auto operator=(Image&&) noexcept -> Image&;
    ~Image();

    // The slice must remain valid until the image or its region session is finished.
    static auto open(slice<u8> bytes, Limits limits = {}) -> ImageResult<Image>;
    // A reader supplies one encoded image. A PNG source must end at IEND.
    static auto open(Box<dyn<rstd::io::Read>> input, Limits limits = {}) -> ImageResult<Image>;

    template<typename R>
        requires rstd::Impled<R, rstd::io::Read>
    static auto open(R input, Limits limits = {}) -> ImageResult<Image> {
        auto source = Box<dyn<rstd::io::Read>>::try_make(rstd::move(input));
        if (source.is_err()) return Err(Error::Allocation());
        return open(source.unwrap(), limits);
    }

    static auto open(rstd::io::ReadRange input, Limits limits = {}) -> ImageResult<Image>;
    static auto from_pixels(licolor::PixelBuffer pixels, Limits limits = {}) -> ImageResult<Image>;

    auto info() const noexcept -> ImageInfo;
    auto crop(Rect rect) && -> ImageResult<Image>;
    // Uses pixel-centered Lanczos3 with premultiplied alpha. Output is forward-only
    // unless the dimensions are unchanged.
    auto resize(u32 width, u32 height) && -> ImageResult<Image>;
    // Fits within the box, preserving aspect ratio to the nearest pixel without enlarging.
    // An uncropped baseline JPEG may be decoded at reduced resolution.
    auto thumbnail(u32 max_width, u32 max_height) && -> ImageResult<Image>;
    auto region() && -> ImageResult<Region>;
    auto materialize() && -> ImageResult<licolor::PixelBuffer>;

    // On error the sink can contain an incomplete PNG.
    auto write_png(mut_ref<dyn<rstd::io::Write>> sink,
                   usize max_output_bytes = usize(256 * 1024 * 1024)) && -> ImageResult<empty>;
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
            RSTD_CASE(Png, cause) {
                return f.write_fmt(fmt::Arguments::make("{}", cause));
            }
            RSTD_CASE(Jpeg, cause) {
                return f.write_fmt(fmt::Arguments::make("{}", cause));
            }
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
            RSTD_CASE(Png, cause) {
                return Some(dyn<error::Error>::from_ref(cause));
            }
            RSTD_CASE(Jpeg, cause) {
                return Some(dyn<error::Error>::from_ref(cause));
            }
        default: return None();
        }
    }
};
} // namespace rstd

#include "resize.hpp"
