namespace liimage
{
auto make_resize(Region input, u32 width, u32 height, Limits limits, const SharedAllocator& working)
    -> ImageResult<Producer>;
} // namespace liimage
