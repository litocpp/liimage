module;
#include <rstd/macro.hpp>
module liimage;
import liimage.ffi.libjxl;

using namespace rstd::prelude;
using namespace rstd::literals;
using rstd::alloc::Layout;
using rstd::alloc::SharedAllocator;

namespace liimage
{
namespace
{
using licolor::PixelFormat;
using limediameta::PacketKind;

struct CodecMemory {
    SharedAllocator allocator;
    usize           remaining;
    bool            limited {}, failed {};

    // libjxl frees by address, whereas SharedAllocator also needs the original layout.
    struct alignas(16) Header {
        rstd::size_t size;
    };

    static auto allocate(void* opaque, rstd::size_t bytes) noexcept -> void* {
        [[unsafe]] {
            auto&      memory = *static_cast<CodecMemory*>(opaque);
            const auto total  = usize(bytes).checked_add(usize(sizeof(Header)));
            if (! total || *total > memory.remaining) {
                memory.limited = true;
                return nullptr;
            }
            const auto layout = Layout::from_size_align(*total, usize(alignof(Header)));
            if (! layout) {
                memory.limited = true;
                return nullptr;
            }
            auto result = memory.allocator.allocate(*layout);
            if (result.is_err()) {
                memory.failed = true;
                return nullptr;
            }
            memory.remaining -= *total;
            auto* header = static_cast<Header*>(result->pointer);
            header->size = total->to_primitive();
            return header + 1;
        }
    }

    static void release(void* opaque, void* address) noexcept {
        if (! address) return;
        [[unsafe]] {
            auto&      memory = *static_cast<CodecMemory*>(opaque);
            auto*      header = static_cast<Header*>(address) - 1;
            const auto size   = usize(header->size);
            memory.remaining += size;
            memory.allocator.deallocate(
                header, Layout::from_size_align(size, usize(alignof(Header))).unwrap());
        }
    }

    auto manager() -> JxlMemoryManager { return { this, allocate, release }; }
    auto error() const -> Error {
        if (limited) return Error::LimitExceeded();
        if (failed) return Error::Allocation();
        return Error::Jxl();
    }
};

auto pixel_format(PixelFormat format) -> JxlPixelFormat {
    const auto layout = licolor::pixel_layout(format);
    return { static_cast<unsigned>(layout.channels.to_primitive()),
             layout.bytes_per_sample == 2_usize ? JXL_TYPE_UINT16 : JXL_TYPE_UINT8,
             JXL_BIG_ENDIAN,
             0 };
}

auto output_format(const JxlBasicInfo& info) -> PixelFormat {
    const bool wide = info.bits_per_sample > 8 || info.exponent_bits_per_sample ||
                      info.alpha_bits > 8 || info.alpha_exponent_bits;
    if (info.num_color_channels == 1) {
        if (wide) return info.alpha_bits ? PixelFormat::GrayAlpha16 : PixelFormat::Gray16;
        return info.alpha_bits ? PixelFormat::GrayAlpha8 : PixelFormat::Gray8;
    }
    if (wide) return info.alpha_bits ? PixelFormat::Rgba16 : PixelFormat::Rgb16;
    return info.alpha_bits ? PixelFormat::Rgba8 : PixelFormat::Rgb8;
}

auto delay_ms(const JxlBasicInfo& info, const JxlFrameHeader& frame) -> ImageResult<u32> {
    if (! info.have_animation) return Ok(u32());
    const auto& clock = info.animation;
    if (! clock.tps_numerator || ! clock.tps_denominator) return Err(Error::Jxl());
    const auto ticks = rstd::uint64_t(frame.duration) * clock.tps_denominator;
    const auto rate  = clock.tps_numerator;
    if (ticks / rate > 0xffffffffu / 1000) return Err(Error::LimitExceeded());
    const auto ms = ticks / rate * 1000 + (ticks % rate * 1000 + rate / 2) / rate;
    if (ms > 0xffffffffu) return Err(Error::LimitExceeded());
    return Ok(u32(static_cast<unsigned>(ms)));
}

auto packet_kind(const JxlBoxType& type) -> Option<PacketKind> {
    [[unsafe]] {
        auto name = slice<u8>::from_raw_parts(reinterpret_cast<const rstd::byte*>(type),
                                              usize(sizeof(type)));
        if (name == "Exif"_bytes) return Some(PacketKind::Exif);
        if (name == "xml "_bytes) return Some(PacketKind::Xmp);
        if (name == "jhgm"_bytes) return Some(PacketKind::GainMap);
    }
    return None();
}

auto metadata_payload(PacketKind kind, slice<u8> bytes) -> ImageResult<slice<u8>> {
    if (kind == PacketKind::Exif) {
        if (bytes.len() < 4_usize) return Err(Error::Jxl());
        const auto offset =
            u32::from_be_bytes({ bytes[0_usize], bytes[1_usize], bytes[2_usize], bytes[3_usize] })
                .as_cast<usize>();
        if (offset > bytes.len() - 4_usize) return Err(Error::Jxl());
        return Ok(bytes.subslice(4_usize + offset, bytes.len() - 4_usize - offset));
    }
    if (kind == PacketKind::GainMap) {
        if (bytes.len() < 8_usize || bytes[0_usize] != u8()) return Err(Error::Jxl());
        const auto length = u16::from_be_bytes({ bytes[1_usize], bytes[2_usize] }).as_cast<usize>();
        if (length > bytes.len() - 8_usize) return Err(Error::Jxl());
        const auto color = bytes[3_usize + length].as_cast<usize>();
        const auto icc   = 4_usize + length + color;
        if (icc > bytes.len() - 4_usize) return Err(Error::Jxl());
        const auto size =
            u32::from_be_bytes(
                { bytes[icc], bytes[icc + 1_usize], bytes[icc + 2_usize], bytes[icc + 3_usize] })
                .as_cast<usize>();
        if (size > bytes.len() - icc - 4_usize) return Err(Error::Jxl());
        const auto stream = icc + 4_usize + size;
        if (! JxlStream::matches_signature(bytes.subslice(stream, bytes.len() - stream)))
            return Err(Error::Jxl());
        return Ok(bytes.subslice(3_usize, length));
    }
    return Ok(bytes);
}
} // namespace

struct LibJxlState {
    BufferedSource               input;
    Limits                       limits;
    CodecMemory                  memory;
    JxlDecoder*                  decoder {};
    JxlBasicInfo                 basic {};
    ImageInfo                    info {};
    array<u8, 4096>              buffer {};
    usize                        buffered {}, read_bytes {};
    bool                         closed {}, done {};
    Option<PacketKind>           packet;
    limediameta::Bytes           box;
    Option<licolor::PixelBuffer> frame;

    LibJxlState(BufferedSource reader, Limits bounds, SharedAllocator working)
        : input(rstd::move(reader)),
          limits(rstd::move(bounds)),
          memory { working.clone(), limits.max_working_bytes },
          box(rstd::move(working)) {}
    ~LibJxlState() {
        if (decoder) JxlDecoderDestroy(decoder);
    }

    auto refill() -> ImageResult<empty> {
        if (closed) return Err(Error::Jxl());
        const auto keep = usize(JxlDecoderReleaseInput(decoder));
        if (keep > buffered || keep == buffer.len()) return Err(Error::Jxl());
        for (usize i {}; i < keep; ++i) buffer[i] = buffer[buffered - keep + i];
        const auto room  = limits.max_input_bytes - read_bytes;
        const auto count = rstd::min(buffer.len() - keep, room.saturating_add(usize(1)));
        for (;;) {
            auto read =
                rstd::as<rstd::io::Read>(input).read(buffer.as_mut_slice().subslice(keep, count));
            if (read.is_err()) {
                auto error = read.unwrap_err();
                if (error.kind() == rstd::io::ErrorKind { rstd::io::ErrorKind::Interrupted })
                    continue;
                return Err(Error::Io(rstd::move(error)));
            }
            if (*read > count) return Err(Error::Jxl());
            if (*read > room) return Err(Error::LimitExceeded());
            read_bytes += *read;
            buffered = keep + *read;
            [[unsafe]] {
                if (JxlDecoderSetInput(
                        decoder,
                        reinterpret_cast<const rstd::uint8_t*>(buffer.as_slice().as_raw_ptr()),
                        buffered.to_primitive()) != JXL_DEC_SUCCESS)
                    return Err(memory.error());
            }
            if (*read == usize()) {
                JxlDecoderCloseInput(decoder);
                closed = true;
            }
            return Ok(empty {});
        }
    }

    auto extend_box() -> ImageResult<empty> {
        const auto offset = box.len();
        auto       count  = rstd::min(rstd::cmp::max(offset, 1024_usize), memory.remaining);
        if (*packet == PacketKind::Xmp) {
            count = rstd::min(count, limits.metadata.max_packet_bytes() - offset);
        }
        if (count == usize()) return Err(Error::LimitExceeded());
        if (box.try_reserve_exact(count).is_err()) return Err(Error::Allocation());
        memory.remaining -= count;
        box.resize_with(offset + count, [] {
            return u8();
        });
        [[unsafe]] {
            if (JxlDecoderSetBoxBuffer(
                    decoder,
                    reinterpret_cast<rstd::uint8_t*>(box.as_mut_slice().as_raw_ptr()) +
                        offset.to_primitive(),
                    count.to_primitive()) != JXL_DEC_SUCCESS)
                return Err(memory.error());
        }
        return Ok(empty {});
    }

    auto finish_box() -> ImageResult<empty> {
        if (! packet) return Ok(empty {});
        const auto unused = usize(JxlDecoderReleaseBoxBuffer(decoder));
        if (unused > box.len()) return Err(Error::Jxl());
        const auto kind = packet.take().unwrap();
        auto       data =
            rstd_try(metadata_payload(kind, box.as_slice().subslice(usize(), box.len() - unused)));
        auto stored = limits.metadata.store(kind, data);
        memory.remaining += box.len();
        box = limediameta::Bytes(memory.allocator.clone());
        if (stored.is_ok()) return Ok(empty {});
        if (stored.unwrap_err() == limediameta::Error::LimitExceeded)
            return Err(Error::LimitExceeded());
        return Err(Error::Allocation());
    }

    auto event() -> ImageResult<JxlDecoderStatus> {
        for (;;) {
            const auto status = JxlDecoderProcessInput(decoder);
            if (status == JXL_DEC_NEED_MORE_INPUT) {
                rstd_try(refill());
            } else if (status == JXL_DEC_BOX) {
                rstd_try(finish_box());
                JxlBoxType type {};
                if (JxlDecoderGetBoxType(decoder, type, true) != JXL_DEC_SUCCESS)
                    return Err(memory.error());
                auto kind = packet_kind(type);
                if (kind && limits.metadata.wants(*kind)) {
                    packet = kind;
                    rstd_try(extend_box());
                }
            } else if (status == JXL_DEC_BOX_NEED_MORE_OUTPUT) {
                if (! packet || JxlDecoderReleaseBoxBuffer(decoder)) return Err(Error::Jxl());
                rstd_try(extend_box());
            } else if (status == JXL_DEC_BOX_COMPLETE) {
                rstd_try(finish_box());
            } else {
                if (status == JXL_DEC_SUCCESS) rstd_try(finish_box());
                return Ok(status);
            }
        }
    }

    auto open() -> ImageResult<empty> {
        auto manager = memory.manager();
        decoder      = JxlDecoderCreate(&manager);
        if (! decoder) return Err(memory.error());
        int events =
            JXL_DEC_BASIC_INFO | JXL_DEC_COLOR_ENCODING | JXL_DEC_FRAME | JXL_DEC_FULL_IMAGE;
        if (limits.metadata.wants(PacketKind::Exif) || limits.metadata.wants(PacketKind::Xmp) ||
            limits.metadata.wants(PacketKind::GainMap)) {
            events |= JXL_DEC_BOX | JXL_DEC_BOX_COMPLETE;
            if (JxlDecoderSetDecompressBoxes(decoder, true) != JXL_DEC_SUCCESS)
                return Err(memory.error());
        }
        if (JxlDecoderSubscribeEvents(decoder, events) != JXL_DEC_SUCCESS ||
            JxlDecoderSetUnpremultiplyAlpha(decoder, true) != JXL_DEC_SUCCESS)
            return Err(memory.error());
        if (rstd_try(event()) != JXL_DEC_BASIC_INFO ||
            JxlDecoderGetBasicInfo(decoder, &basic) != JXL_DEC_SUCCESS)
            return Err(memory.error());
        if (basic.uses_original_profile) {
            for (unsigned i = 0; i < basic.num_extra_channels; ++i) {
                JxlExtraChannelInfo channel {};
                if (JxlDecoderGetExtraChannelInfo(decoder, i, &channel) != JXL_DEC_SUCCESS)
                    return Err(memory.error());
                // The interleaved RGB output does not include a separate CMYK black plane.
                if (channel.type == JXL_CHANNEL_BLACK) return Err(Error::UnsupportedPixels());
            }
        }
        info            = { u32(basic.xsize),
                            u32(basic.ysize),
                            output_format(basic),
                            Format::Jxl,
                            Access::Materialize };
        const auto size = raster_bytes(info.width, info.height, info.pixel_format);
        if (! size || *size > limits.max_raster_bytes) return Err(Error::LimitExceeded());
        if (rstd_try(event()) != JXL_DEC_COLOR_ENCODING) return Err(memory.error());
        JxlColorEncoding color {};
        info.metadata.animated = basic.have_animation;
        info.metadata.has_icc_profile =
            JxlDecoderGetColorAsEncodedProfile(
                decoder, JXL_COLOR_PROFILE_TARGET_ORIGINAL, &color) != JXL_DEC_SUCCESS;
        if (JxlDecoderGetColorAsEncodedProfile(decoder, JXL_COLOR_PROFILE_TARGET_DATA, &color) ==
            JXL_DEC_SUCCESS) {
            info.metadata.srgb =
                color.transfer_function == JXL_TRANSFER_FUNCTION_SRGB &&
                color.white_point == JXL_WHITE_POINT_D65 &&
                (basic.num_color_channels == 1 || color.primaries == JXL_PRIMARIES_SRGB);
            info.metadata.has_gamma_or_chromaticities = ! info.metadata.srgb;
        }
        return Ok(empty {});
    }

    auto next(SharedAllocator pixels) -> ImageResult<Option<LibJxlFrame>> {
        if (done) return Ok(Option<LibJxlFrame> {});
        JxlFrameHeader header {};
        if (rstd_try(event()) != JXL_DEC_FRAME ||
            JxlDecoderGetFrameHeader(decoder, &header) != JXL_DEC_SUCCESS ||
            rstd_try(event()) != JXL_DEC_NEED_IMAGE_OUT_BUFFER)
            return Err(memory.error());
        frame             = Some(rstd_try(
            raster(info.width, info.height, info.pixel_format, limits.max_raster_bytes, pixels)));
        const auto format = pixel_format(info.pixel_format);
        auto       bytes  = frame->bytes_mut();
        [[unsafe]] {
            if (JxlDecoderSetImageOutBuffer(
                    decoder, &format, bytes.as_raw_ptr(), bytes.len().to_primitive()) !=
                JXL_DEC_SUCCESS)
                return Err(memory.error());
        }
        if (rstd_try(event()) != JXL_DEC_FULL_IMAGE) return Err(memory.error());
        if (header.is_last) {
            if (rstd_try(event()) != JXL_DEC_SUCCESS) return Err(memory.error());
            done = true;
        }
        return Ok(Some(LibJxlFrame { frame.take().unwrap(), rstd_try(delay_ms(basic, header)) }));
    }
};

JxlStream::JxlStream(Storage state): state_(rstd::move(state)) {
}
JxlStream::JxlStream(JxlStream&&) noexcept                    = default;
auto JxlStream::operator=(JxlStream&&) noexcept -> JxlStream& = default;
JxlStream::~JxlStream()                                       = default;

auto JxlStream::matches_signature(slice<u8> prefix) noexcept -> bool {
    [[unsafe]] {
        const auto signature =
            JxlSignatureCheck(reinterpret_cast<const rstd::uint8_t*>(prefix.as_raw_ptr()),
                              prefix.len().to_primitive());
        return signature == JXL_SIG_CONTAINER || signature == JXL_SIG_CODESTREAM;
    }
}

auto JxlStream::open(BufferedSource input, Limits limits, SharedAllocator working)
    -> ImageResult<JxlStream> {
    auto made = Storage::try_make_in(
        working.clone(), rstd::move(input), rstd::move(limits), working.clone());
    if (made.is_err()) return Err(Error::Allocation());
    auto state = made.unwrap();
    rstd_try(state->open());
    return Ok(JxlStream(rstd::move(state)));
}

auto JxlStream::info() const noexcept -> ImageInfo {
    return state_->info;
}
auto JxlStream::loop_count() const noexcept -> u32 {
    return state_->basic.have_animation ? u32(state_->basic.animation.num_loops) : 1_u32;
}
auto JxlStream::decode(SharedAllocator pixels) && -> ImageResult<LibJxlFrame> {
    auto frame = rstd_try(next_frame(rstd::move(pixels)));
    if (! frame) return Err(Error::Jxl());
    return Ok(frame.unwrap());
}
auto JxlStream::next_frame(SharedAllocator pixels) -> ImageResult<Option<LibJxlFrame>> {
    return state_->next(rstd::move(pixels));
}

auto encode_libjxl(licolor::PixelView            pixels,
                   mut_ref<dyn<rstd::io::Write>> sink,
                   usize                         max_output_bytes,
                   usize                         max_working_bytes,
                   SharedAllocator               working) -> ImageResult<empty> {
    CodecMemory memory { rstd::move(working), max_working_bytes };
    auto        manager = memory.manager();
    struct Owner {
        JxlEncoder* encoder;
        ~Owner() {
            if (encoder) JxlEncoderDestroy(encoder);
        }
    } owner { JxlEncoderCreate(&manager) };
    auto* encoder = owner.encoder;
    if (! encoder) return Err(memory.error());
    const auto   layout = licolor::pixel_layout(pixels.format);
    const auto   format = pixel_format(pixels.format);
    JxlBasicInfo info {};
    JxlEncoderInitBasicInfo(&info);
    info.xsize                 = pixels.width.to_primitive();
    info.ysize                 = pixels.height.to_primitive();
    info.bits_per_sample       = layout.bytes_per_sample == 2_usize ? 16 : 8;
    info.num_color_channels    = format.num_channels - unsigned(layout.has_alpha);
    info.num_extra_channels    = unsigned(layout.has_alpha);
    info.alpha_bits            = layout.has_alpha ? info.bits_per_sample : 0;
    info.uses_original_profile = true;
    JxlColorEncoding color {};
    JxlColorEncodingSetToSRGB(&color, info.num_color_channels == 1);
    if (JxlEncoderSetBasicInfo(encoder, &info) != JXL_ENC_SUCCESS ||
        JxlEncoderSetColorEncoding(encoder, &color) != JXL_ENC_SUCCESS)
        return Err(memory.error());
    auto* settings = JxlEncoderFrameSettingsCreate(encoder, nullptr);
    if (! settings || JxlEncoderSetFrameLossless(settings, true) != JXL_ENC_SUCCESS)
        return Err(memory.error());
    [[unsafe]] {
        if (JxlEncoderAddImageFrame(
                settings, &format, pixels.bytes.as_raw_ptr(), pixels.bytes.len().to_primitive()) !=
            JXL_ENC_SUCCESS)
            return Err(memory.error());
    }
    JxlEncoderCloseInput(encoder);
    array<u8, 4096> buffer {};
    for (;;) {
        auto           available = buffer.len().to_primitive();
        rstd::uint8_t* next;
        [[unsafe]] { next = reinterpret_cast<rstd::uint8_t*>(buffer.as_mut_slice().as_raw_ptr()); }
        const auto status = JxlEncoderProcessOutput(encoder, &next, &available);
        if (status != JXL_ENC_SUCCESS && status != JXL_ENC_NEED_MORE_OUTPUT)
            return Err(memory.error());
        const auto count = buffer.len() - usize(available);
        if (count > max_output_bytes) return Err(Error::LimitExceeded());
        max_output_bytes -= count;
        auto written = rstd::io::write_all(*sink, buffer.as_slice().subslice(usize(), count));
        if (written.is_err()) return Err(Error::Io(written.unwrap_err()));
        if (status == JXL_ENC_SUCCESS) return Ok(empty {});
        if (count == usize()) return Err(Error::InvalidState());
    }
}
} // namespace liimage
