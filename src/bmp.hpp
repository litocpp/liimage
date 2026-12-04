namespace liimage
{
enum class BmpEncoding
{
    Dib,
    Rle4,
    Rle8,
    Rle24,
    Huffman1d,
    Jpeg,
    Png
};

struct Channel {
    unsigned shift {}, maximum {};

    auto sample(unsigned pixel) const noexcept -> byte {
        const auto value  = (pixel >> shift) & maximum;
        const auto scaled = (rstd::uint64_t(value) * 255 + maximum / 2) / maximum;
        return static_cast<byte>(scaled);
    }
};

struct Color {
    byte red {}, green {}, blue {};
};

struct Bitmap {
    ImageInfo   info;
    u64         pixel_offset, stride, file_end, payload_end;
    unsigned    bits {}, color_count {};
    bool        top_down {}, bgr {};
    Channel     channels[4] {};
    Color       colors[256] {};
    BmpEncoding encoding = BmpEncoding::Dib;
};

auto little_endian(const byte* bytes, unsigned count) noexcept -> unsigned;
auto read_bmp_bytes(Box<dyn<rstd::io::Read>>& reader, mut_ref<u8[]> output) -> ImageResult<empty>;
auto read_bitmap(Box<dyn<rstd::io::Read>>& reader, slice<u8> prefix, u64 limit, u64& position)
    -> ImageResult<Bitmap>;
auto decode_bmp_runs(const Bitmap& bitmap, Box<dyn<rstd::io::Read>>& input,
                     licolor::PixelViewMut output, usize max_working_bytes) -> ImageResult<empty>;
auto write_bmp_pixels(Region region, mut_ref<dyn<rstd::io::Write>> sink,
                      usize max_working_bytes, usize max_output_bytes) -> ImageResult<empty>;
} // namespace liimage
