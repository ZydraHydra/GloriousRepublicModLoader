#include "launcher/screenshot.hpp"
#include "common/ini_util.hpp"

#include <windows.h>
#include <wincodec.h>

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <cwchar>
#include <vector>

namespace grml::launcher {

namespace {

HWND findGameWindow(DWORD pid)
{
    struct Ctx {
        DWORD pid;
        HWND  hwnd;
        LONG  bestArea;
    } ctx{pid, nullptr, 0};

    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            auto& c = *reinterpret_cast<Ctx*>(lp);
            DWORD wpid = 0;
            GetWindowThreadProcessId(h, &wpid);
            if (wpid != c.pid) return TRUE;
            if (!IsWindowVisible(h)) return TRUE;
            RECT r{};
            if (!GetWindowRect(h, &r)) return TRUE;
            const LONG w = r.right - r.left;
            const LONG ht = r.bottom - r.top;
            if (w < 200 || ht < 200) return TRUE; // skip tiny/tool windows
            const LONG area = w * ht;
            if (area > c.bestArea) {
                c.bestArea = area;
                c.hwnd     = h;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    return ctx.hwnd;
}

bool grabWindowPixels(HWND hwnd, std::vector<uint8_t>& bgra, int& outW, int& outH)
{
    RECT r{};
    if (!GetWindowRect(hwnd, &r)) return false;
    const int W = r.right - r.left;
    const int H = r.bottom - r.top;
    if (W <= 0 || H <= 0) return false;

    HDC    screen = GetDC(nullptr);
    if (!screen) return false;
    HDC    mem    = CreateCompatibleDC(screen);
    HBITMAP bmp  = CreateCompatibleBitmap(screen, W, H);
    if (!mem || !bmp) {
        if (bmp) DeleteObject(bmp);
        if (mem) DeleteDC(mem);
        ReleaseDC(nullptr, screen);
        return false;
    }
    HGDIOBJ old = SelectObject(mem, bmp);

    // PW_RENDERFULLCONTENT (0x2) lets DWM render GPU-composited content (DX11).
    BOOL ok = PrintWindow(hwnd, mem, 0x00000002);
    if (!ok) {
        // Fallback: plain BitBlt of the screen region under the window.
        ok = BitBlt(mem, 0, 0, W, H, screen, r.left, r.top, SRCCOPY);
    }

    bool havePixels = false;
    if (ok) {
        BITMAPINFO bi{};
        bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth       = W;
        bi.bmiHeader.biHeight      = -H; // top-down
        bi.bmiHeader.biPlanes      = 1;
        bi.bmiHeader.biBitCount    = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        bgra.assign(static_cast<size_t>(W) * H * 4, 0);
        if (GetDIBits(mem, bmp, 0, H, bgra.data(), &bi, DIB_RGB_COLORS) != 0) {
            // Force opaque alpha (PrintWindow usually leaves alpha at 0).
            for (size_t i = 3; i < bgra.size(); i += 4) bgra[i] = 255;
            havePixels = true;
        }
    }

    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);

    if (havePixels) {
        outW = W;
        outH = H;
    }
    return havePixels;
}

bool looksAllBlack(const std::vector<uint8_t>& bgra)
{
    size_t nonBlack = 0;
    size_t samples  = 0;
    // Sample a sparse grid across the image.
    const size_t total = bgra.size() / 4;
    const size_t step  = std::max<size_t>(1, total / 4096);
    for (size_t p = 0; p < total; p += step) {
        const uint8_t b = bgra[p * 4 + 0];
        const uint8_t g = bgra[p * 4 + 1];
        const uint8_t r = bgra[p * 4 + 2];
        if (b > 8 || g > 8 || r > 8) ++nonBlack;
        ++samples;
    }
    return samples > 0 && nonBlack < (samples / 50); // <2% non-black
}

bool writePng(const std::filesystem::path& path, std::vector<uint8_t>& bgra, int W, int H)
{
    IWICImagingFactory*    factory = nullptr;
    IWICStream*            stream  = nullptr;
    IWICBitmapEncoder*     encoder = nullptr;
    IWICBitmapFrameEncode* frame   = nullptr;
    bool ok = false;

    HRESULT hrInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool needCoUninit = (hrInit == S_OK || hrInit == S_FALSE);

    auto cleanup = [&]() {
        if (frame)   frame->Release();
        if (encoder) encoder->Release();
        if (stream)  stream->Release();
        if (factory) factory->Release();
        if (needCoUninit) CoUninitialize();
    };

    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                __uuidof(IWICImagingFactory),
                                reinterpret_cast<void**>(&factory)))) {
        return false;
    }
    if (FAILED(factory->CreateStream(&stream))) { cleanup(); return false; }
    const std::wstring wpath = path.wstring();
    if (FAILED(stream->InitializeFromFilename(wpath.c_str(), GENERIC_WRITE))) { cleanup(); return false; }
    if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder))) { cleanup(); return false; }
    if (FAILED(encoder->Initialize(stream, WICBitmapEncoderNoCache))) { cleanup(); return false; }
    if (FAILED(encoder->CreateNewFrame(&frame, nullptr))) { cleanup(); return false; }
    frame->Initialize(nullptr);
    frame->SetSize(W, H);
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    frame->SetPixelFormat(&fmt);

    const UINT stride = static_cast<UINT>(W) * 4;
    if (SUCCEEDED(frame->WritePixels(H, stride, static_cast<UINT>(bgra.size()), bgra.data()))) {
        if (SUCCEEDED(frame->Commit())) {
            if (SUCCEEDED(encoder->Commit())) ok = true;
        }
    }
    cleanup();
    return ok;
}

std::wstring timestampName()
{
    std::time_t t = std::time(nullptr);
    std::tm     tm{};
    localtime_s(&tm, &t);
    wchar_t buf[64]{};
    wcsftime(buf, _countof(buf), L"%Y%m%d_%H%M%S", &tm);
    return std::wstring(buf);
}

} // namespace

ScreenshotResult captureGameWindow(DWORD pid, const std::filesystem::path& screenshotsDir)
{
    ScreenshotResult res{};
    HWND hwnd = findGameWindow(pid);
    if (!hwnd) {
        res.message = "No visible game window found for PID " + std::to_string(pid) +
                      " (is SOVIET64.exe running?).";
        return res;
    }

    std::vector<uint8_t> bgra;
    int W = 0, H = 0;
    if (!grabWindowPixels(hwnd, bgra, W, H)) {
        res.message = "Failed to capture the game window pixels.";
        return res;
    }

    std::error_code ec;
    std::filesystem::create_directories(screenshotsDir, ec);
    res.path   = screenshotsDir / (timestampName() + L".png");
    res.width  = W;
    res.height = H;

    if (!writePng(res.path, bgra, W, H)) {
        res.ok = false;
        res.message = "Failed to encode PNG.";
        return res;
    }

    res.lookedBlack = looksAllBlack(bgra);
    res.ok = true;
    char buf[128]{};
    std::snprintf(buf, sizeof(buf), "Captured %dx%d", W, H);
    res.message = buf;
    return res;
}

bool toggleGameOverlay(DWORD pid)
{
    HWND hwnd = findGameWindow(pid);
    if (!hwnd) return false;
    // VK_F9 is the default GRML overlay hotkey; the runtime's WndProc toggles on it.
    PostMessageW(hwnd, WM_KEYDOWN, VK_F9, 0);
    PostMessageW(hwnd, WM_KEYUP, VK_F9, 0);
    return true;
}

} // namespace grml::launcher