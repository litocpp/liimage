namespace liimage
{
struct TileGrid {
    u32 width { 128 }, height { 128 };
    u32 x_phase {}, y_phase {};
};

struct ProducerStatus {
    ImageInfo image;
    TileGrid  grid;
    u32       first_row {};
    usize     resize_bytes {}, tile_bytes {};
};

struct RegionProducer {
    using Trait                  = RegionProducer;
    static constexpr bool direct = true;

    template<typename Self, typename Delegate = void>
    struct Api {
        using Trait = RegionProducer;

        auto status() const -> ProducerStatus { return rstd::trait_call<0>(this); }
        auto prepare(Rect rect, licolor::PixelViewMut output) -> ImageResult<empty> {
            return rstd::trait_call<1>(this, rect, output);
        }
        auto finish() -> ImageResult<empty> { return rstd::trait_call<2>(this); }
        auto shrink_on_load(u32 width, u32 height) -> ImageResult<empty> {
            return rstd::trait_call<3>(this, width, height);
        }
        auto take_pixels(usize limit, const SharedAllocator& pixels) -> ImageResult<Option<licolor::PixelBuffer>> {
            return rstd::trait_call<4>(this, limit, pixels);
        }
        auto reserve_working_bytes(usize bytes) -> ImageResult<empty> {
            return rstd::trait_call<5>(this, bytes);
        }
    };

    template<typename T>
    using Funcs = rstd::TraitFuncs<&T::status,
                                   &T::prepare,
                                   &T::finish,
                                   &T::shrink_on_load,
                                   &T::take_pixels,
                                   &T::reserve_working_bytes>;
};

using Producer = Box<dyn<RegionProducer>, SharedAllocator>;

struct ProducerDefaults {
    auto shrink_on_load(u32, u32) -> ImageResult<empty> { return Ok(empty {}); }
    auto take_pixels(usize, const SharedAllocator&) -> ImageResult<Option<licolor::PixelBuffer>> {
        return Ok(Option<licolor::PixelBuffer>());
    }
    auto reserve_working_bytes(usize) -> ImageResult<empty> { return Ok(empty {}); }
};

template<typename T, typename... Args>
auto make_producer(const SharedAllocator& working, Args&&... args) -> ImageResult<Producer> {
    auto made = Producer::try_make_in(working.clone(), T(rstd::forward<Args>(args)...));
    if (made.is_err()) return Err(Error::Allocation());
    return Ok(made.unwrap());
}

struct PipelineAccess {
    static auto image(Producer producer, Limits limits, DecodeAllocators allocators) -> ImageResult<Image>;
    static auto image(licolor::PixelBuffer pixels, Format format, Limits limits, DecodeAllocators allocators)
        -> ImageResult<Image>;
    static auto region(Producer producer, const SharedAllocator& working) -> ImageResult<Region>;
    static auto status(const Region& region) noexcept -> ProducerStatus;
    static auto reserve_working_bytes(Region& region, usize bytes) -> ImageResult<empty>;
};

auto open_source(Box<dyn<rstd::io::Read>, rstd::alloc::SharedAllocator> input, Limits limits, const SharedAllocator& working,
                 Option<rstd::io::ReadRange> range = {}) -> ImageResult<Producer>;
auto open_codec_source(Box<dyn<rstd::io::Read>, rstd::alloc::SharedAllocator> input, Format format, Limits limits, const SharedAllocator& working)
    -> ImageResult<Producer>;
#if LITO_FEAT_BMP
auto matches_bmp_signature(slice<u8> prefix) noexcept -> bool;
auto open_bmp(Box<dyn<rstd::io::Read>, rstd::alloc::SharedAllocator> input, slice<u8> prefix,
              Option<rstd::io::ReadRange> range, Limits limits, const SharedAllocator& working) -> ImageResult<Producer>;
#endif
auto pixel_error(licolor::PixelError error) -> Error;
auto raster_bytes(u32 width, u32 height, licolor::PixelFormat format) -> Option<usize>;
auto raster(u32 width, u32 height, licolor::PixelFormat format, usize limit, const SharedAllocator& = {})
    -> ImageResult<licolor::PixelBuffer>;
auto copy_rows(licolor::PixelView input, licolor::PixelViewMut output) -> ImageResult<empty>;
} // namespace liimage
