namespace liimage
{
auto make_resize(Region input, u32 width, u32 height, Limits limits, const SharedAllocator& working)
    -> ImageResult<Producer>;
#if LITO_FEAT_PNG
auto resize_passes(lipng::StreamDecoder decoder, ImageInfo output, Limits limits,
                   const SharedAllocator& working, const SharedAllocator& pixels)
    -> ImageResult<licolor::PixelBuffer>;
#endif
} // namespace liimage
