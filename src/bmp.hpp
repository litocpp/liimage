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

    auto sample(unsigned pixel) const noexcept -> u8 {
        const auto value  = (pixel >> shift) & maximum;
        const auto scaled = (rstd::uint64_t(value) * 255 + maximum / 2) / maximum;
        return u8(scaled);
    }
};

struct Color {
    u8 red {}, green {}, blue {};
};

struct Bitmap {
    ImageInfo   info;
    u64         pixel_offset, stride, file_end, payload_end;
    unsigned    bits {}, color_count {};
    bool        top_down {}, bgr {};
    array<Channel, 4> channels {};
    array<Color, 256> colors {};
    BmpEncoding encoding = BmpEncoding::Dib;
};

auto little_endian(slice<u8> bytes, usize offset, unsigned count) noexcept -> unsigned;
auto read_bmp_bytes(Box<dyn<rstd::io::Read>, rstd::alloc::SharedAllocator>& reader, mut_ref<u8[]> output) -> ImageResult<empty>;
auto read_bitmap(Box<dyn<rstd::io::Read>, rstd::alloc::SharedAllocator>& reader, slice<u8> prefix, u64 limit, u64& position)
    -> ImageResult<Bitmap>;
auto decode_bmp_runs(const Bitmap& bitmap, Box<dyn<rstd::io::Read>, rstd::alloc::SharedAllocator>& input,
                     licolor::PixelViewMut output, usize max_working_bytes,
                     const SharedAllocator& working) -> ImageResult<empty>;
auto write_bmp_pixels(Region region, mut_ref<dyn<rstd::io::Write>> sink,
                      usize max_working_bytes, usize max_output_bytes) -> ImageResult<empty>;
} // namespace liimage
