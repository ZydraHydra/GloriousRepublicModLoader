#include "launcher/webview_host.hpp"
#include "launcher/resource.h"
#include "common/ini_util.hpp"

#include <dwmapi.h>
#include <objbase.h>
#include <shellapi.h>
#include <WebView2.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

namespace grml::webview_host {

namespace {

constexpr UINT WM_APP_FALLBACK_BROWSER = WM_APP + 1;

constexpr int kCtrlOpenBrowser = 1001;
constexpr int kCtrlCopyUrl     = 1002;
constexpr int kCtrlQuit        = 1003;

ICoreWebView2Controller* g_controller   = nullptr;
ICoreWebView2*           g_webview      = nullptr;
HWND                     g_hwnd         = nullptr;
HFONT                    g_uiFont       = nullptr;
HBRUSH                   g_bgBrush      = nullptr;
std::wstring             g_initialUrl;
std::wstring             g_fallbackReason;
bool                     g_fallbackMode = false;

void openUrlInSystemBrowser(HWND hwnd)
{
    if (!g_initialUrl.empty()) {
        ShellExecuteW(hwnd, L"open", g_initialUrl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
}

void copyUrlToClipboard(HWND hwnd)
{
    if (g_initialUrl.empty() || !OpenClipboard(hwnd)) return;
    EmptyClipboard();
    const size_t bytes = (g_initialUrl.size() + 1) * sizeof(wchar_t);
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (hMem) {
        void* dst = GlobalLock(hMem);
        if (dst) {
            std::memcpy(dst, g_initialUrl.c_str(), bytes);
            GlobalUnlock(hMem);
            SetClipboardData(CF_UNICODETEXT, hMem);
        } else {
            GlobalFree(hMem);
        }
    }
    CloseClipboard();
}

bool probeWebView2Runtime(std::wstring& outReason)
{
    LPWSTR version = nullptr;
    HRESULT hr = E_FAIL;

    // Protects against missing WebView2Loader.dll when linked with /DELAYLOAD:WebView2Loader.dll
    __try {
        hr = GetAvailableCoreWebView2BrowserVersionString(nullptr, &version);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        outReason = L"WebView2Loader.dll is unavailable in this environment.";
        return false;
    }

    if (FAILED(hr) || !version || version[0] == L'\0') {
        if (version) CoTaskMemFree(version);
        wchar_t buf[128]{};
        std::swprintf(buf, _countof(buf),
                      L"Microsoft Edge WebView2 Runtime not detected (0x%08X).",
                      static_cast<unsigned>(hr));
        outReason = buf;
        return false;
    }

    CoTaskMemFree(version);
    return true;
}

void switchToFallbackUi(HWND hwnd, HINSTANCE hInstance)
{
    if (g_fallbackMode) return;
    g_fallbackMode = true;

    if (g_webview) {
        g_webview->Release();
        g_webview = nullptr;
    }
    if (g_controller) {
        g_controller->Close();
        g_controller->Release();
        g_controller = nullptr;
    }

    const int width  = 500;
    const int height = 225;
    const int sw     = GetSystemMetrics(SM_CXSCREEN);
    const int sh     = GetSystemMetrics(SM_CYSCREEN);
    const int x      = (sw > width) ? (sw - width) / 2 : CW_USEDEFAULT;
    const int y      = (sh > height) ? (sh - height) / 2 : CW_USEDEFAULT;

    SetWindowLongPtrW(hwnd, GWL_STYLE, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_VISIBLE);
    SetWindowPos(hwnd, nullptr, x, y, width, height, SWP_FRAMECHANGED | SWP_SHOWWINDOW);

    if (!g_uiFont) {
        g_uiFont = CreateFontW(
            -14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    }

    const std::wstring bodyText =
        L"Embedded WebView2 is unavailable; GRML opened in your default browser:\r\n" +
        g_initialUrl +
        L"\r\n\r\nKeep this window open while using the launcher.";

    HWND hLabel = CreateWindowExW(
        0, L"STATIC", bodyText.c_str(),
        WS_CHILD | WS_VISIBLE | SS_LEFT,
        20, 18, 444, 96,
        hwnd, nullptr, hInstance, nullptr);

    HWND hBtnOpen = CreateWindowExW(
        0, L"BUTTON", L"Open UI in Browser",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
        20, 132, 165, 34,
        hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kCtrlOpenBrowser)), hInstance, nullptr);

    HWND hBtnCopy = CreateWindowExW(
        0, L"BUTTON", L"Copy URL",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        197, 132, 120, 34,
        hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kCtrlCopyUrl)), hInstance, nullptr);

    HWND hBtnQuit = CreateWindowExW(
        0, L"BUTTON", L"Quit",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
        329, 132, 135, 34,
        hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kCtrlQuit)), hInstance, nullptr);

    if (g_uiFont) {
        SendMessageW(hLabel, WM_SETFONT, reinterpret_cast<WPARAM>(g_uiFont), TRUE);
        SendMessageW(hBtnOpen, WM_SETFONT, reinterpret_cast<WPARAM>(g_uiFont), TRUE);
        SendMessageW(hBtnCopy, WM_SETFONT, reinterpret_cast<WPARAM>(g_uiFont), TRUE);
        SendMessageW(hBtnQuit, WM_SETFONT, reinterpret_cast<WPARAM>(g_uiFont), TRUE);
    }

    openUrlInSystemBrowser(hwnd);
}

template <typename Interface>
class ComCallbackBase : public Interface {
public:
    virtual ~ComCallbackBase() = default;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == __uuidof(Interface)) {
            *ppv = static_cast<Interface*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_ref; }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG c = --m_ref;
        if (c == 0) delete this;
        return c;
    }
private:
    std::atomic<ULONG> m_ref{1};
};

class ControllerCompletedHandler final
    : public ComCallbackBase<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler> {
public:
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT result, ICoreWebView2Controller* controller) override
    {
        if (FAILED(result) || !controller) {
            g_fallbackReason = L"Failed to create WebView2 controller.";
            if (g_hwnd) PostMessageW(g_hwnd, WM_APP_FALLBACK_BROWSER, 0, 0);
            return result;
        }
        g_controller = controller;
        g_controller->AddRef();
        g_controller->get_CoreWebView2(&g_webview);

        if (g_webview) {
            ICoreWebView2Settings* settings = nullptr;
            if (SUCCEEDED(g_webview->get_Settings(&settings)) && settings) {
                settings->put_AreDefaultContextMenusEnabled(FALSE);
                settings->put_IsStatusBarEnabled(FALSE);
                settings->Release();
            }
            g_webview->Navigate(g_initialUrl.c_str());
        }

        RECT bounds{};
        GetClientRect(g_hwnd, &bounds);
        g_controller->put_Bounds(bounds);
        g_controller->put_IsVisible(TRUE);
        return S_OK;
    }
};

class EnvironmentCompletedHandler final
    : public ComCallbackBase<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler> {
public:
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT result, ICoreWebView2Environment* env) override
    {
        if (FAILED(result) || !env) {
            g_fallbackReason = L"WebView2 environment initialization failed.";
            if (g_hwnd) PostMessageW(g_hwnd, WM_APP_FALLBACK_BROWSER, 0, 0);
            return result;
        }
        auto* ctrlHandler = new ControllerCompletedHandler();
        env->CreateCoreWebView2Controller(g_hwnd, ctrlHandler);
        ctrlHandler->Release();
        return S_OK;
    }
};

void applyDarkTitlebar(HWND hwnd)
{
    const BOOL darkMode = TRUE;
    const COLORREF captionColor = 0x001b1715; // #15171b (0x00BBGGRR)
    const COLORREF textColor    = 0x00dce7ec; // #ece7dc (0x00BBGGRR)
    DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &darkMode, sizeof(darkMode));
    DwmSetWindowAttribute(hwnd, 35 /* DWMWA_CAPTION_COLOR */, &captionColor, sizeof(captionColor));
    DwmSetWindowAttribute(hwnd, 36 /* DWMWA_TEXT_COLOR */, &textColor, sizeof(textColor));
}

LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_APP_FALLBACK_BROWSER:
        switchToFallbackUi(hwnd, reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(hwnd, GWLP_HINSTANCE)));
        return 0;
    case WM_CTLCOLORSTATIC: {
        HDC hdc = reinterpret_cast<HDC>(wp);
        SetTextColor(hdc, RGB(236, 231, 220));
        SetBkColor(hdc, RGB(19, 21, 24));
        return reinterpret_cast<LRESULT>(g_bgBrush);
    }
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case kCtrlOpenBrowser:
            openUrlInSystemBrowser(hwnd);
            return 0;
        case kCtrlCopyUrl:
            copyUrlToClipboard(hwnd);
            return 0;
        case kCtrlQuit:
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
            return 0;
        default:
            break;
        }
        break;
    case WM_SIZE:
        if (g_controller) {
            RECT bounds{};
            GetClientRect(hwnd, &bounds);
            g_controller->put_Bounds(bounds);
        }
        return 0;
    case WM_DESTROY:
        if (g_webview) {
            g_webview->Release();
            g_webview = nullptr;
        }
        if (g_controller) {
            g_controller->Close();
            g_controller->Release();
            g_controller = nullptr;
        }
        if (g_uiFont) {
            DeleteObject(g_uiFont);
            g_uiFont = nullptr;
        }
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int runWindow(HINSTANCE hInstance, uint16_t serverPort, bool forceSystemBrowser)
{
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    g_fallbackMode = false;
    g_fallbackReason.clear();

    wchar_t urlBuf[64]{};
    std::swprintf(urlBuf, _countof(urlBuf), L"http://127.0.0.1:%u/", static_cast<unsigned>(serverPort));
    g_initialUrl = urlBuf;

    const bool useWebView2 = !forceSystemBrowser && probeWebView2Runtime(g_fallbackReason);

    constexpr wchar_t kClassName[] = L"GRML_LauncherWindowClass";
    HICON hIconBig = static_cast<HICON>(LoadImageW(
        hInstance, MAKEINTRESOURCEW(IDI_ICON1), IMAGE_ICON, 48, 48, LR_DEFAULTCOLOR));
    HICON hIconSmall = static_cast<HICON>(LoadImageW(
        hInstance, MAKEINTRESOURCEW(IDI_ICON1), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR));

    g_bgBrush = CreateSolidBrush(RGB(19, 21, 24));

    WNDCLASSEXW wc{};
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = wndProc;
    wc.hInstance     = hInstance;
    wc.hIcon         = hIconBig;
    wc.hIconSm       = hIconSmall;
    wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = g_bgBrush;
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);

    const int width  = useWebView2 ? 1240 : 500;
    const int height = useWebView2 ? 780  : 225;
    const DWORD style = useWebView2
        ? WS_OVERLAPPEDWINDOW
        : (WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX);
    const int sw     = GetSystemMetrics(SM_CXSCREEN);
    const int sh     = GetSystemMetrics(SM_CYSCREEN);
    const int x      = (sw > width) ? (sw - width) / 2 : CW_USEDEFAULT;
    const int y      = (sh > height) ? (sh - height) / 2 : CW_USEDEFAULT;

    g_hwnd = CreateWindowExW(
        0,
        kClassName,
        L"Glorious Republic Mod Loader (GRML)",
        style,
        x, y, width, height,
        nullptr, nullptr, hInstance, nullptr);
    if (!g_hwnd) {
        CoUninitialize();
        return 1;
    }

    if (hIconBig) SendMessageW(g_hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(hIconBig));
    if (hIconSmall) SendMessageW(g_hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(hIconSmall));
    applyDarkTitlebar(g_hwnd);

    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);

    if (useWebView2) {
        const std::filesystem::path wv2UserData = grml::getAppDataDir() / L"WebView2";
        auto* envHandler = new EnvironmentCompletedHandler();
        const HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
            nullptr, wv2UserData.c_str(), nullptr, envHandler);
        envHandler->Release();
        if (FAILED(hr)) {
            g_fallbackReason = L"CreateCoreWebView2EnvironmentWithOptions failed.";
            switchToFallbackUi(g_hwnd, hInstance);
        }
    } else {
        switchToFallbackUi(g_hwnd, hInstance);
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!g_fallbackMode || !IsDialogMessageW(g_hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    CoUninitialize();
    return static_cast<int>(msg.wParam);
}

} // namespace grml::webview_host