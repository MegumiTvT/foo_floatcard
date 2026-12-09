#include "stdafx.h"
#include "cover.h"
#include "fc_log.h"
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;
#include <wincodec.h>
#include <shlwapi.h>

#pragma comment(lib, "windowscodecs.lib")

namespace fc {
namespace {

struct hsl { float h, s, l; };

hsl rgb_to_hsl(float r, float g, float b) {
    const float mx = (std::max)(r, (std::max)(g, b));
    const float mn = (std::min)(r, (std::min)(g, b));
    const float l = (mx + mn) * 0.5f;
    float h = 0.0f, s = 0.0f;
    const float d = mx - mn;
    if (d > 1e-5f) {
        s = l > 0.5f ? d / (2.0f - mx - mn) : d / (mx + mn);
        if (mx == r) h = (g - b) / d + (g < b ? 6.0f : 0.0f);
        else if (mx == g) h = (b - r) / d + 2.0f;
        else h = (r - g) / d + 4.0f;
        h /= 6.0f;
    }
    return {h, s, l};
}

void hsl_to_rgb(float h, float s, float l, float& r, float& g, float& b) {
    if (s <= 0.0f) { r = g = b = l; return; }
    const float q = l < 0.5f ? l * (1.0f + s) : l + s - l * s;
    const float p = 2.0f * l - q;
    auto hue = [&](float t) {
        if (t < 0.0f) t += 1.0f;
        if (t > 1.0f) t -= 1.0f;
        if (t < 1.0f / 6.0f) return p + (q - p) * 6.0f * t;
        if (t < 0.5f) return q;
        if (t < 2.0f / 3.0f) return p + (q - p) * (2.0f / 3.0f - t) * 6.0f;
        return p;
    };
    r = hue(h + 1.0f / 3.0f);
    g = hue(h);
    b = hue(h - 1.0f / 3.0f);
}

} // namespace

bool decode_cover_bgra(const std::vector<uint8_t>& bytes, std::vector<uint8_t>& out_bgra,
    UINT& out_w, UINT& out_h, UINT max_edge) {
    out_bgra.clear();
    out_w = out_h = 0;
    if (bytes.empty()) return false;

    ComPtr<IWICImagingFactory> factory;
    if (FAILED(::CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&factory)))) {
        logf("[cover] WIC factory failed");
        return false;
    }

    ComPtr<IStream> stream;
    stream.Attach(::SHCreateMemStream(bytes.data(), (UINT)bytes.size()));
    if (!stream) {
        logf("[cover] mem stream failed");
        return false;
    }

    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand,
            &decoder))) {
        logf("[cover] decoder failed (%u bytes)", (unsigned)bytes.size());
        return false;
    }

    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame))) {
        logf("[cover] frame failed");
        return false;
    }

    UINT w = 0, h = 0;
    if (FAILED(frame->GetSize(&w, &h)) || w == 0 || h == 0) return false;

    UINT tw = w, th = h;
    if (w > max_edge || h > max_edge) {
        const float scale = (float)max_edge / (float)(w > h ? w : h);
        tw = (UINT)(w * scale + 0.5f);
        th = (UINT)(h * scale + 0.5f);
        if (tw == 0) tw = 1;
        if (th == 0) th = 1;
    }

    ComPtr<IWICBitmapSource> source = frame;
    if (tw != w || th != h) {
        ComPtr<IWICBitmapScaler> scaler;
        if (SUCCEEDED(factory->CreateBitmapScaler(&scaler)) &&
            SUCCEEDED(scaler->Initialize(frame.Get(), tw, th, WICBitmapInterpolationModeFant))) {
            source = scaler;
        }
    }

    ComPtr<IWICFormatConverter> converter;
    if (FAILED(factory->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(source.Get(), GUID_WICPixelFormat32bppPBGRA,
            WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        logf("[cover] converter failed");
        return false;
    }

    const UINT stride = tw * 4;
    out_bgra.resize((size_t)stride * th);
    if (FAILED(converter->CopyPixels(nullptr, stride, (UINT)out_bgra.size(), out_bgra.data()))) {
        logf("[cover] CopyPixels failed");
        out_bgra.clear();
        return false;
    }
    out_w = tw;
    out_h = th;
    return true;
}

D2D1_COLOR_F palette_vibrant(const uint8_t* bgra, UINT w, UINT h) {
    const D2D1_COLOR_F fallback = {0.42f, 0.55f, 0.72f, 1.0f};
    if (!bgra || w == 0 || h == 0) return fallback;

    // 24 hue buckets; each keeps the running sum of vivid pixels.
    struct bucket { float sr, sg, sb, weight; };
    bucket buckets[24] = {};
    const UINT step_x = (w > 64) ? w / 64 : 1;
    const UINT step_y = (h > 64) ? h / 64 : 1;

    for (UINT y = 0; y < h; y += step_y) {
        const uint8_t* row = bgra + (size_t)y * w * 4;
        for (UINT x = 0; x < w; x += step_x) {
            const uint8_t* px = row + (size_t)x * 4;
            const float a = px[3] / 255.0f;
            if (a < 0.35f) continue;
            const float inv = a > 0.001f ? 1.0f / a : 0.0f;   // un-premultiply
            const float r = px[2] / 255.0f * inv;
            const float g = px[1] / 255.0f * inv;
            const float b = px[0] / 255.0f * inv;
            const hsl c = rgb_to_hsl((std::min)(r, 1.0f), (std::min)(g, 1.0f), (std::min)(b, 1.0f));
            // Vivid means saturated and neither black nor white.
            const float mid_band = 1.0f - std::fabs(c.l - 0.5f) * 2.0f;   // 0 at extremes
            const float score = c.s * c.s * (0.25f + mid_band) * a;
            if (score <= 0.02f) continue;
            const int idx = (int)(c.h * 24.0f) % 24;
            buckets[idx].sr += r * score;
            buckets[idx].sg += g * score;
            buckets[idx].sb += b * score;
            buckets[idx].weight += score;
        }
    }

    int best = -1;
    float best_weight = 0.0f;
    for (int i = 0; i < 24; ++i) {
        if (buckets[i].weight > best_weight) {
            best_weight = buckets[i].weight;
            best = i;
        }
    }
    if (best < 0 || best_weight <= 1e-4f) return fallback;

    const float r = buckets[best].sr / best_weight;
    const float g = buckets[best].sg / best_weight;
    const float b = buckets[best].sb / best_weight;
    hsl c = rgb_to_hsl(r, g, b);
    // Push the result towards a pleasant, readable accent.
    c.s = (std::min)(0.85f, (std::max)(0.45f, c.s * 1.15f));
    c.l = (std::min)(0.72f, (std::max)(0.48f, c.l));
    float rr, gg, bb;
    hsl_to_rgb(c.h, c.s, c.l, rr, gg, bb);
    return D2D1::ColorF(rr, gg, bb, 1.0f);
}

} // namespace fc