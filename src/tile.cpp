module liimage;

using namespace rstd::prelude;

namespace liimage
{
namespace
{
struct TileSlot {
    u32                  x {}, y {};
    licolor::PixelBuffer pixels;
};

auto tile_count(u32 length, u32 step) noexcept -> usize {
    return usize(((length - u32(1)) / step).to_primitive()) + usize(1);
}

auto paste(licolor::PixelView input, Rect tile, Rect rect, licolor::PixelViewMut destination)
    -> ImageResult<empty> {
    const auto x      = rstd::cmp::max(tile.x, rect.x);
    const auto y      = rstd::cmp::max(tile.y, rect.y);
    const auto width  = rstd::min(tile.x + tile.width, rect.x + rect.width) - x;
    const auto height = rstd::min(tile.y + tile.height, rect.y + rect.height) - y;
    auto       source = input.subview(x - tile.x, y - tile.y, width, height);
    auto       target = destination.subview(x - rect.x, y - rect.y, width, height);
    if (source.is_err() || target.is_err()) return Err(Error::InvalidPixels());
    return copy_rows(source.unwrap(), target.unwrap());
}
} // namespace

struct TileCache::State {
    Region                                       input;
    ImageInfo                                    image;
    TileOptions                                  options;
    bool                                         windowed;
    u32                                          slot_width, slot_height;
    usize                                        slot_bytes, capacity;
    SharedAllocator                              working;
    ::alloc::vec::Vec<TileSlot, SharedAllocator> slots;
    u32                                          next_band {};

    State(Region          input,
          TileOptions     options,
          bool            windowed,
          u32             slot_width,
          u32             slot_height,
          usize           slot_bytes,
          usize           capacity,
          SharedAllocator working)
        : input(rstd::move(input)),
          image(this->input.info()),
          options(options),
          windowed(windowed),
          slot_width(slot_width),
          slot_height(slot_height),
          slot_bytes(slot_bytes),
          capacity(capacity),
          working(rstd::move(working)),
          slots(this->working.clone()) {}

    auto first_available_row() const noexcept -> u32 {
        if (! windowed) return u32();
        const auto retained =
            u32(rstd::min(usize(next_band.to_primitive()), capacity).to_primitive());
        return (next_band - retained) * slot_height;
    }

    auto extent(u32 x, u32 y) const noexcept -> Rect {
        return {
            x, y, rstd::min(slot_width, image.width - x), rstd::min(slot_height, image.height - y)
        };
    }

    auto allocate_slot() -> ImageResult<empty> {
        if (slots.capacity() == usize()) {
            auto reserved = slots.try_reserve_exact(capacity);
            if (reserved.is_err()) {
                if (reserved.unwrap_err() ==
                    ::alloc::collections::TryReserveError::CapacityOverflow)
                    return Err(Error::LimitExceeded());
                return Err(Error::Allocation());
            }
        }
        auto pixels = raster(slot_width, slot_height, image.pixel_format, slot_bytes, working);
        if (pixels.is_err()) return Err(pixels.unwrap_err());
        slots.push(TileSlot { u32(), u32(), pixels.unwrap() });
        return Ok(empty {});
    }

    auto fill(usize index, Rect rect) -> ImageResult<empty> {
        auto& slot = slots[index];
        auto  view = slot.pixels.view_mut().subview(u32(), u32(), rect.width, rect.height);
        if (view.is_err()) return Err(Error::InvalidPixels());
        auto result = input.prepare_to(rect, view.unwrap());
        if (result.is_err()) return result;
        slot.x = rect.x;
        slot.y = rect.y;
        return Ok(empty {});
    }

    auto fetch_tile(Rect rect) -> ImageResult<licolor::PixelView> {
        for (usize i {}; i < slots.len(); ++i) {
            const auto& tile = slots.as_slice()[i];
            if (tile.x == rect.x && tile.y == rect.y) {
                if (i + usize(1) < slots.len()) slots.push(slots.remove(i));
                return Ok(slots.as_slice()[slots.len() - usize(1)].pixels.view());
            }
        }

        if (slots.len() < capacity) {
            auto allocated = allocate_slot();
            if (allocated.is_err()) return Err(allocated.unwrap_err());
        } else {
            slots.push(slots.remove(usize()));
        }
        const auto index  = slots.len() - usize(1);
        auto       filled = fill(index, rect);
        if (filled.is_err()) return Err(filled.unwrap_err());
        return Ok(slots.as_slice()[index].pixels.view());
    }

    auto fetch_band(u32 y) -> ImageResult<licolor::PixelView> {
        const auto band = y / slot_height;
        while (next_band <= band) {
            if (slots.len() < capacity) {
                auto allocated = allocate_slot();
                if (allocated.is_err()) return Err(allocated.unwrap_err());
            }
            const auto index  = usize(next_band.to_primitive()) % capacity;
            auto       filled = fill(index, extent(u32(), next_band * slot_height));
            if (filled.is_err()) return Err(filled.unwrap_err());
            ++next_band;
        }
        return Ok(slots.as_slice()[usize(band.to_primitive()) % capacity].pixels.view());
    }

    auto read(Rect rect, licolor::PixelViewMut destination) -> ImageResult<empty> {
        if (rect.y < first_available_row()) return Err(Error::UnsupportedAccess());
        for (u32 y = rect.y - rect.y % slot_height; y < rect.y + rect.height;) {
            const auto height = rstd::min(slot_height, image.height - y);
            for (u32 x = rect.x - rect.x % slot_width; x < rect.x + rect.width;) {
                const auto tile   = extent(x, y);
                auto       pixels = windowed ? fetch_band(y) : fetch_tile(tile);
                if (pixels.is_err()) return Err(pixels.unwrap_err());
                auto copied = paste(pixels.unwrap(), tile, rect, destination);
                if (copied.is_err()) return copied;
                x += tile.width;
            }
            y += height;
        }
        return Ok(empty {});
    }
};

TileCache::TileCache(Box<State, SharedAllocator> state) noexcept: state_(rstd::move(state)) {
}
TileCache::TileCache(TileCache&& other) noexcept                    = default;
auto TileCache::operator=(TileCache&& other) noexcept -> TileCache& = default;
TileCache::~TileCache()                                             = default;

auto TileCache::make(Region                 input,
                     TileOptions            options,
                     usize                  max_working_bytes,
                     const SharedAllocator& working) -> ImageResult<TileCache> {
    const auto info     = input.info();
    const auto windowed = info.access == Access::ForwardRows || info.access == Access::Windowed;
    const auto width    = windowed ? info.width : rstd::min(options.width, info.width);
    const auto height   = rstd::min(options.height, info.height);
    const auto stride =
        usize(width.to_primitive()).checked_mul(licolor::pixel_bytes(info.pixel_format));
    if (stride.is_none()) return Err(Error::LimitExceeded());
    auto pixels = stride->checked_mul(usize(height.to_primitive()));
    if (pixels.is_none()) return Err(Error::LimitExceeded());
    auto slot = pixels->checked_add(usize(sizeof(TileSlot)));
    if (slot.is_none() || *slot > max_working_bytes) return Err(Error::LimitExceeded());

    const auto grid = tile_count(info.width, width).saturating_mul(tile_count(info.height, height));
    const auto capacity =
        rstd::min(rstd::min(grid, windowed ? options.max_bands : options.max_tiles),
                  max_working_bytes / *slot);
    auto state = Box<State, SharedAllocator>::try_make_in(working.clone(),
                                                          rstd::move(input),
                                                          options,
                                                          windowed,
                                                          width,
                                                          height,
                                                          *pixels,
                                                          capacity,
                                                          working.clone());
    if (state.is_err()) return Err(Error::Allocation());
    return Ok(TileCache(state.unwrap()));
}

auto TileCache::make_line_window(Region                 input,
                                 usize                  max_working_bytes,
                                 const SharedAllocator& working) -> ImageResult<TileCache> {
    const auto info = input.info();
    const auto stride =
        usize(info.width.to_primitive()).checked_mul(licolor::pixel_bytes(info.pixel_format));
    const auto metadata = usize(sizeof(TileSlot));
    if (stride.is_none() || *stride == usize() || max_working_bytes <= metadata)
        return Err(Error::LimitExceeded());
    const auto rows = (max_working_bytes - metadata) / *stride;
    if (rows == usize()) return Err(Error::LimitExceeded());
    TileOptions options;
    options.height = u32(rstd::min(rows, usize(8)).to_primitive());
    return make(rstd::move(input), options, max_working_bytes, working);
}

auto TileCache::options() const noexcept -> TileOptions {
    return state_->options;
}

auto TileCache::access() const noexcept -> Access {
    return state_->windowed ? Access::Windowed : state_->input.info().access;
}

auto TileCache::first_available_row() const noexcept -> u32 {
    return state_->first_available_row();
}

auto TileCache::buffer_bytes() const noexcept -> usize {
    return state_->slots.capacity() * usize(sizeof(TileSlot)) +
           state_->slots.len() * state_->slot_bytes;
}

auto TileCache::resize_bytes() const noexcept -> usize {
    return state_->input.resize_buffer_bytes();
}

auto TileCache::read(Rect rect, licolor::PixelViewMut destination) -> ImageResult<empty> {
    return state_->read(rect, destination);
}

auto TileCache::finish() -> ImageResult<empty> {
    return state_->input.finish();
}
} // namespace liimage
