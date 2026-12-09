#pragma once
#include "stdafx.h"
#include <d2d1_1.h>

namespace fc {

// Decodes JPEG/PNG/... bytes into premultiplied BGRA, downscaled so the longest
// edge is at most max_edge pixels. Returns false when the data is not an image.
bool decode_cover_bgra(const std::vector<uint8_t>& bytes, std::vector<uint8_t>& out_bgra,
    UINT& out_w, UINT& out_h, UINT max_edge = 512);

// Picks the most vivid looking colour of an image (premultiplied BGRA input).
// Falls back to a neutral blue-grey when the image has no usable colour.
D2D1_COLOR_F palette_vibrant(const uint8_t* bgra, UINT w, UINT h);

} // namespace fc