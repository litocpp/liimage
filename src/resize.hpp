namespace liimage
{
auto raster(u32 width, u32 height, licolor::PixelFormat format, usize limit)
    -> ImageResult<licolor::PixelBuffer>;

class Resizer {
    struct State;
    State* state_;

    explicit Resizer(State* state) noexcept: state_(state) {}
    void destroy() noexcept;

public:
    Resizer(Resizer&& other) noexcept;
    auto operator=(Resizer&& other) noexcept -> Resizer&;
    ~Resizer();

    static auto make(Region input, u32 width, u32 height, usize max_working_bytes)
        -> ImageResult<Resizer>;
    auto read_row(mut_ref<u8[]> destination) -> ImageResult<empty>;
    auto finish() -> ImageResult<empty>;
    auto buffer_bytes() const noexcept -> usize;
};
} // namespace liimage
