#include "stdafx.h"
#include "render.h"
#include "fc_log.h"

#include <wrl/client.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dcomp.h>
#include <dwmapi.h>
#include <d2d1_1.h>
#include <d2d1_1helper.h>
#include <dwrite.h>

using Microsoft::WRL::ComPtr;

namespace fc {

namespace {

enum AccentState : int {
    ACCENT_DISABLED = 0,
    ACCENT_ENABLE_GRADIENT = 1,
    ACCENT_ENABLE_TRANSPARENTGRADIENT = 2,
    ACCENT_ENABLE_BLURBEHIND = 3,
    ACCENT_ENABLE_ACRYLICBLURBEHIND = 4,
    ACCENT_ENABLE_HOSTBACKDROP = 5,
};

enum WindowCompositionAttribute : int { WCA_ACCENT_POLICY = 19 };

struct ACCENT_POLICY_T {
    int AccentState;
    int AccentFlags;
    DWORD GradientColor;
    DWORD AnimationId;
};

struct WCA_DATA_T {
    WindowCompositionAttribute Attrib;
    PVOID pvData;
    SIZE_T cbData;
};

using PSetWindowCompositionAttribute = BOOL(WINAPI*)(HWND, WCA_DATA_T*);

PSetWindowCompositionAttribute g_setWca = nullptr;
bool g_setWcaQueried = false;

inline D2D1_COLOR_F rgb(float r, float g, float b) { return D2D1::ColorF(r, g, b, 1.0f); }
inline D2D1_COLOR_F rgba(float r, float g, float b, float a) { return D2D1::ColorF(r, g, b, a); }
inline D2D1_COLOR_F with_alpha(D2D1_COLOR_F c, float a) { c.a = a; return c; }
inline D2D1_COLOR_F mixc(D2D1_COLOR_F a, D2D1_COLOR_F b, float t) {
    return D2D1::ColorF(a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t,
        a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t);
}
inline D2D1_COLOR_F scale_rgb(D2D1_COLOR_F c, float k) {
    return D2D1::ColorF(c.r * k, c.g * k, c.b * k, c.a);
}
inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline float maxf(float a, float b) { return a > b ? a : b; }

const wchar_t* kFontFamily = L"Microsoft YaHei UI";
const wchar_t* kFallbackFamily = L"Segoe UI";

} // namespace

// ---------------------------------------------------------------------------

struct Renderer::Impl {
    ComPtr<ID3D11Device> d3d;
    ComPtr<IDXGISwapChain1> swap;
    ComPtr<IDCompositionDevice> dcomp;
    ComPtr<IDCompositionTarget> dcompTarget;
    ComPtr<IDCompositionVisual> visual;

    ComPtr<ID2D1Factory1> factory;
    ComPtr<ID2D1Device> device;
    ComPtr<ID2D1DeviceContext> ctx;
    ComPtr<ID2D1Bitmap1> swapBitmap;
    ComPtr<ID2D1Bitmap1> content;
    ComPtr<ID2D1Layer> layer;
    ComPtr<ID2D1Layer> layer2;

    ComPtr<IDWriteFactory> dwrite;
    ComPtr<IDWriteTextFormat> fTitle;
    ComPtr<IDWriteTextFormat> fArtist;
    ComPtr<IDWriteTextFormat> fTime;
    ComPtr<IDWriteTextFormat> fNote;
    ComPtr<IDWriteTextFormat> fLyric;
    ComPtr<IDWriteTextFormat> fLyric2;
    float lyric_size = 0.0f;
    float lyric2_size = 0.0f;
    ComPtr<IDWriteInlineObject> ellipsis;

    ComPtr<ID2D1SolidColorBrush> solid;

    // Lyric lines are drawn on every frame but only change when the line, the
    // font size or the box changes; keep the layouts around instead of
    // rebuilding (and re-measuring) them 60 times a second.
    struct LineCache {
        std::wstring text;
        IDWriteTextFormat* fmt = nullptr;
        float w = 0.0f;
        float h = 0.0f;
        ComPtr<IDWriteTextLayout> layout;
        float natural = 0.0f;
    };
    LineCache lyricCache[4];

    ComPtr<ID2D1Bitmap1> cover[2];

    UINT pw = 0, ph = 0;
    float scale = 1.0f;
    float corner_dip = 8.0f;   // window corner radius expressed in DIPs
    bool backdropOn = false;
    bool ready = false;
};

Renderer::~Renderer() { shutdown(); }

Renderer::Layout Renderer::compute_layout(float w, float h) {
    Layout L;
    L.w = w;
    L.h = h;
    L.pad = clampf(h * 0.096f, 10.0f, 28.0f);
    L.cover_size = h - 2.0f * L.pad;
    L.cover_x = L.pad;
    L.cover_y = L.pad;
    L.text_x = L.cover_x + L.cover_size + L.pad;
    L.right = w - L.pad;
    L.title_y = L.pad + 2.0f;
    L.title_h = 34.0f;
    L.artist_y = L.title_y + 36.0f;
    L.artist_h = 20.0f;
    L.button_r = clampf(h * 0.077f, 12.0f, 18.0f);
    L.button_gap = L.button_r * 2.9f;
    L.bar_h = 4.0f;
    L.bar_y = h - L.pad - L.bar_h;
    L.bar_left = L.text_x;
    L.bar_right = w - L.pad - 88.0f;
    L.time_x = L.bar_right + 8.0f;
    const CardButtonRow controls = compute_card_button_row(
        L.text_x, L.right, L.bar_y, L.bar_h, L.button_r);
    L.button_start_x = controls.firstCenterX;
    L.button_gap = controls.gap;
    L.button_cy = controls.centerY;
    L.lyric_y = L.artist_y + L.artist_h + 4.0f;
    L.lyric_h = (L.button_cy - L.button_r - 6.0f) - L.lyric_y;
    if (L.lyric_h < 14.0f) L.lyric_h = 0.0f;
    return L;
}

bool Renderer::init(HWND hwnd) {
    m_hwnd = hwnd;
    auto I = new Impl();
    m_impl = I;

    // ---- Direct3D ----
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL got{};
    HRESULT hr = ::D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
        levels, _ARRAYSIZE(levels), D3D11_SDK_VERSION, &I->d3d, &got, nullptr);
    if (FAILED(hr)) {
        logf("[render] hardware D3D11 failed hr=0x%08lX, trying WARP", (unsigned long)hr);
        hr = ::D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, levels,
            _ARRAYSIZE(levels), D3D11_SDK_VERSION, &I->d3d, &got, nullptr);
    }
    if (FAILED(hr)) {
        logf("[render] D3D11CreateDevice failed hr=0x%08lX", (unsigned long)hr);
        return false;
    }

    ComPtr<IDXGIDevice> dxgiDevice;
    if (FAILED(I->d3d.As(&dxgiDevice))) return false;
    ComPtr<IDXGIAdapter> adapter;
    if (FAILED(dxgiDevice->GetAdapter(&adapter))) return false;
    ComPtr<IDXGIFactory2> dxgiFactory;
    if (FAILED(adapter->GetParent(IID_PPV_ARGS(&dxgiFactory)))) return false;

    RECT rc{};
    ::GetClientRect(m_hwnd, &rc);
    UINT w = (UINT)maxf((float)(rc.right - rc.left), 1.0f);
    UINT h = (UINT)maxf((float)(rc.bottom - rc.top), 1.0f);

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = w;
    desc.Height = h;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.Stereo = FALSE;
    desc.SampleDesc.Count = 1;
    desc.SampleDesc.Quality = 0;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    desc.Flags = 0;

    hr = dxgiFactory->CreateSwapChainForComposition(I->d3d.Get(), &desc, nullptr, &I->swap);
    if (FAILED(hr)) {
        logf("[render] CreateSwapChainForComposition failed hr=0x%08lX", (unsigned long)hr);
        return false;
    }

    // ---- DirectComposition ----
    hr = ::DCompositionCreateDevice(dxgiDevice.Get(), __uuidof(IDCompositionDevice),
        (void**)I->dcomp.GetAddressOf());
    if (FAILED(hr)) {
        logf("[render] DCompositionCreateDevice failed hr=0x%08lX", (unsigned long)hr);
        return false;
    }
    hr = I->dcomp->CreateTargetForHwnd(m_hwnd, TRUE, &I->dcompTarget);
    if (FAILED(hr)) return false;
    hr = I->dcomp->CreateVisual(&I->visual);
    if (FAILED(hr)) return false;
    hr = I->visual->SetContent(I->swap.Get());
    if (FAILED(hr)) return false;
    hr = I->dcompTarget->SetRoot(I->visual.Get());
    if (FAILED(hr)) return false;
    hr = I->dcomp->Commit();
    if (FAILED(hr)) return false;

    // ---- Direct2D ----
    D2D1_FACTORY_OPTIONS fopts{};
    hr = ::D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &fopts,
        (void**)I->factory.GetAddressOf());
    if (FAILED(hr)) {
        logf("[render] D2D1CreateFactory failed hr=0x%08lX", (unsigned long)hr);
        return false;
    }
    hr = I->factory->CreateDevice(dxgiDevice.Get(), &I->device);
    if (FAILED(hr)) return false;
    hr = I->device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &I->ctx);
    if (FAILED(hr)) return false;
    hr = I->ctx->CreateLayer(nullptr, &I->layer);
    if (SUCCEEDED(hr)) hr = I->ctx->CreateLayer(nullptr, &I->layer2);
    if (FAILED(hr)) return false;
    hr = I->ctx->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &I->solid);
    if (FAILED(hr)) return false;

    // ---- DirectWrite ----
    hr = ::DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
        (IUnknown**)I->dwrite.GetAddressOf());
    if (FAILED(hr)) {
        logf("[render] DWriteCreateFactory failed hr=0x%08lX", (unsigned long)hr);
        return false;
    }

    auto make_format = [&](float size, DWRITE_FONT_WEIGHT weight, IDWriteTextFormat** out) {
        HRESULT r = I->dwrite->CreateTextFormat(kFontFamily, nullptr, weight,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"zh-cn", out);
        if (FAILED(r)) {
            r = I->dwrite->CreateTextFormat(kFallbackFamily, nullptr, weight,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"zh-cn", out);
        }
        return r;
    };

    if (FAILED(make_format(26.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, &I->fTitle))) return false;
    if (FAILED(make_format(15.0f, DWRITE_FONT_WEIGHT_NORMAL, &I->fArtist))) return false;
    if (FAILED(make_format(12.5f, DWRITE_FONT_WEIGHT_NORMAL, &I->fTime))) return false;
    if (FAILED(make_format(13.0f, DWRITE_FONT_WEIGHT_NORMAL, &I->fNote))) return false;

    I->fTitle->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    I->fArtist->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    I->fTime->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    I->fNote->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    I->fTime->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
    I->fNote->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    I->fNote->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    I->fArtist->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);

    if (FAILED(I->dwrite->CreateEllipsisTrimmingSign(I->fTitle.Get(), &I->ellipsis))) {
        I->ellipsis.Reset();
    }

    I->pw = w;
    I->ph = h;
    I->ready = true;
    logf("[render] device ready %ux%u (feature level 0x%X)", w, h, (unsigned)got);
    return true;
}

void Renderer::shutdown() {
    if (!m_impl) return;
    auto I = m_impl;
    m_impl = nullptr;
    if (I->ctx) I->ctx->SetTarget(nullptr);
    I->cover[0].Reset();
    I->cover[1].Reset();
    I->content.Reset();
    I->swapBitmap.Reset();
    I->swap.Reset();
    I->visual.Reset();
    I->dcompTarget.Reset();
    I->dcomp.Reset();
    I->ctx.Reset();
    I->device.Reset();
    I->factory.Reset();
    I->d3d.Reset();
    delete I;
}

bool Renderer::backdrop_ok() const { return m_impl && m_impl->backdropOn; }

void Renderer::set_backdrop(bool acrylic_on, D2D1_COLOR_F tint, float alpha) {
    if (!m_hwnd) return;
    if (!g_setWcaQueried) {
        g_setWcaQueried = true;
        HMODULE user32 = ::GetModuleHandleW(L"user32.dll");
        if (user32) {
            g_setWca = (PSetWindowCompositionAttribute)::GetProcAddress(user32,
                "SetWindowCompositionAttribute");
        }
        logf("[render] SetWindowCompositionAttribute %s", g_setWca ? "available" : "missing");
    }
    if (!g_setWca) return;

    const BYTE a = (BYTE)clampf(alpha * 255.0f + 0.5f, 0.0f, 255.0f);
    const BYTE r = (BYTE)clampf(tint.r * 255.0f + 0.5f, 0.0f, 255.0f);
    const BYTE g = (BYTE)clampf(tint.g * 255.0f + 0.5f, 0.0f, 255.0f);
    const BYTE b = (BYTE)clampf(tint.b * 255.0f + 0.5f, 0.0f, 255.0f);

    ACCENT_POLICY_T policy{};
    policy.AccentState = acrylic_on ? ACCENT_ENABLE_ACRYLICBLURBEHIND : ACCENT_DISABLED;
    policy.AccentFlags = 0;
    policy.GradientColor = ((DWORD)a << 24) | ((DWORD)b << 16) | ((DWORD)g << 8) | (DWORD)r;
    policy.AnimationId = 0;

    WCA_DATA_T data{};
    data.Attrib = WCA_ACCENT_POLICY;
    data.pvData = &policy;
    data.cbData = sizeof(policy);
    if (!g_setWca(m_hwnd, &data)) {
        logf("[render] SetWindowCompositionAttribute failed err=%lu", ::GetLastError());
    }
    if (m_impl) m_impl->backdropOn = acrylic_on;
}

void Renderer::resize(UINT pixel_w, UINT pixel_h, UINT dpi) {
    if (!m_impl || !m_impl->ready) return;
    auto I = m_impl;
    if (pixel_w == 0 || pixel_h == 0) return;
    if (pixel_w == I->pw && pixel_h == I->ph && dpi == (UINT)(I->scale * 96.0f)) return;

    I->scale = dpi / 96.0f;
    // DWM rounds the window with an 8 physical pixel radius; converting it to DIPs
    // keeps the painted glass edge exactly inside the clipped window shape.
    I->corner_dip = 8.0f * 96.0f / (float)(dpi ? dpi : 96);
    if (I->ctx) I->ctx->SetTarget(nullptr);
    I->swapBitmap.Reset();
    I->content.Reset();

    if (pixel_w != I->pw || pixel_h != I->ph) {
        HRESULT hr = I->swap->ResizeBuffers(0, pixel_w, pixel_h, DXGI_FORMAT_UNKNOWN, 0);
        if (FAILED(hr)) logf("[render] ResizeBuffers failed hr=0x%08lX", (unsigned long)hr);
        I->pw = pixel_w;
        I->ph = pixel_h;
    }
}

void Renderer::set_cover(int slot, const void* bgra, UINT w, UINT h) {
    if (!m_impl || !m_impl->ready || slot < 0 || slot > 1) return;
    if (!bgra || w == 0 || h == 0) return;
    auto I = m_impl;
    D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_NONE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    ComPtr<ID2D1Bitmap1> bmp;
    HRESULT hr = I->ctx->CreateBitmap(D2D1::SizeU(w, h), bgra, w * 4, props, &bmp);
    if (FAILED(hr)) {
        logf("[render] CreateBitmap(cover) failed hr=0x%08lX", (unsigned long)hr);
        return;
    }
    I->cover[slot] = bmp;
}

void Renderer::promote_cover() {
    auto I = m_impl;
    if (!I) return;
    std::swap(I->cover[0], I->cover[1]);
}

void Renderer::clear_cover(int slot) {
    if (!m_impl || slot < 0 || slot > 1) return;
    m_impl->cover[slot].Reset();
}

// ---------------------------------------------------------------------------
// Drawing helpers

namespace {

ID2D1SolidColorBrush* make_solid(ComPtr<ID2D1SolidColorBrush>& brush, ID2D1DeviceContext* ctx,
    D2D1_COLOR_F color) {
    ctx->CreateSolidColorBrush(color, &brush);
    return brush.Get();
}

} // namespace

bool Renderer::frame(const CardVisual& v) {
    if (!m_impl || !m_impl->ready) return false;
    auto I = m_impl;

    if (!I->swapBitmap) {
        ComPtr<IDXGISurface> surface;
        HRESULT hr = I->swap->GetBuffer(0, IID_PPV_ARGS(&surface));
        if (FAILED(hr)) {
            logf("[render] swapchain GetBuffer failed hr=0x%08lX", (unsigned long)hr);
            return false;
        }
        D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            96.0f, 96.0f);
        hr = I->ctx->CreateBitmapFromDxgiSurface(surface.Get(), &props, &I->swapBitmap);
        if (FAILED(hr)) {
            logf("[render] CreateBitmapFromDxgiSurface failed hr=0x%08lX", (unsigned long)hr);
            return false;
        }
    }
    if (!I->content) {
        D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            96.0f, 96.0f);
        HRESULT hr = I->ctx->CreateBitmap(D2D1::SizeU(I->pw, I->ph), nullptr, 0, props,
            &I->content);
        if (FAILED(hr)) {
            logf("[render] CreateBitmap(content) failed hr=0x%08lX", (unsigned long)hr);
            return false;
        }
    }

    const Renderer::Layout L = compute_layout((float)I->pw / I->scale, (float)I->ph / I->scale);

    // --- pass 1: card content into the offscreen bitmap ---
    I->ctx->SetTarget(I->content.Get());
    I->ctx->SetDpi(96.0f, 96.0f);
    // Edge docking slides the whole scene sideways inside the window so that the
    // strip left on screen shows nothing but the album cover. Translation comes
    // first (row-vector convention), then the DPI scale.
    I->ctx->SetTransform(D2D1::Matrix3x2F::Translation(v.offset_x, 0.0f) *
        D2D1::Matrix3x2F::Scale(I->scale, I->scale));
    I->ctx->BeginDraw();
    I->ctx->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    I->ctx->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    I->ctx->Clear(D2D1::ColorF(0, 0, 0, 0));
    draw_scene(v, L);
    HRESULT hr = I->ctx->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        logf("[render] content target lost, recreating");
        I->content.Reset();
        return false;
    }

    // --- pass 2: composite the content onto the swap chain with the fade ---
    I->ctx->SetTarget(I->swapBitmap.Get());
    I->ctx->SetDpi(96.0f, 96.0f);
    I->ctx->SetTransform(D2D1::Matrix3x2F::Scale(I->scale, I->scale));
    I->ctx->BeginDraw();
    I->ctx->Clear(D2D1::ColorF(0, 0, 0, 0));
    I->ctx->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    I->ctx->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

    D2D1_RECT_F full = D2D1::RectF(0, 0, L.w, L.h);
    const float opacity = clampf(v.opacity, 0.0f, 1.0f);
    if (opacity < 0.999f && opacity > 0.001f) {
        D2D1_LAYER_PARAMETERS1 lp = D2D1::LayerParameters1(full, nullptr,
            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::Matrix3x2F::Identity(), opacity,
            nullptr, D2D1_LAYER_OPTIONS1_NONE);
        I->ctx->PushLayer(&lp, I->layer.Get());
        I->ctx->DrawBitmap(I->content.Get(), &full, 1.0f,
            D2D1_INTERPOLATION_MODE_LINEAR, nullptr);
        I->ctx->PopLayer();
    } else if (opacity >= 0.999f) {
        I->ctx->DrawBitmap(I->content.Get(), &full, 1.0f,
            D2D1_INTERPOLATION_MODE_LINEAR, nullptr);
    }
    hr = I->ctx->EndDraw();
    I->ctx->SetTarget(nullptr);

    if (hr == D2DERR_RECREATE_TARGET) {
        logf("[render] swap chain target lost, recreating");
        I->swapBitmap.Reset();
        return false;
    }

    hr = I->swap->Present(1, 0);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
        logf("[render] device removed on Present hr=0x%08lX", (unsigned long)hr);
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------

void Renderer::draw_dock_glow(const CardVisual& v, const Layout& L) {
    auto I = m_impl;
    auto* ctx = I->ctx.Get();
    const float g = clampf(v.dock_glow, 0.0f, 1.0f);
    if (g <= 0.01f) return;

    const float cx = L.cover_x;
    const float cy = L.cover_y;
    const float cs = L.cover_size;
    const float radius = clampf((cs) * 0.09f, 6.0f, 16.0f);
    (void)L;

    D2D1_COLOR_F accent = v.accent;
    if (accent.a <= 0.0f) accent = rgb(0.42f, 0.55f, 0.72f);
    const D2D1_COLOR_F halo = mixc(accent, rgb(1, 1, 1), 0.45f);

    // Dark rim hugging the cover so it separates from a light wallpaper.
    ID2D1SolidColorBrush* shade = make_solid(I->solid, ctx, rgba(0, 0, 0, 0.22f * g));
    {
        const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(
            D2D1::RectF(cx - 1.5f, cy - 0.5f, cx + cs + 1.5f, cy + cs + 2.5f),
            radius + 1.5f, radius + 1.5f);
        ctx->DrawRoundedRectangle(rr, shade, 3.2f);
    }

    // Then a few accent-tinted rings: cheap, no effect graph, and it still reads
    // as a glow on a bright wallpaper where a white halo would disappear.
    for (int i = 5; i >= 0; --i) {
        const float pad = 3.0f + (float)i * 3.0f;
        const float a = g * (0.155f - (float)i * 0.023f);
        if (a <= 0.008f) continue;
        ID2D1SolidColorBrush* b = make_solid(I->solid, ctx, with_alpha(halo, a));
        const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(
            D2D1::RectF(cx - pad, cy - pad, cx + cs + pad, cy + cs + pad),
            radius + pad, radius + pad);
        ctx->DrawRoundedRectangle(rr, b, 3.4f);
    }
}

// ---------------------------------------------------------------------------

void Renderer::draw_scene(const CardVisual& v, const Layout& L) {
    auto I = m_impl;
    auto* ctx = I->ctx.Get();

    // Tucking into a screen edge fades the card body (glass, text, controls) out
    // in lock-step with the slide, while the album cover stays fully opaque, so
    // what is left at the edge is the artwork and its halo. body_alpha is already
    // eased by the same curve that drives the window position.
    const float fx = clampf(v.body_alpha, 0.0f, 1.0f);
    const bool faded = fx < 0.995f;
    auto push_fade = [&]() {
        D2D1_LAYER_PARAMETERS1 lp = D2D1::LayerParameters1(D2D1::RectF(-8, -8, L.w + 8, L.h + 8),
            nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::Matrix3x2F::Identity(),
            fx < 0.01f ? 0.0f : fx, nullptr, D2D1_LAYER_OPTIONS1_NONE);
        ctx->PushLayer(&lp, I->layer.Get());
    };

    if (faded) push_fade();
    draw_glass(v, L);
    if (faded) { ctx->PopLayer(); }

    draw_cover(v, L);
    draw_dock_glow(v, L);

    if (faded) push_fade();
    draw_texts(v, L);
    draw_lyrics(v, L);
    draw_progress(v, L);
    draw_buttons(v, L);
    if (faded) { ctx->PopLayer(); }
}

void Renderer::draw_glass(const CardVisual& v, const Layout& L) {
    auto I = m_impl;
    auto* ctx = I->ctx.Get();

    const float radius = I->corner_dip;
    D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(D2D1::RectF(0, 0, L.w, L.h), radius, radius);

    D2D1_COLOR_F accent = v.accent;
    if (accent.a <= 0.0f) accent = rgb(0.42f, 0.55f, 0.72f);

    // Clip everything to the rounded card.
    ComPtr<ID2D1RoundedRectangleGeometry> glassGeom;
    I->factory->CreateRoundedRectangleGeometry(rr, &glassGeom);
    D2D1_LAYER_PARAMETERS1 clipLp = D2D1::LayerParameters1(D2D1::RectF(0, 0, L.w, L.h),
        glassGeom.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::Matrix3x2F::Identity(), 1.0f,
        nullptr, D2D1_LAYER_OPTIONS1_NONE);
    ctx->PushLayer(&clipLp, I->layer.Get());

    // 1. accent glow from the upper left
    {
        D2D1_GRADIENT_STOP stops[2] = {
            {0.0f, with_alpha(accent, 0.34f)},
            {1.0f, with_alpha(accent, 0.0f)},
        };
        ComPtr<ID2D1GradientStopCollection> coll;
        ctx->CreateGradientStopCollection(stops, 2, D2D1_GAMMA_1_0, D2D1_EXTEND_MODE_CLAMP, &coll);
        ComPtr<ID2D1RadialGradientBrush> brush;
        ctx->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties(
            D2D1::Point2F(L.w * 0.22f, -L.h * 0.12f), D2D1::Point2F(0, 0), L.w * 0.92f, L.h * 1.5f),
            coll.Get(), &brush);
        ctx->FillRoundedRectangle(rr, brush.Get());
    }

    // 2. accent wash rising from the bottom (the "liquid" colour)
    {
        D2D1_GRADIENT_STOP stops[3] = {
            {0.0f, with_alpha(accent, 0.0f)},
            {0.62f, with_alpha(accent, 0.10f)},
            {1.0f, with_alpha(accent, 0.30f)},
        };
        ComPtr<ID2D1GradientStopCollection> coll;
        ctx->CreateGradientStopCollection(stops, 3, D2D1_GAMMA_1_0, D2D1_EXTEND_MODE_CLAMP, &coll);
        ComPtr<ID2D1LinearGradientBrush> brush;
        ctx->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(
            D2D1::Point2F(0, 0), D2D1::Point2F(0, L.h)), coll.Get(), &brush);
        ctx->FillRoundedRectangle(rr, brush.Get());
    }

    // 3. white sheen from the top
    {
        D2D1_GRADIENT_STOP stops[3] = {
            {0.0f, rgba(1, 1, 1, 0.12f)},
            {0.35f, rgba(1, 1, 1, 0.05f)},
            {1.0f, rgba(1, 1, 1, 0.015f)},
        };
        ComPtr<ID2D1GradientStopCollection> coll;
        ctx->CreateGradientStopCollection(stops, 3, D2D1_GAMMA_1_0, D2D1_EXTEND_MODE_CLAMP, &coll);
        ComPtr<ID2D1LinearGradientBrush> brush;
        ctx->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(
            D2D1::Point2F(0, 0), D2D1::Point2F(0, L.h * 0.85f)), coll.Get(), &brush);
        ctx->FillRoundedRectangle(rr, brush.Get());
    }

    // 4. slow specular band sweeping across the glass
    {
        const float band_w = L.w * 0.45f;
        const float t = v.phase - std::floor(v.phase);
        const float travel = L.w * 1.5f;
        const float cx = -band_w * 0.5f + t * travel;
        D2D1_GRADIENT_STOP stops[3] = {
            {0.0f, rgba(1, 1, 1, 0.0f)},
            {0.5f, rgba(1, 1, 1, 0.075f)},
            {1.0f, rgba(1, 1, 1, 0.0f)},
        };
        ComPtr<ID2D1GradientStopCollection> coll;
        ctx->CreateGradientStopCollection(stops, 3, D2D1_GAMMA_1_0, D2D1_EXTEND_MODE_CLAMP, &coll);
        ComPtr<ID2D1LinearGradientBrush> brush;
        ctx->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(
            D2D1::Point2F(0, 0), D2D1::Point2F(band_w, 0)), coll.Get(), &brush);

        D2D1::Matrix3x2F saved;
    I->ctx->GetTransform(&saved);
        ctx->SetTransform(D2D1::Matrix3x2F::Rotation(-22.0f, D2D1::Point2F(L.w * 0.5f, L.h * 0.5f)) *
            D2D1::Matrix3x2F::Translation(cx, 0));
        ctx->FillRectangle(D2D1::RectF(0, -L.h, band_w, L.h * 2.0f), brush.Get());
        ctx->SetTransform(saved);
    }

    // 5. inner bottom shade for depth
    {
        D2D1_GRADIENT_STOP stops[2] = {
            {0.0f, rgba(0, 0, 0, 0.0f)},
            {1.0f, rgba(0, 0, 0, 0.20f)},
        };
        ComPtr<ID2D1GradientStopCollection> coll;
        ctx->CreateGradientStopCollection(stops, 2, D2D1_GAMMA_1_0, D2D1_EXTEND_MODE_CLAMP, &coll);
        ComPtr<ID2D1LinearGradientBrush> brush;
        ctx->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(
            D2D1::Point2F(0, L.h * 0.72f), D2D1::Point2F(0, L.h)), coll.Get(), &brush);
        ctx->FillRoundedRectangle(rr, brush.Get());
    }

    ctx->PopLayer();

    // 6. rim highlight (drawn on top, outside the clip so the edge stays crisp)
    {
        D2D1_ROUNDED_RECT rim = D2D1::RoundedRect(
            D2D1::RectF(0.75f, 0.75f, L.w - 0.75f, L.h - 0.75f), radius - 0.5f, radius - 0.5f);
        D2D1_GRADIENT_STOP stops[3] = {
            {0.0f, rgba(1, 1, 1, 0.55f)},
            {0.28f, rgba(1, 1, 1, 0.12f)},
            {1.0f, rgba(1, 1, 1, 0.07f)},
        };
        ComPtr<ID2D1GradientStopCollection> coll;
        ctx->CreateGradientStopCollection(stops, 3, D2D1_GAMMA_1_0, D2D1_EXTEND_MODE_CLAMP, &coll);
        ComPtr<ID2D1LinearGradientBrush> brush;
        ctx->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(
            D2D1::Point2F(0, 0), D2D1::Point2F(0, L.h)), coll.Get(), &brush);
        ctx->DrawRoundedRectangle(rim, brush.Get(), 1.1f);
    }
}

void Renderer::draw_cover(const CardVisual& v, const Layout& L) {
    auto I = m_impl;
    auto* ctx = I->ctx.Get();

    const float size = L.cover_size;
    const D2D1_RECT_F dst = D2D1::RectF(L.cover_x, L.cover_y, L.cover_x + size, L.cover_y + size);
    const float radius = clampf(size * 0.09f, 6.0f, 16.0f);
    D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(dst, radius, radius);

    ComPtr<ID2D1RoundedRectangleGeometry> geom;
    I->factory->CreateRoundedRectangleGeometry(rr, &geom);

    // While tucked into the screen edge the artwork fades down so it sits quietly
    // on the desktop instead of shouting. Hover or playback brings it back.
    const float dim = clampf(v.dock_dim, 0.0f, 1.0f);
    const bool dimmed = dim < 0.995f;
    if (dimmed) {
        D2D1_LAYER_PARAMETERS1 dlp = D2D1::LayerParameters1(dst, nullptr,
            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::Matrix3x2F::Identity(),
            dim < 0.01f ? 0.0f : dim, nullptr, D2D1_LAYER_OPTIONS1_NONE);
        ctx->PushLayer(&dlp, I->layer2.Get());
    }

    D2D1_LAYER_PARAMETERS1 lp = D2D1::LayerParameters1(dst, geom.Get(),
        D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::Matrix3x2F::Identity(), 1.0f,
        nullptr, D2D1_LAYER_OPTIONS1_NONE);
    ctx->PushLayer(&lp, I->layer.Get());

    auto draw_bitmap = [&](ID2D1Bitmap1* bmp, float alpha) {
        if (!bmp) return;
        const D2D1_SIZE_F sz = bmp->GetSize();
        if (sz.width <= 0 || sz.height <= 0) return;
        const float k = maxf(size / sz.width, size / sz.height);
        const float sw = size / k, sh = size / k;
        const D2D1_RECT_F src = D2D1::RectF((sz.width - sw) * 0.5f, (sz.height - sh) * 0.5f,
            (sz.width + sw) * 0.5f, (sz.height + sh) * 0.5f);
        ctx->DrawBitmap(bmp, &dst, alpha, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, &src);
    };

    const bool any_cover = (I->cover[0] != nullptr) || (I->cover[1] != nullptr);
    if (any_cover) {
        const float a = clampf(v.cover_alpha, 0.0f, 1.0f);
        if (I->cover[0]) draw_bitmap(I->cover[0].Get(), a < 1.0f ? a : (I->cover[1] ? 0.0f : 1.0f));
        if (I->cover[1] && a > 0.0f) draw_bitmap(I->cover[1].Get(), a);
    }

    // Placeholder: soft tinted square with a note glyph.
    {
        D2D1_COLOR_F accent = v.accent;
        D2D1_GRADIENT_STOP stops[2] = {
            {0.0f, with_alpha(scale_rgb(accent, 0.55f), any_cover ? 0.0f : 0.85f)},
            {1.0f, with_alpha(scale_rgb(accent, 0.18f), any_cover ? 0.0f : 0.95f)},
        };
        ComPtr<ID2D1GradientStopCollection> coll;
        ctx->CreateGradientStopCollection(stops, 2, D2D1_GAMMA_1_0, D2D1_EXTEND_MODE_CLAMP, &coll);
        ComPtr<ID2D1LinearGradientBrush> brush;
        ctx->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(
            D2D1::Point2F(dst.left, dst.top), D2D1::Point2F(dst.right, dst.bottom)), coll.Get(),
            &brush);
        ctx->FillRoundedRectangle(rr, brush.Get());

        if (!any_cover) {
            ID2D1SolidColorBrush* b = make_solid(I->solid, ctx, rgba(1, 1, 1, 0.42f));
            D2D1_RECT_F textRect = D2D1::RectF(dst.left, dst.top, dst.right, dst.bottom);
            std::wstring note = L"\u266A";   // eighth note
            ComPtr<IDWriteTextLayout> layout;
            if (SUCCEEDED(I->dwrite->CreateTextLayout(note.c_str(), (UINT32)note.size(),
                    I->fNote.Get(), 200.0f, 200.0f, &layout))) {
                layout->SetFontSize(size * 0.34f, DWRITE_TEXT_RANGE{0, (UINT32)note.size()});
                ctx->DrawTextLayout(D2D1::Point2F(textRect.left, textRect.top), layout.Get(), b,
                    D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
        }
    }

    ctx->PopLayer();

    // Thin rim on the cover keeps it separated from the glass. While the pointer
    // sits on the artwork it turns into an accent ring: that is the affordance for
    // "click the cover to open NeoESLyric fullscreen lyrics".
    if (v.cover_hot) {
        ID2D1SolidColorBrush* hb = make_solid(I->solid, ctx,
            with_alpha(scale_rgb(v.accent, 1.35f), 0.85f));
        ctx->DrawRoundedRectangle(rr, hb, 2.0f);
    } else {
        ID2D1SolidColorBrush* b = make_solid(I->solid, ctx, rgba(1, 1, 1, 0.14f));
        ctx->DrawRoundedRectangle(rr, b, 1.0f);
    }

    if (dimmed) ctx->PopLayer();
}

void Renderer::draw_lyrics(const CardVisual& v, const Layout& L) {
    auto I = m_impl;
    auto* ctx = I->ctx.Get();
    if (!v.has_lyrics) return;
    if (L.lyric_h < 14.0f) return;

    const float t = clampf(v.lyric_t, 0.0f, 1.0f);
    const float a_old = clampf(1.0f - 2.0f * t, 0.0f, 1.0f);
    const float a_new = clampf(2.0f * t - 1.0f, 0.0f, 1.0f);

    // Layouts are cached per slot: a lyric line is repainted on every frame
    // while it is being sung, but its text only changes once per line.
    auto line_of = [&](int slot, const std::wstring& text, IDWriteTextFormat* fmt, float w,
                       float h) -> IDWriteTextLayout* {
        if (text.empty() || !fmt) return nullptr;
        auto& c = I->lyricCache[slot & 3];
        if (c.layout && c.fmt == fmt && c.w == w && c.h == h && c.text == text) {
            return c.layout.Get();
        }
        c.layout.Reset();
        c.text = text;
        c.fmt = fmt;
        c.w = w;
        c.h = h;
        c.natural = 0.0f;

        ComPtr<IDWriteTextLayout> layout;
        if (FAILED(I->dwrite->CreateTextLayout(text.c_str(), (UINT32)text.size(), fmt, w, h,
                &layout))) {
            return nullptr;
        }
        if (I->ellipsis) {
            DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            layout->SetTrimming(&trimming, I->ellipsis.Get());
        }
        layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);

        // Unwrapped width, used to size the karaoke sweep.
        ComPtr<IDWriteTextLayout> wide;
        if (SUCCEEDED(I->dwrite->CreateTextLayout(text.c_str(), (UINT32)text.size(), fmt, 4096.0f,
                h + 40.0f, &wide))) {
            wide->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            DWRITE_TEXT_METRICS m{};
            if (SUCCEEDED(wide->GetMetrics(&m))) c.natural = m.widthIncludingTrailingWhitespace;
        }
        c.layout = layout;
        return c.layout.Get();
    };

    auto paint = [&](IDWriteTextLayout* layout, float x, float y, float alpha) {
        if (!layout || alpha <= 0.01f) return;
        ID2D1SolidColorBrush* b = make_solid(I->solid, ctx, rgba(1, 1, 1, alpha));
        ctx->DrawTextLayout(D2D1::Point2F(x, y), layout, b);
    };

    // Font sizes follow the card size, so the formats are cached by size and
    // rebuilt only when the layout changes.
    auto pick_format = [&](bool second, float size) -> IDWriteTextFormat* {
        ComPtr<IDWriteTextFormat>& slot = second ? I->fLyric2 : I->fLyric;
        float& cached = second ? I->lyric2_size : I->lyric_size;
        if (slot && fabsf(cached - size) < 0.25f) return slot.Get();
        slot.Reset();
        HRESULT r = I->dwrite->CreateTextFormat(kFontFamily, nullptr, DWRITE_FONT_WEIGHT_NORMAL,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"zh-cn", &slot);
        if (FAILED(r)) {
            r = I->dwrite->CreateTextFormat(kFallbackFamily, nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"zh-cn", &slot);
        }
        if (FAILED(r)) return nullptr;
        slot->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        cached = size;
        return slot.Get();
    };

    // One block per state. With karaoke the original line is painted twice: a
    // dim full line plus a bright copy clipped to the sung portion; the
    // translation stays plain and dim underneath.
    auto block = [&](int slotBase, const std::wstring& line1, const std::wstring& line2,
                     float alpha, bool karaoke) {
        if (line1.empty() && line2.empty()) return;
        const bool pair = !line2.empty();
        const float w = L.right - L.text_x;
        const float line_h = pair ? (L.lyric_h * 0.52f) : L.lyric_h;
        const float f1 = pair ? clampf(line_h * 0.62f, 10.0f, 15.0f)
                              : clampf(L.lyric_h * 0.46f, 11.0f, 17.0f);
        if (IDWriteTextFormat* fmt = pick_format(false, f1)) {
            IDWriteTextLayout* lay = line_of(slotBase, line1, fmt, w, line_h);
            if (lay && karaoke && !line1.empty()) {
                const float sweep = clampf(v.lyric_progress, 0.0f, 1.0f);
                paint(lay, L.text_x, L.lyric_y, alpha * 0.40f);
                if (sweep > 0.002f) {
                    const float natural = I->lyricCache[slotBase & 3].natural;
                    const float visible = (natural > 0.0f && natural < w) ? natural : w;
                    const D2D1_RECT_F clip = D2D1::RectF(L.text_x - 1.0f, L.lyric_y - 2.0f,
                        L.text_x + visible * sweep + 0.5f, L.lyric_y + line_h + 2.0f);
                    ctx->PushAxisAlignedClip(clip, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
                    paint(lay, L.text_x, L.lyric_y, alpha);
                    ctx->PopAxisAlignedClip();
                }
            } else {
                paint(lay, L.text_x, L.lyric_y, alpha);
            }
        }
        if (pair) {
            const float f2 = clampf(f1 * 0.84f, 9.0f, 13.0f);
            if (IDWriteTextFormat* fmt = pick_format(true, f2)) {
                IDWriteTextLayout* lay = line_of(slotBase + 1, line2, fmt, w, L.lyric_h - line_h);
                paint(lay, L.text_x, L.lyric_y + line_h, alpha * 0.72f);
            }
        }
    };

    if (a_old > 0.0f) block(2, v.prev_lyric1, v.prev_lyric2, 0.92f * a_old, false);
    const float a = (t >= 1.0f) ? 0.92f : 0.92f * a_new;
    block(0, v.lyric1, v.lyric2, a, true);
}
void Renderer::draw_texts(const CardVisual& v, const Layout& L) {
    auto I = m_impl;
    auto* ctx = I->ctx.Get();
    const float hover = clampf(v.hover, 0.0f, 1.0f);

    // Cross-fade: the outgoing text fades out during the first half, the
    // incoming text fades in during the second half.
    const float t = clampf(v.text_t, 0.0f, 1.0f);
    const float a_old = clampf(1.0f - 2.0f * t, 0.0f, 1.0f);
    const float a_new = clampf(2.0f * t - 1.0f, 0.0f, 1.0f);

    auto draw_line = [&](const std::wstring& text, IDWriteTextFormat* format, float x, float y,
                         float w, float h, float alpha, DWRITE_TEXT_ALIGNMENT align) {
        if (text.empty() || alpha <= 0.01f) return;
        ID2D1SolidColorBrush* b = make_solid(I->solid, ctx, rgba(1, 1, 1, alpha));
        ComPtr<IDWriteTextLayout> layout;
        if (SUCCEEDED(I->dwrite->CreateTextLayout(text.c_str(), (UINT32)text.size(), format, w, h,
                &layout))) {
            if (I->ellipsis) {
                DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
                layout->SetTrimming(&trimming, I->ellipsis.Get());
            }
            layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            if (align != DWRITE_TEXT_ALIGNMENT_LEADING) {
                layout->SetTextAlignment(align);
                layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            }
            ctx->DrawTextLayout(D2D1::Point2F(x, y), layout.Get(), b);
        }
    };

    const float title_w = L.right - L.text_x;
    const float artist_w = title_w;

    // Title: outgoing then incoming.
    if (a_old > 0.0f && !v.prev_title.empty()) {
        draw_line(v.prev_title, I->fTitle.Get(), L.text_x, L.title_y, title_w, L.title_h,
            0.96f * a_old, DWRITE_TEXT_ALIGNMENT_LEADING);
    }
    {
        const std::wstring& title = v.title.empty() ? v.empty_text : v.title;
        const float alpha = (t >= 1.0f) ? 0.96f : 0.96f * a_new;
        draw_line(title, I->fTitle.Get(), L.text_x, L.title_y, title_w, L.title_h, alpha,
            DWRITE_TEXT_ALIGNMENT_LEADING);
    }

    // Artist.
    if (a_old > 0.0f && !v.prev_artist.empty()) {
        draw_line(v.prev_artist, I->fArtist.Get(), L.text_x, L.artist_y, artist_w, L.artist_h,
            (0.62f + 0.12f * hover) * a_old, DWRITE_TEXT_ALIGNMENT_LEADING);
    }
    {
        const float alpha = (t >= 1.0f) ? (0.62f + 0.12f * hover)
                                        : (0.62f + 0.12f * hover) * a_new;
        draw_line(v.artist, I->fArtist.Get(), L.text_x, L.artist_y, artist_w, L.artist_h, alpha,
            DWRITE_TEXT_ALIGNMENT_LEADING);
    }

    // Time readout.
    if (!v.time_text.empty()) {
        draw_line(v.time_text, I->fTime.Get(), L.time_x, L.bar_y - 12.5f, L.right - L.time_x, 20.0f,
            0.55f, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }
}
void Renderer::draw_progress(const CardVisual& v, const Layout& L) {
    auto I = m_impl;
    auto* ctx = I->ctx.Get();
    const float hover = clampf(v.hover, 0.0f, 1.0f);
    const float barLeft = L.bar_left;
    const float barRight = L.bar_right;
    const float cy = L.bar_y + L.bar_h * 0.5f;
    const float r = L.bar_h * 0.5f;

    D2D1_ROUNDED_RECT track = D2D1::RoundedRect(
        D2D1::RectF(barLeft, L.bar_y, barRight, L.bar_y + L.bar_h), r, r);
    {
        ID2D1SolidColorBrush* b = make_solid(I->solid, ctx,
            rgba(1, 1, 1, 0.14f + 0.10f * (v.hot_progress ? 1.0f : hover * 0.4f)));
        ctx->FillRoundedRectangle(track, b);
    }

    if (!v.has_progress) return;

    const float t = clampf((float)v.progress, 0.0f, 1.0f);
    if (t > 0.0f) {
        float end = barLeft + (barRight - barLeft) * t;
        if (end - barLeft < L.bar_h) end = barLeft + L.bar_h;
        D2D1_ROUNDED_RECT fill = D2D1::RoundedRect(
            D2D1::RectF(barLeft, L.bar_y, end, L.bar_y + L.bar_h), r, r);

        D2D1_COLOR_F accent = v.accent;
        D2D1_GRADIENT_STOP stops[2] = {
            {0.0f, with_alpha(mixc(accent, rgb(1, 1, 1), 0.55f), 0.95f)},
            {1.0f, with_alpha(mixc(accent, rgb(1, 1, 1), 0.18f), 0.98f)},
        };
        ComPtr<ID2D1GradientStopCollection> coll;
        ctx->CreateGradientStopCollection(stops, 2, D2D1_GAMMA_1_0, D2D1_EXTEND_MODE_CLAMP, &coll);
        ComPtr<ID2D1LinearGradientBrush> brush;
        ctx->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(
            D2D1::Point2F(barLeft, cy), D2D1::Point2F(barRight, cy)), coll.Get(), &brush);
        ctx->FillRoundedRectangle(fill, brush.Get());

        // Knob
        const float kr = (v.hot_progress || v.seeking) ? 6.0f : 4.5f;
        D2D1_POINT_2F kc = D2D1::Point2F(end, cy);
        ID2D1SolidColorBrush* knob = make_solid(I->solid, ctx, rgba(1, 1, 1, 0.95f));
        ctx->FillEllipse(D2D1::Ellipse(kc, kr, kr), knob);
    }
}

void Renderer::draw_buttons(const CardVisual& v, const Layout& L) {
    auto I = m_impl;
    auto* ctx = I->ctx.Get();
    const float hover = clampf(v.hover, 0.0f, 1.0f);
    const float iconAlpha = 0.16f + 0.74f * hover;

    for (int i = 0; i < 4; ++i) {
        const float cx = L.button_cx(i);
        const float cy = L.button_cy;
        const float r = L.button_r;
        const bool hot = (v.hot_button == i);

        if (hot) {
            ID2D1SolidColorBrush* bg = make_solid(I->solid, ctx, rgba(1, 1, 1, 0.12f));
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), bg);
            ID2D1SolidColorBrush* ring = make_solid(I->solid, ctx, rgba(1, 1, 1, 0.22f));
            ctx->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), ring, 1.0f);
        }

        ID2D1SolidColorBrush* fg = make_solid(I->solid, ctx,
            rgba(1, 1, 1, iconAlpha + (hot ? 0.2f : 0.0f)));
        const float s = r * 0.42f;   // icon half-size

        if (i == 0) {   // previous
            ctx->FillRectangle(D2D1::RectF(cx - s * 1.15f, cy - s, cx - s * 0.85f, cy + s), fg);
            ComPtr<ID2D1PathGeometry> path;
            ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(I->factory->CreatePathGeometry(&path))) {
                path->Open(&sink);
                sink->BeginFigure(D2D1::Point2F(cx + s * 0.95f, cy - s), D2D1_FIGURE_BEGIN_FILLED);
                sink->AddLine(D2D1::Point2F(cx + s * 0.95f, cy + s));
                sink->AddLine(D2D1::Point2F(cx - s * 0.55f, cy));
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                sink->Close();
                ctx->FillGeometry(path.Get(), fg);
            }
        } else if (i == 1) {   // play / pause
            if (v.playing && !v.paused) {
                ctx->FillRectangle(D2D1::RectF(cx - s * 0.62f, cy - s, cx - s * 0.02f, cy + s), fg);
                ctx->FillRectangle(D2D1::RectF(cx + s * 0.18f, cy - s, cx + s * 0.78f, cy + s), fg);
            } else {
                ComPtr<ID2D1PathGeometry> path;
                ComPtr<ID2D1GeometrySink> sink;
                if (SUCCEEDED(I->factory->CreatePathGeometry(&path))) {
                    path->Open(&sink);
                    sink->BeginFigure(D2D1::Point2F(cx - s * 0.5f, cy - s), D2D1_FIGURE_BEGIN_FILLED);
                    sink->AddLine(D2D1::Point2F(cx + s * 0.95f, cy));
                    sink->AddLine(D2D1::Point2F(cx - s * 0.5f, cy + s));
                    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                    sink->Close();
                    ctx->FillGeometry(path.Get(), fg);
                }
            }
        } else if (i == 2) {   // next
            ComPtr<ID2D1PathGeometry> path;
            ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(I->factory->CreatePathGeometry(&path))) {
                path->Open(&sink);
                sink->BeginFigure(D2D1::Point2F(cx - s * 0.95f, cy - s), D2D1_FIGURE_BEGIN_FILLED);
                sink->AddLine(D2D1::Point2F(cx + s * 0.55f, cy));
                sink->AddLine(D2D1::Point2F(cx - s * 0.95f, cy + s));
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                sink->Close();
                ctx->FillGeometry(path.Get(), fg);
            }
            ctx->FillRectangle(D2D1::RectF(cx + s * 0.85f, cy - s, cx + s * 1.15f, cy + s), fg);
        } else {   // output device: NeoESLyric's 24x24 headphone path
            const float unit = (2.0f * s) / 24.0f;
            const float ox = cx - 12.0f * unit;
            const float oy = cy - 12.0f * unit;
            auto point = [=](float x, float y) {
                return D2D1::Point2F(ox + x * unit, oy + y * unit);
            };
            ComPtr<ID2D1PathGeometry> path;
            ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(I->factory->CreatePathGeometry(&path)) && SUCCEEDED(path->Open(&sink))) {
                sink->BeginFigure(point(4, 16), D2D1_FIGURE_BEGIN_FILLED);
                sink->AddLine(point(4, 8));
                sink->AddArc(D2D1::ArcSegment(point(20, 8), D2D1::SizeF(8 * unit, 8 * unit),
                    0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
                sink->AddLine(point(20, 16));
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);

                sink->BeginFigure(point(4, 10), D2D1_FIGURE_BEGIN_FILLED);
                sink->AddLine(point(2, 10));
                sink->AddLine(point(2, 19));
                sink->AddLine(point(6, 19));
                sink->AddLine(point(6, 10));
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);

                sink->BeginFigure(point(20, 10), D2D1_FIGURE_BEGIN_FILLED);
                sink->AddLine(point(22, 10));
                sink->AddLine(point(22, 19));
                sink->AddLine(point(18, 19));
                sink->AddLine(point(18, 10));
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                if (SUCCEEDED(sink->Close())) ctx->FillGeometry(path.Get(), fg);
            }
        }
    }
}

} // namespace fc
