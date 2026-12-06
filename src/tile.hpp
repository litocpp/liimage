namespace liimage
{
class TileCache {
    struct State;
    Box<State, SharedAllocator> state_;

    explicit TileCache(Box<State, SharedAllocator> state) noexcept;

public:
    TileCache(TileCache&& other) noexcept;
    auto operator=(TileCache&& other) noexcept -> TileCache&;
    ~TileCache();

    static auto make(Region input, TileOptions options, usize max_working_bytes, const SharedAllocator& working)
        -> ImageResult<TileCache>;
    static auto make_line_window(Region input, usize max_working_bytes, const SharedAllocator& working)
        -> ImageResult<TileCache>;
    auto options() const noexcept -> TileOptions;
    auto access() const noexcept -> Access;
    auto first_available_row() const noexcept -> u32;
    auto buffer_bytes() const noexcept -> usize;
    auto resize_bytes() const noexcept -> usize;
    auto read(Rect rect, licolor::PixelViewMut destination) -> ImageResult<empty>;
    auto finish() -> ImageResult<empty>;
};
} // namespace liimage
