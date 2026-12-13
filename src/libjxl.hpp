namespace liimage
{
struct LibJxlState;
struct LibJxlFrame {
    licolor::PixelBuffer pixels;
    u32                  delay_ms {};
};

class JxlStream {
    using Storage = Box<LibJxlState, SharedAllocator>;
    Storage state_;
    explicit JxlStream(Storage state);

public:
    JxlStream(JxlStream&&) noexcept;
    auto operator=(JxlStream&&) noexcept -> JxlStream&;
    ~JxlStream();

    static auto matches_signature(slice<u8> prefix) noexcept -> bool;
    static auto open(BufferedSource input, Limits limits, SharedAllocator working)
        -> ImageResult<JxlStream>;
    auto info() const noexcept -> ImageInfo;
    auto loop_count() const noexcept -> u32;
    auto decode(SharedAllocator pixels) && -> ImageResult<LibJxlFrame>;
    auto next_frame(SharedAllocator pixels) -> ImageResult<Option<LibJxlFrame>>;
};

auto encode_libjxl(licolor::PixelView            pixels,
                   mut_ref<dyn<rstd::io::Write>> sink,
                   usize                         max_output_bytes,
                   usize                         max_working_bytes,
                   SharedAllocator               working) -> ImageResult<empty>;
} // namespace liimage
