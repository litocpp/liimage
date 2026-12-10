module liimage;

using namespace rstd::prelude;
using namespace rstd::literals;

namespace liimage
{
namespace
{
namespace io = rstd::io;

template<typename Reader>
auto read_packet(Reader& input, mut_ref<u8[]> output) -> ImageResult<empty> {
    auto read = io::read_exact(input, output);
    if (read.is_err()) return Err(Error::Io(read.unwrap_err()));
    return Ok(empty {});
}

void store_color(mut_ref<u8[]> output, usize offset, Color color) noexcept {
    output[offset]            = color.red;
    output[offset + usize(1)] = color.green;
    output[offset + usize(2)] = color.blue;
}

auto draw_run(const Bitmap& bitmap,
              mut_ref<u8[]> output,
              slice<u8>     packet,
              unsigned      count,
              bool          repeated) -> ImageResult<empty> {
    for (unsigned i = 0; i < count; ++i) {
        const auto out = usize(i) * usize(3);
        if (bitmap.encoding == BmpEncoding::Rle24) {
            const auto pixel = repeated ? usize() : out;
            store_color(
                output, out, { packet[pixel + usize(2)], packet[pixel + usize(1)], packet[pixel] });
            continue;
        }

        unsigned index;
        if (bitmap.encoding == BmpEncoding::Rle4) {
            const auto packed = unsigned(packet[usize(repeated ? 0 : i / 2)].to_primitive());
            index             = (i % 2 == 0 ? packed >> 4 : packed & 15);
        } else {
            index = packet[usize(repeated ? 0 : i)].to_primitive();
        }
        if (index >= bitmap.color_count) return Err(Error::InvalidBmp());
        store_color(output, out, bitmap.colors[usize(index)]);
    }
    return Ok(empty {});
}

template<typename Reader>
auto decode_rle(const Bitmap&         bitmap,
                Reader&               input,
                licolor::PixelViewMut output,
                bool                  absolute_rle24_uses_bytes = false) -> ImageResult<empty> {
    const auto     width  = output.width.to_primitive();
    const auto     height = output.height.to_primitive();
    const bool     rgb    = bitmap.encoding == BmpEncoding::Rle24;
    unsigned       x {}, y {};
    array<u8, 766> packet {};

    for (;;) {
        auto ready = read_packet(input, packet.as_mut_slice().subslice(usize(), usize(2)));
        if (ready.is_err()) return ready;
        const auto count = unsigned(packet.as_slice()[usize(0)].to_primitive());
        const auto value = unsigned(packet.as_slice()[usize(1)].to_primitive());
        if (count == 0 && value == 1) return Ok(empty {});
        if (y == height) return Err(Error::InvalidBmp());

        if (count == 0 && value == 0) {
            x = 0;
            ++y;
            continue;
        }
        if (count == 0 && value == 2) {
            ready = read_packet(input, packet.as_mut_slice().subslice(usize(), usize(2)));
            if (ready.is_err()) return ready;
            const auto dx = unsigned(packet.as_slice()[usize(0)].to_primitive());
            const auto dy = unsigned(packet.as_slice()[usize(1)].to_primitive());
            if (dx > width - x || dy >= height - y) return Err(Error::InvalidBmp());
            x += dx;
            y += dy;
            continue;
        }

        const bool encoded = count != 0;
        auto       pixels  = encoded ? count : value;
        if (! encoded && rgb && absolute_rle24_uses_bytes) {
            if (value % 3 != 0) return Err(Error::InvalidBmp());
            pixels = value / 3;
        }
        if (pixels > width - x) return Err(Error::InvalidBmp());

        usize packed;
        if (encoded) {
            packed = usize(rgb ? 3 : 1);
            if (rgb) {
                ready = read_packet(input, packet.as_mut_slice().subslice(usize(2), usize(2)));
                if (ready.is_err()) return ready;
            }
        } else {
            packed             = usize(rgb                                    ? pixels * 3
                                       : bitmap.encoding == BmpEncoding::Rle4 ? (pixels + 1) / 2
                                                                              : pixels);
            const auto aligned = packed + packed % usize(2);
            ready = read_packet(input, packet.as_mut_slice().subslice(usize(), aligned));
            if (ready.is_err()) return ready;
        }

        auto row = output.row(u32(bitmap.top_down ? y : height - 1 - y));
        if (row.is_err()) return Err(pixel_error(row.unwrap_err()));
        const auto data = packet.as_slice().subslice(usize(encoded ? 1 : 0), packed);
        ready = draw_run(bitmap,
                         row.unwrap().subslice(usize(x) * usize(3), usize(pixels) * usize(3)),
                         data,
                         pixels,
                         encoded);
        if (ready.is_err()) return ready;
        x += pixels;
    }
}

auto decode_rle24(const Bitmap&                                     bitmap,
                  Box<dyn<io::Read>, rstd::alloc::SharedAllocator>& input,
                  licolor::PixelViewMut                             output,
                  usize                                             max_working_bytes,
                  const SharedAllocator&                            working) -> ImageResult<empty> {
    // IBM specifies byte counts. BMP Suite uses pixel counts for literal runs.
    ::alloc::vec::Vec<u8, SharedAllocator> compressed(working.clone());
    auto read = io::read_to_end_limited(input, compressed, max_working_bytes);
    if (read.is_err()) {
        auto error = read.unwrap_err();
        if (error.kind() == io::ErrorKind { io::ErrorKind::FileTooLarge })
            return Err(Error::LimitExceeded());
        return Err(Error::Io(rstd::move(error)));
    }

    auto canonical = io::Cursor(compressed.as_slice());
    auto result    = decode_rle(bitmap, canonical, output, true);
    if (result.is_ok()) return result;

    for (u32 y {}; y < output.height; ++y) {
        auto row = output.row(y);
        if (row.is_err()) return Err(pixel_error(row.unwrap_err()));
        auto pixels = row.unwrap();
        for (usize x {}; x < pixels.len(); ++x) pixels[x] = u8();
    }
    auto compatibility = io::Cursor(compressed.as_slice());
    return decode_rle(bitmap, compatibility, output);
}

struct FaxCode {
    unsigned bits {}, size {};
};

constexpr auto fax_code(ref<str> binary) noexcept -> FaxCode {
    FaxCode code;
    for (auto digit : binary.as_bytes()) {
        code.bits = (code.bits << 1) | unsigned(digit == u8('1'));
        ++code.size;
    }
    return code;
}

// ITU-T T.4 terminating and make-up code words, ordered by run length.
constexpr array<FaxCode, 64> white_terminating {
    fax_code("00110101"_str), fax_code("000111"_str),   fax_code("0111"_str),
    fax_code("1000"_str),     fax_code("1011"_str),     fax_code("1100"_str),
    fax_code("1110"_str),     fax_code("1111"_str),     fax_code("10011"_str),
    fax_code("10100"_str),    fax_code("00111"_str),    fax_code("01000"_str),
    fax_code("001000"_str),   fax_code("000011"_str),   fax_code("110100"_str),
    fax_code("110101"_str),   fax_code("101010"_str),   fax_code("101011"_str),
    fax_code("0100111"_str),  fax_code("0001100"_str),  fax_code("0001000"_str),
    fax_code("0010111"_str),  fax_code("0000011"_str),  fax_code("0000100"_str),
    fax_code("0101000"_str),  fax_code("0101011"_str),  fax_code("0010011"_str),
    fax_code("0100100"_str),  fax_code("0011000"_str),  fax_code("00000010"_str),
    fax_code("00000011"_str), fax_code("00011010"_str), fax_code("00011011"_str),
    fax_code("00010010"_str), fax_code("00010011"_str), fax_code("00010100"_str),
    fax_code("00010101"_str), fax_code("00010110"_str), fax_code("00010111"_str),
    fax_code("00101000"_str), fax_code("00101001"_str), fax_code("00101010"_str),
    fax_code("00101011"_str), fax_code("00101100"_str), fax_code("00101101"_str),
    fax_code("00000100"_str), fax_code("00000101"_str), fax_code("00001010"_str),
    fax_code("00001011"_str), fax_code("01010010"_str), fax_code("01010011"_str),
    fax_code("01010100"_str), fax_code("01010101"_str), fax_code("00100100"_str),
    fax_code("00100101"_str), fax_code("01011000"_str), fax_code("01011001"_str),
    fax_code("01011010"_str), fax_code("01011011"_str), fax_code("01001010"_str),
    fax_code("01001011"_str), fax_code("00110010"_str), fax_code("00110011"_str),
    fax_code("00110100"_str),
};

constexpr array<FaxCode, 64> black_terminating {
    fax_code("0000110111"_str),   fax_code("010"_str),          fax_code("11"_str),
    fax_code("10"_str),           fax_code("011"_str),          fax_code("0011"_str),
    fax_code("0010"_str),         fax_code("00011"_str),        fax_code("000101"_str),
    fax_code("000100"_str),       fax_code("0000100"_str),      fax_code("0000101"_str),
    fax_code("0000111"_str),      fax_code("00000100"_str),     fax_code("00000111"_str),
    fax_code("000011000"_str),    fax_code("0000010111"_str),   fax_code("0000011000"_str),
    fax_code("0000001000"_str),   fax_code("00001100111"_str),  fax_code("00001101000"_str),
    fax_code("00001101100"_str),  fax_code("00000110111"_str),  fax_code("00000101000"_str),
    fax_code("00000010111"_str),  fax_code("00000011000"_str),  fax_code("000011001010"_str),
    fax_code("000011001011"_str), fax_code("000011001100"_str), fax_code("000011001101"_str),
    fax_code("000001101000"_str), fax_code("000001101001"_str), fax_code("000001101010"_str),
    fax_code("000001101011"_str), fax_code("000011010010"_str), fax_code("000011010011"_str),
    fax_code("000011010100"_str), fax_code("000011010101"_str), fax_code("000011010110"_str),
    fax_code("000011010111"_str), fax_code("000001101100"_str), fax_code("000001101101"_str),
    fax_code("000011011010"_str), fax_code("000011011011"_str), fax_code("000001010100"_str),
    fax_code("000001010101"_str), fax_code("000001010110"_str), fax_code("000001010111"_str),
    fax_code("000001100100"_str), fax_code("000001100101"_str), fax_code("000001010010"_str),
    fax_code("000001010011"_str), fax_code("000000100100"_str), fax_code("000000110111"_str),
    fax_code("000000111000"_str), fax_code("000000100111"_str), fax_code("000000101000"_str),
    fax_code("000001011000"_str), fax_code("000001011001"_str), fax_code("000000101011"_str),
    fax_code("000000101100"_str), fax_code("000001011010"_str), fax_code("000001100110"_str),
    fax_code("000001100111"_str),
};

constexpr array<FaxCode, 27> white_makeup {
    fax_code("11011"_str),     fax_code("10010"_str),     fax_code("010111"_str),
    fax_code("0110111"_str),   fax_code("00110110"_str),  fax_code("00110111"_str),
    fax_code("01100100"_str),  fax_code("01100101"_str),  fax_code("01101000"_str),
    fax_code("01100111"_str),  fax_code("011001100"_str), fax_code("011001101"_str),
    fax_code("011010010"_str), fax_code("011010011"_str), fax_code("011010100"_str),
    fax_code("011010101"_str), fax_code("011010110"_str), fax_code("011010111"_str),
    fax_code("011011000"_str), fax_code("011011001"_str), fax_code("011011010"_str),
    fax_code("011011011"_str), fax_code("010011000"_str), fax_code("010011001"_str),
    fax_code("010011010"_str), fax_code("011000"_str),    fax_code("010011011"_str),
};

constexpr array<FaxCode, 27> black_makeup {
    fax_code("0000001111"_str),    fax_code("000011001000"_str),  fax_code("000011001001"_str),
    fax_code("000001011011"_str),  fax_code("000000110011"_str),  fax_code("000000110100"_str),
    fax_code("000000110101"_str),  fax_code("0000001101100"_str), fax_code("0000001101101"_str),
    fax_code("0000001001010"_str), fax_code("0000001001011"_str), fax_code("0000001001100"_str),
    fax_code("0000001001101"_str), fax_code("0000001110010"_str), fax_code("0000001110011"_str),
    fax_code("0000001110100"_str), fax_code("0000001110101"_str), fax_code("0000001110110"_str),
    fax_code("0000001110111"_str), fax_code("0000001010010"_str), fax_code("0000001010011"_str),
    fax_code("0000001010100"_str), fax_code("0000001010101"_str), fax_code("0000001011010"_str),
    fax_code("0000001011011"_str), fax_code("0000001100100"_str), fax_code("0000001100101"_str),
};

constexpr array<FaxCode, 13> shared_makeup {
    fax_code("00000001000"_str),  fax_code("00000001100"_str),  fax_code("00000001101"_str),
    fax_code("000000010010"_str), fax_code("000000010011"_str), fax_code("000000010100"_str),
    fax_code("000000010101"_str), fax_code("000000010110"_str), fax_code("000000010111"_str),
    fax_code("000000011100"_str), fax_code("000000011101"_str), fax_code("000000011110"_str),
    fax_code("000000011111"_str),
};

struct FaxNode {
    array<unsigned, 2> child {};
    int                run = -1;
};

struct FaxTree {
    array<FaxNode, 256> nodes {};
    unsigned            used = 1;

    constexpr auto add(FaxCode code, unsigned run) -> void {
        unsigned node = 0;
        for (unsigned remaining = code.size; remaining != 0; --remaining) {
            const auto bit  = (code.bits >> (remaining - 1)) & 1;
            auto&      next = nodes[usize(node)].child[usize(bit)];
            if (next == 0) next = used++;
            node = next;
        }
        nodes[usize(node)].run = int(run);
    }
};

constexpr auto make_fax_tree(bool black) -> FaxTree {
    FaxTree     tree;
    const auto& terminating = black ? black_terminating : white_terminating;
    const auto& makeup      = black ? black_makeup : white_makeup;
    for (unsigned i = 0; i < 64; ++i) tree.add(terminating[usize(i)], i);
    for (unsigned i = 0; i < 27; ++i) tree.add(makeup[usize(i)], (i + 1) * 64);
    for (unsigned i = 0; i < 13; ++i) tree.add(shared_makeup[usize(i)], 1792 + i * 64);
    return tree;
}

constexpr auto white_runs  = make_fax_tree(false);
constexpr auto black_runs  = make_fax_tree(true);
constexpr auto end_of_line = 2561u;

class FaxInput {
    Box<dyn<io::Read>, rstd::alloc::SharedAllocator>& input_;
    unsigned                                          next_ {}, bits_ {};

public:
    explicit FaxInput(Box<dyn<io::Read>, rstd::alloc::SharedAllocator>& input): input_(input) {}

    auto bit() -> ImageResult<unsigned> {
        if (bits_ == 0) {
            array<u8, 1> octet {};
            auto         read = read_bmp_bytes(input_, octet.as_mut_slice());
            if (read.is_err()) return Err(read.unwrap_err());
            next_ = octet.as_slice()[usize()].to_primitive();
            bits_ = 8;
        }
        --bits_;
        return Ok((next_ >> bits_) & 1);
    }

    auto fill_and_eol(unsigned zeros) -> ImageResult<unsigned> {
        for (;;) {
            auto next = bit();
            if (next.is_err()) return next;
            if (next.unwrap() != 0) break;
            if (zeros < 11) ++zeros;
        }
        if (zeros < 11) return Err(Error::InvalidBmp());
        return Ok(end_of_line);
    }

    auto symbol(const FaxTree& tree, bool allow_eol) -> ImageResult<unsigned> {
        unsigned node = 0, prefix = 0, length = 0;
        for (;;) {
            auto next = bit();
            if (next.is_err()) return next;
            const auto value = next.unwrap();
            prefix           = (prefix << 1) | value;
            ++length;
            node = tree.nodes[usize(node)].child[usize(value)];
            if (node == 0) {
                if (allow_eol && prefix == 0) return fill_and_eol(length);
                return Err(Error::InvalidBmp());
            }
            const auto run = tree.nodes[usize(node)].run;
            if (run >= 0) return Ok(unsigned(run));
        }
    }
};

auto fax_run(FaxInput& input, bool black, bool first, unsigned remaining) -> ImageResult<unsigned> {
    const auto& tree    = black ? black_runs : white_runs;
    auto        initial = input.symbol(tree, first);
    if (initial.is_err()) return initial;
    auto symbol = initial.unwrap();
    if (symbol == end_of_line) {
        auto next = input.symbol(tree, false);
        if (next.is_err()) return next;
        symbol = next.unwrap();
    }

    unsigned total = 0;
    for (;;) {
        if (symbol > remaining - total) return Err(Error::InvalidBmp());
        total += symbol;
        if (symbol < 64) break;
        auto next = input.symbol(tree, false);
        if (next.is_err()) return next;
        symbol = next.unwrap();
    }
    if (total == 0 && ! first) return Err(Error::InvalidBmp());
    return Ok(total);
}

auto decode_huffman(const Bitmap&                                     bitmap,
                    Box<dyn<io::Read>, rstd::alloc::SharedAllocator>& input,
                    licolor::PixelViewMut output) -> ImageResult<empty> {
    FaxInput   codes(input);
    const auto width  = output.width.to_primitive();
    const auto height = output.height.to_primitive();
    for (unsigned file_y = 0; file_y < height; ++file_y) {
        auto row = output.row(u32(bitmap.top_down ? file_y : height - 1 - file_y));
        if (row.is_err()) return Err(pixel_error(row.unwrap_err()));
        auto     pixels = row.unwrap();
        unsigned x      = 0;
        bool     black = false, first = true;
        while (x < width) {
            auto run = fax_run(codes, black, first, width - x);
            if (run.is_err()) return Err(run.unwrap_err());
            const auto count = run.unwrap();
            const auto index = black ? 1u : 0u;
            if (count != 0 && index >= bitmap.color_count) return Err(Error::InvalidBmp());
            for (unsigned i = 0; i < count; ++i)
                store_color(pixels, usize(x + i) * usize(3), bitmap.colors[usize(index)]);
            x += count;
            black = ! black;
            first = false;
        }
    }
    return Ok(empty {});
}
} // namespace

auto decode_bmp_runs(const Bitmap&                                     bitmap,
                     Box<dyn<io::Read>, rstd::alloc::SharedAllocator>& input,
                     licolor::PixelViewMut                             output,
                     usize                                             max_working_bytes,
                     const SharedAllocator& working) -> ImageResult<empty> {
    switch (bitmap.encoding) {
    case BmpEncoding::Rle4:
    case BmpEncoding::Rle8: return decode_rle(bitmap, input, output);
    case BmpEncoding::Rle24: return decode_rle24(bitmap, input, output, max_working_bytes, working);
    case BmpEncoding::Huffman1d: return decode_huffman(bitmap, input, output);
    default: return Err(Error::InvalidBmp());
    }
}
} // namespace liimage
