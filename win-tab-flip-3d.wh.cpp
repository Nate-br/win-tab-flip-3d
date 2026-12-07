// ==WindhawkMod==
// @id              win-tab-flip-3d
// @name            Win+Tab Flip 3D
// @description     Replaces Win+Tab with a hardware-accelerated 3D virtual desktop switcher (iTab / Cover Flow / Flip 3D / Carousel / Grid) with live desktop backdrop, cached snapshots, and create/close controls
// @version         1.0.0
// @author          mr.p4rr0t (Nate-br)
// @github          https://github.com/Nate-br
// @homepage        https://github.com/Nate-br/win-tab-flip-3d
// @include         windhawk.exe
// @compilerOptions -ld3d11 -ldxgi -ld2d1 -ldwrite -ldcomp -ld3dcompiler_47 -ldwmapi -lole32 -loleaut32 -luuid -lwindowscodecs -lshcore -lshell32 -lgdi32 -luser32
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# Win+Tab Flip 3D

Replaces **Win+Tab** with a smooth 3D virtual desktop switcher modeled after
**Alt+Tab Flip 3D**, while keeping **Alt+Tab** untouched for window switching.

Because Windows cloaks inactive virtual desktops so they cannot be captured
simultaneously, this mod captures a live snapshot of your current desktop when
you open **Win+Tab** (and caches snapshots of desktops as you visit or use
them), and displays open app icons/titles on every desktop card.

## Controls
* **Win+Tab**: Open switcher (or next desktop while held)
* **Win+Shift+Tab**: Previous desktop
* **Arrow keys / Mouse wheel**: Browse desktops
* **Click a card**: Focus it (click the centered card to switch immediately)
* **Enter / Space / 1–9**: Switch to selected (or numbered) desktop
* **N / "+ New Desktop" card**: Create and switch to a new virtual desktop
* **Delete / Backspace / "×" button**: Close a desktop (when more than 1 exists)
* **Shift+Delete / Shift+Backspace / "Close others" button**: Close all desktops except the selected one
* **Esc / Click outside / Win+Tab**: Cancel and close
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- style: itab
  $name: Animation style
  $options:
  - itab: iTab (Cover Flow on glossy floor)
  - coverflow: Cover Flow
  - flip3d: Flip 3D stack
  - carousel: Carousel
  - grid: Grid (Mission Control)
- background: desktop
  $name: Background
  $options:
  - desktop: Live desktop (animated wallpapers)
  - dim: Dim only
  - solid: Dark solid
- dimOpacity: 25
  $name: Background dimming (%)
- releaseWinToSwitch: false
  $name: Release Win key to switch immediately
  $description: >-
    When off, tapping Win+Tab keeps the switcher open like Task View (holding
    Win and pressing Tab 2+ times still switches on release). When on, releasing
    Win always switches immediately.
- animateDesktopSwitch: true
  $name: Animate Windows virtual desktop switch
- cacheIntervalMs: 5000
  $name: Background snapshot refresh interval (ms)
  $description: How often to refresh the current desktop snapshot when multiple desktops exist (0 to capture only on Win+Tab / switch)
- maxRefreshRate: 0
  $name: Frame rate limit (0 = screen refresh rate)
*/
// ==/WindhawkModSettings==

#include <windhawk_utils.h>

#include <d2d1_1.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dcomp.h>
#include <dwmapi.h>
#include <dwrite.h>
#include <dxgi1_2.h>
#include <dxgi1_3.h>
#include <objectarray.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <wincodec.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#ifndef DWMWA_CLOAKED
#define DWMWA_CLOAKED 14
#endif

namespace {

template <typename T>
void SafeRelease(T*& p) {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

struct GuidHash {
    size_t operator()(const GUID& g) const noexcept {
        const uint64_t* p = reinterpret_cast<const uint64_t*>(&g);
        return std::hash<uint64_t>{}(p[0]) ^ (std::hash<uint64_t>{}(p[1]) * 0x9e3779b97f4a7c15ULL);
    }
};

struct GuidEq {
    bool operator()(const GUID& a, const GUID& b) const noexcept {
        return IsEqualGUID(a, b) != FALSE;
    }
};

template <typename T>
T GetVTableFn(void* iface, int slot) {
    void** vtable = *reinterpret_cast<void***>(iface);
    return reinterpret_cast<T>(vtable[slot]);
}

// ============================================================================
// COM definitions for Windows 11 Virtual Desktops (Build 22621..26999+)
// ============================================================================
static const CLSID kCLSID_ImmersiveShell = {
    0xC2F03A33, 0x21F5, 0x47FA, {0xB4, 0xBB, 0x15, 0x63, 0x62, 0xA2, 0xF2, 0x39}};
static const CLSID kCLSID_VirtualDesktopManagerInternal = {
    0xC5E0CDCA, 0x7B6E, 0x41B2, {0x9F, 0xC4, 0xD9, 0x39, 0x75, 0xCC, 0x46, 0x7B}};

// 24H2 / 25H2 / 26xxx (Build 26100+) & 23H2 .3085+
static const IID kIID_IVirtualDesktopManagerInternal_26100 = {
    0x53F5CA0B, 0x158F, 0x4124, {0x90, 0x0C, 0x05, 0x71, 0x58, 0x06, 0x0B, 0x27}};
// Older 22621/22631 fallback
static const IID kIID_IVirtualDesktopManagerInternal_22621 = {
    0xA3175F2D, 0x239C, 0x4BD2, {0x8A, 0xA0, 0xEE, 0xBA, 0x8B, 0x0B, 0x13, 0x8E}};

static const IID kIID_IVirtualDesktop_Win11 = {
    0x3F07F4BE, 0xB107, 0x441A, {0xAF, 0x0F, 0x39, 0xD8, 0x25, 0x29, 0x07, 0x2C}};

struct IVirtualDesktop : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE IsViewVisible(IUnknown* view, BOOL* visible) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetId(GUID* id) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetName(void** hstringName) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetWallpaperPath(void** hstringPath) = 0;
    virtual HRESULT STDMETHODCALLTYPE IsRemote(BOOL* remote) = 0;
};

struct IVirtualDesktopManagerInternal : public IUnknown {};

using PFN_WindowsGetStringRawBuffer = PCWSTR(WINAPI*)(void* hstring, UINT32* length);
using PFN_WindowsDeleteString = HRESULT(WINAPI*)(void* hstring);

PFN_WindowsGetStringRawBuffer g_pWindowsGetStringRawBuffer = nullptr;
PFN_WindowsDeleteString g_pWindowsDeleteString = nullptr;

std::wstring ConsumeHString(void* hstr) {
    std::wstring out;
    if (!hstr) return out;
    if (g_pWindowsGetStringRawBuffer) {
        UINT32 len = 0;
        PCWSTR raw = g_pWindowsGetStringRawBuffer(hstr, &len);
        if (raw && len > 0) {
            out.assign(raw, len);
        }
    }
    if (g_pWindowsDeleteString) {
        g_pWindowsDeleteString(hstr);
    }
    return out;
}

DWORD GetWindowsBuild() {
    using RtlGetVersion_t = LONG(WINAPI*)(PRTL_OSVERSIONINFOW);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    auto fn = ntdll ? reinterpret_cast<RtlGetVersion_t>(GetProcAddress(ntdll, "RtlGetVersion")) : nullptr;
    RTL_OSVERSIONINFOW info = {sizeof(info)};
    return (fn && fn(&info) == 0) ? info.dwBuildNumber : 0;
}

// ============================================================================
// Settings & Style Enums
// ============================================================================
enum class SwitcherStyle {
    ITab,
    CoverFlow,
    Flip3D,
    Carousel,
    Grid,
};

enum class BackdropMode {
    Desktop,
    Dim,
    Solid,
};

struct ModSettings {
    SwitcherStyle style = SwitcherStyle::ITab;
    BackdropMode background = BackdropMode::Desktop;
    int dimOpacity = 25;
    bool releaseWinToSwitch = false;
    bool animateDesktopSwitch = true;
    int cacheIntervalMs = 5000;
    int maxRefreshRate = 0;
};

ModSettings LoadSettings() {
    ModSettings s;
    auto styleStr = WindhawkUtils::StringSetting::make(L"style");
    if (wcscmp(styleStr, L"coverflow") == 0) s.style = SwitcherStyle::CoverFlow;
    else if (wcscmp(styleStr, L"flip3d") == 0) s.style = SwitcherStyle::Flip3D;
    else if (wcscmp(styleStr, L"carousel") == 0) s.style = SwitcherStyle::Carousel;
    else if (wcscmp(styleStr, L"grid") == 0) s.style = SwitcherStyle::Grid;
    else s.style = SwitcherStyle::ITab;

    auto bgStr = WindhawkUtils::StringSetting::make(L"background");
    if (wcscmp(bgStr, L"dim") == 0) s.background = BackdropMode::Dim;
    else if (wcscmp(bgStr, L"solid") == 0) s.background = BackdropMode::Solid;
    else s.background = BackdropMode::Desktop;

    s.dimOpacity = std::clamp(Wh_GetIntSetting(L"dimOpacity"), 0, 90);
    s.releaseWinToSwitch = Wh_GetIntSetting(L"releaseWinToSwitch") != 0;
    s.animateDesktopSwitch = Wh_GetIntSetting(L"animateDesktopSwitch") != 0;
    s.cacheIntervalMs = std::clamp(Wh_GetIntSetting(L"cacheIntervalMs"), 0, 60000);
    s.maxRefreshRate = std::clamp(Wh_GetIntSetting(L"maxRefreshRate"), 0, 360);
    return s;
}

// ============================================================================
// Virtual Desktop Controller
// ============================================================================
struct DesktopWindowInfo {
    HWND hwnd = nullptr;
    std::wstring title;
    HICON hIcon = nullptr;
};

struct VirtualDesktopEntry {
    GUID id = {};
    int index = 0;
    std::wstring name;
    std::wstring wallpaperPath;
    bool isCurrent = false;
    std::vector<DesktopWindowInfo> windows;
};

class VirtualDesktopController {
public:
    ~VirtualDesktopController() { Cleanup(); }

    bool EnsureInit() {
        if (m_internal && m_manager) return true;
        Cleanup();

        HRESULT hr = CoCreateInstance(kCLSID_ImmersiveShell, nullptr, CLSCTX_LOCAL_SERVER,
                                      IID_IServiceProvider, reinterpret_cast<void**>(&m_serviceProvider));
        if (FAILED(hr) || !m_serviceProvider) {
            Wh_Log(L"ImmersiveShell failed: 0x%08X", hr);
            return false;
        }

        hr = m_serviceProvider->QueryService(kCLSID_VirtualDesktopManagerInternal,
                                             kIID_IVirtualDesktopManagerInternal_26100,
                                             reinterpret_cast<void**>(&m_internal));
        if (FAILED(hr) || !m_internal) {
            hr = m_serviceProvider->QueryService(kCLSID_VirtualDesktopManagerInternal,
                                                 kIID_IVirtualDesktopManagerInternal_22621,
                                                 reinterpret_cast<void**>(&m_internal));
            m_is24H2 = false;
        } else {
            m_is24H2 = (GetWindowsBuild() >= 26100 && GetWindowsBuild() < 27000);
        }

        if (FAILED(hr) || !m_internal) {
            Wh_Log(L"VirtualDesktopManagerInternal failed: 0x%08X", hr);
            Cleanup();
            return false;
        }

        hr = CoCreateInstance(CLSID_VirtualDesktopManager, nullptr, CLSCTX_INPROC_SERVER,
                              IID_IVirtualDesktopManager, reinterpret_cast<void**>(&m_manager));
        if (FAILED(hr) || !m_manager) {
            Wh_Log(L"VirtualDesktopManager failed: 0x%08X", hr);
            Cleanup();
            return false;
        }

        return true;
    }

    void Cleanup() {
        SafeRelease(m_manager);
        SafeRelease(m_internal);
        SafeRelease(m_serviceProvider);
    }

    bool GetDesktopCount(UINT& outCount) {
        outCount = 0;
        if (!EnsureInit()) return false;
        auto fn = GetVTableFn<HRESULT(STDMETHODCALLTYPE*)(void*, UINT*)>(m_internal, 3);
        HRESULT hr = fn(m_internal, &outCount);
        if (hr == RPC_E_DISCONNECTED || hr == HRESULT_FROM_WIN32(RPC_S_SERVER_UNAVAILABLE)) {
            Cleanup();
            if (!EnsureInit()) return false;
            fn = GetVTableFn<HRESULT(STDMETHODCALLTYPE*)(void*, UINT*)>(m_internal, 3);
            hr = fn(m_internal, &outCount);
        }
        return SUCCEEDED(hr);
    }

    bool GetDesktopIds(std::vector<GUID>& outIds) {
        outIds.clear();
        if (!EnsureInit()) return false;
        auto fnGetDesktops = GetVTableFn<HRESULT(STDMETHODCALLTYPE*)(void*, IObjectArray**)>(m_internal, 7);
        IObjectArray* arr = nullptr;
        HRESULT hr = fnGetDesktops(m_internal, &arr);
        if (FAILED(hr) || !arr) {
            Cleanup();
            if (!EnsureInit()) return false;
            fnGetDesktops = GetVTableFn<HRESULT(STDMETHODCALLTYPE*)(void*, IObjectArray**)>(m_internal, 7);
            hr = fnGetDesktops(m_internal, &arr);
            if (FAILED(hr) || !arr) return false;
        }
        UINT count = 0;
        arr->GetCount(&count);
        outIds.reserve(count);
        for (UINT i = 0; i < count; ++i) {
            IVirtualDesktop* vd = nullptr;
            if (SUCCEEDED(arr->GetAt(i, kIID_IVirtualDesktop_Win11, reinterpret_cast<void**>(&vd))) && vd) {
                GUID id = {};
                if (SUCCEEDED(vd->GetId(&id))) outIds.push_back(id);
                vd->Release();
            }
        }
        arr->Release();
        return !outIds.empty();
    }

    bool GetCurrentDesktopId(GUID& outId) {
        if (!EnsureInit()) return false;
        auto fn = GetVTableFn<HRESULT(STDMETHODCALLTYPE*)(void*, IVirtualDesktop**)>(m_internal, 6);
        IVirtualDesktop* cur = nullptr;
        HRESULT hr = fn(m_internal, &cur);
        if (hr == RPC_E_DISCONNECTED || hr == HRESULT_FROM_WIN32(RPC_S_SERVER_UNAVAILABLE)) {
            Cleanup();
            if (!EnsureInit()) return false;
            fn = GetVTableFn<HRESULT(STDMETHODCALLTYPE*)(void*, IVirtualDesktop**)>(m_internal, 6);
            hr = fn(m_internal, &cur);
        }
        if (FAILED(hr) || !cur) return false;
        hr = cur->GetId(&outId);
        cur->Release();
        return SUCCEEDED(hr);
    }

    bool EnumerateDesktops(std::vector<VirtualDesktopEntry>& outList, int& outCurrentIdx) {
        outList.clear();
        outCurrentIdx = 0;
        if (!EnsureInit()) return false;

        GUID currentId = {};
        GetCurrentDesktopId(currentId);

        auto fnGetDesktops = GetVTableFn<HRESULT(STDMETHODCALLTYPE*)(void*, IObjectArray**)>(m_internal, 7);
        IObjectArray* arr = nullptr;
        HRESULT hr = fnGetDesktops(m_internal, &arr);
        if (FAILED(hr) || !arr) {
            Cleanup();
            if (!EnsureInit()) return false;
            fnGetDesktops = GetVTableFn<HRESULT(STDMETHODCALLTYPE*)(void*, IObjectArray**)>(m_internal, 7);
            hr = fnGetDesktops(m_internal, &arr);
            if (FAILED(hr) || !arr) return false;
        }

        UINT count = 0;
        arr->GetCount(&count);
        for (UINT i = 0; i < count; ++i) {
            IVirtualDesktop* vd = nullptr;
            if (SUCCEEDED(arr->GetAt(i, kIID_IVirtualDesktop_Win11, reinterpret_cast<void**>(&vd))) && vd) {
                VirtualDesktopEntry entry;
                entry.index = static_cast<int>(i);
                vd->GetId(&entry.id);
                void* hName = nullptr;
                if (SUCCEEDED(vd->GetName(&hName))) {
                    entry.name = ConsumeHString(hName);
                }
                if (entry.name.empty()) {
                    entry.name = L"Desktop " + std::to_wstring(i + 1);
                }
                void* hWall = nullptr;
                if (SUCCEEDED(vd->GetWallpaperPath(&hWall))) {
                    entry.wallpaperPath = ConsumeHString(hWall);
                }
                entry.isCurrent = IsEqualGUID(entry.id, currentId) != FALSE;
                if (entry.isCurrent) outCurrentIdx = static_cast<int>(i);
                outList.push_back(std::move(entry));
                vd->Release();
            }
        }
        arr->Release();

        if (outList.empty()) return false;

        // Collect visible top-level windows per desktop
        struct EnumCtx {
            IVirtualDesktopManager* mgr;
            std::vector<VirtualDesktopEntry>* list;
        } ctx{m_manager, &outList};

        EnumWindows([](HWND hwnd, LPARAM lParam) WINAPI -> BOOL {
            auto* c = reinterpret_cast<EnumCtx*>(lParam);
            if (!IsWindowVisible(hwnd)) return TRUE;
            LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
            LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
            if (style & WS_CHILD) return TRUE;
            if (exStyle & WS_EX_TOOLWINDOW) return TRUE;
            if (GetAncestor(hwnd, GA_ROOTOWNER) != hwnd && !(exStyle & WS_EX_APPWINDOW)) return TRUE;

            // Skip hidden UWP cloaked frames except virtual-desktop cloaks:
            // On another virtual desktop, DWMWA_CLOAKED == DWM_CLOAKED_SHELL (2).
            DWORD cloaked = 0;
            if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked)))) {
                if (cloaked != 0 && cloaked != 2) return TRUE;
            }

            WCHAR cls[64] = {};
            GetClassNameW(hwnd, cls, 64);
            if (_wcsicmp(cls, L"Progman") == 0 || _wcsicmp(cls, L"WorkerW") == 0 ||
                _wcsicmp(cls, L"Shell_TrayWnd") == 0 || _wcsicmp(cls, L"Shell_SecondaryTrayWnd") == 0 ||
                _wcsicmp(cls, L"Windows.UI.Core.CoreWindow") == 0) {
                return TRUE;
            }

            int len = GetWindowTextLengthW(hwnd);
            if (len <= 0) return TRUE;
            std::wstring title(len, L'\0');
            GetWindowTextW(hwnd, title.data(), len + 1);

            GUID winDesk = {};
            if (FAILED(c->mgr->GetWindowDesktopId(hwnd, &winDesk)) || IsEqualGUID(winDesk, GUID_NULL)) {
                return TRUE;
            }

            HICON hIcon = nullptr;
            DWORD_PTR res = 0;
            if (SendMessageTimeoutW(hwnd, WM_GETICON, ICON_BIG, 0, SMTO_ABORTIFHUNG, 15, &res) && res) {
                hIcon = reinterpret_cast<HICON>(res);
            } else if (SendMessageTimeoutW(hwnd, WM_GETICON, ICON_SMALL2, 0, SMTO_ABORTIFHUNG, 15, &res) && res) {
                hIcon = reinterpret_cast<HICON>(res);
            } else {
                hIcon = reinterpret_cast<HICON>(GetClassLongPtrW(hwnd, GCLP_HICON));
                if (!hIcon) hIcon = reinterpret_cast<HICON>(GetClassLongPtrW(hwnd, GCLP_HICONSM));
            }

            for (auto& d : *c->list) {
                if (IsEqualGUID(d.id, winDesk)) {
                    d.windows.push_back({hwnd, std::move(title), hIcon});
                    break;
                }
            }
            return TRUE;
        }, reinterpret_cast<LPARAM>(&ctx));

        return true;
    }

    bool SwitchToIndex(int index, bool animate) {
        if (!EnsureInit()) return false;
        auto fnGetDesktops = GetVTableFn<HRESULT(STDMETHODCALLTYPE*)(void*, IObjectArray**)>(m_internal, 7);
        IObjectArray* arr = nullptr;
        if (FAILED(fnGetDesktops(m_internal, &arr)) || !arr) return false;

        UINT count = 0;
        arr->GetCount(&count);
        bool ok = false;
        if (index >= 0 && static_cast<UINT>(index) < count) {
            IVirtualDesktop* vd = nullptr;
            if (SUCCEEDED(arr->GetAt(index, kIID_IVirtualDesktop_Win11, reinterpret_cast<void**>(&vd))) && vd) {
                int slot = (animate && m_is24H2) ? 22 : 9;
                auto fnSwitch = GetVTableFn<HRESULT(STDMETHODCALLTYPE*)(void*, IVirtualDesktop*)>(m_internal, slot);
                HRESULT hr = fnSwitch(m_internal, vd);
                if (SUCCEEDED(hr) && slot == 22) {
                    auto fnWait = GetVTableFn<HRESULT(STDMETHODCALLTYPE*)(void*)>(m_internal, 24);
                    fnWait(m_internal);
                }
                ok = SUCCEEDED(hr);
                vd->Release();
            }
        }
        arr->Release();
        return ok;
    }

    bool CreateDesktopAndSwitch(bool animate) {
        if (!EnsureInit()) return false;
        int createSlot = m_is24H2 ? 11 : 10;
        auto fnCreate = GetVTableFn<HRESULT(STDMETHODCALLTYPE*)(void*, IVirtualDesktop**)>(m_internal, createSlot);
        IVirtualDesktop* created = nullptr;
        HRESULT hr = fnCreate(m_internal, &created);
        if (FAILED(hr) || !created) {
            Wh_Log(L"CreateDesktop failed: 0x%08X", hr);
            return false;
        }
        int slot = (animate && m_is24H2) ? 22 : 9;
        auto fnSwitch = GetVTableFn<HRESULT(STDMETHODCALLTYPE*)(void*, IVirtualDesktop*)>(m_internal, slot);
        fnSwitch(m_internal, created);
        if (slot == 22) {
            auto fnWait = GetVTableFn<HRESULT(STDMETHODCALLTYPE*)(void*)>(m_internal, 24);
            fnWait(m_internal);
        }
        created->Release();
        return true;
    }

    bool RemoveDesktopByIndex(int index) {
        if (!EnsureInit()) return false;
        auto fnGetDesktops = GetVTableFn<HRESULT(STDMETHODCALLTYPE*)(void*, IObjectArray**)>(m_internal, 7);
        IObjectArray* arr = nullptr;
        if (FAILED(fnGetDesktops(m_internal, &arr)) || !arr) return false;

        UINT count = 0;
        arr->GetCount(&count);
        if (count <= 1 || index < 0 || static_cast<UINT>(index) >= count) {
            arr->Release();
            return false;
        }

        int fallbackIdx = (index > 0) ? (index - 1) : 1;
        IVirtualDesktop* target = nullptr;
        IVirtualDesktop* fallback = nullptr;
        arr->GetAt(index, kIID_IVirtualDesktop_Win11, reinterpret_cast<void**>(&target));
        arr->GetAt(fallbackIdx, kIID_IVirtualDesktop_Win11, reinterpret_cast<void**>(&fallback));
        arr->Release();

        bool ok = false;
        if (target && fallback) {
            int removeSlot = m_is24H2 ? 13 : 12;
            auto fnRemove = GetVTableFn<HRESULT(STDMETHODCALLTYPE*)(void*, IVirtualDesktop*, IVirtualDesktop*)>(m_internal, removeSlot);
            HRESULT hr = fnRemove(m_internal, target, fallback);
            ok = SUCCEEDED(hr);
            if (!ok) Wh_Log(L"RemoveDesktop failed: 0x%08X", hr);
        }
        SafeRelease(target);
        SafeRelease(fallback);
        return ok;
    }

    bool RemoveAllExceptIndex(int keepIndex, bool animate) {
        if (!EnsureInit()) return false;
        auto fnGetDesktops = GetVTableFn<HRESULT(STDMETHODCALLTYPE*)(void*, IObjectArray**)>(m_internal, 7);
        IObjectArray* arr = nullptr;
        if (FAILED(fnGetDesktops(m_internal, &arr)) || !arr) return false;

        UINT count = 0;
        arr->GetCount(&count);
        if (count <= 1 || keepIndex < 0 || static_cast<UINT>(keepIndex) >= count) {
            arr->Release();
            return false;
        }

        IVirtualDesktop* keep = nullptr;
        if (FAILED(arr->GetAt(keepIndex, kIID_IVirtualDesktop_Win11, reinterpret_cast<void**>(&keep))) || !keep) {
            arr->Release();
            return false;
        }

        std::vector<IVirtualDesktop*> others;
        for (UINT i = 0; i < count; ++i) {
            if (static_cast<int>(i) == keepIndex) continue;
            IVirtualDesktop* d = nullptr;
            if (SUCCEEDED(arr->GetAt(i, kIID_IVirtualDesktop_Win11, reinterpret_cast<void**>(&d))) && d) {
                others.push_back(d);
            }
        }
        arr->Release();

        // Switch to the kept desktop first so it becomes active before others are removed
        int swSlot = (animate && m_is24H2) ? 22 : 9;
        auto fnSwitch = GetVTableFn<HRESULT(STDMETHODCALLTYPE*)(void*, IVirtualDesktop*)>(m_internal, swSlot);
        fnSwitch(m_internal, keep);
        if (swSlot == 22) {
            auto fnWait = GetVTableFn<HRESULT(STDMETHODCALLTYPE*)(void*)>(m_internal, 24);
            fnWait(m_internal);
        }

        int removeSlot = m_is24H2 ? 13 : 12;
        auto fnRemove = GetVTableFn<HRESULT(STDMETHODCALLTYPE*)(void*, IVirtualDesktop*, IVirtualDesktop*)>(m_internal, removeSlot);
        bool anyRemoved = false;
        for (IVirtualDesktop* other : others) {
            if (SUCCEEDED(fnRemove(m_internal, other, keep))) {
                anyRemoved = true;
            }
            other->Release();
        }
        keep->Release();
        return anyRemoved;
    }

private:
    IServiceProvider* m_serviceProvider = nullptr;
    IVirtualDesktopManagerInternal* m_internal = nullptr;
    IVirtualDesktopManager* m_manager = nullptr;
    bool m_is24H2 = false;
};

// ============================================================================
// 3D Math & HLSL Shaders
// ============================================================================
struct Vec3 { float x, y, z; };
struct Mat4 {
    float m[4][4];
    static Mat4 Identity() {
        Mat4 r{};
        r.m[0][0] = r.m[1][1] = r.m[2][2] = r.m[3][3] = 1.0f;
        return r;
    }
};

Mat4 Mul(const Mat4& a, const Mat4& b) {
    Mat4 r{};
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            for (int k = 0; k < 4; ++k)
                r.m[i][j] += a.m[i][k] * b.m[k][j];
    return r;
}

Mat4 Translate(float x, float y, float z) {
    Mat4 r = Mat4::Identity();
    r.m[3][0] = x; r.m[3][1] = y; r.m[3][2] = z;
    return r;
}

Mat4 Scale(float x, float y, float z) {
    Mat4 r{};
    r.m[0][0] = x; r.m[1][1] = y; r.m[2][2] = z; r.m[3][3] = 1.0f;
    return r;
}

Mat4 RotateY(float rad) {
    Mat4 r = Mat4::Identity();
    float c = cosf(rad), s = sinf(rad);
    r.m[0][0] = c;  r.m[0][2] = s;
    r.m[2][0] = -s; r.m[2][2] = c;
    return r;
}

Mat4 RotateX(float rad) {
    Mat4 r = Mat4::Identity();
    float c = cosf(rad), s = sinf(rad);
    r.m[1][1] = c;  r.m[1][2] = s;
    r.m[2][1] = -s; r.m[2][2] = c;
    return r;
}

Mat4 PerspectiveLH(float fovYRad, float aspect, float zn, float zf) {
    Mat4 r{};
    float ys = 1.0f / tanf(fovYRad * 0.5f);
    float xs = ys / aspect;
    r.m[0][0] = xs;
    r.m[1][1] = ys;
    r.m[2][2] = zf / (zf - zn);
    r.m[2][3] = 1.0f;
    r.m[3][2] = (-zn * zf) / (zf - zn);
    return r;
}

Mat4 FocalPerspective(float width, float height, float focal, float zn, float zf) {
    Mat4 r{};
    r.m[0][0] = focal / (width * 0.5f);
    r.m[1][1] = focal / (height * 0.5f);
    r.m[2][2] = zf / (zf - zn);
    r.m[2][3] = 1.0f;
    r.m[3][2] = (-zn * zf) / (zf - zn);
    return r;
}

struct Vertex {
    float x, y, z;
    float u, v;
};

struct CardCB {
    Mat4 mvp;
    float tint[4];      // rgb, alpha
    float params[4];    // x=cornerRadiusNorm (<=0 disables SDF for HUD), y=isReflection, z=aspect, w=borderAlpha
};

static const char* kShaderSrc = R"(
cbuffer CardCB : register(b0) {
    row_major float4x4 uMvp;
    float4 uTint;
    float4 uParams;
};

struct VSIn {
    float3 pos : POSITION;
    float2 uv  : TEXCOORD0;
};

struct VSOut {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

VSOut VSMain(VSIn input) {
    VSOut o;
    o.pos = mul(float4(input.pos, 1.0f), uMvp);
    o.uv = input.uv;
    return o;
}

Texture2D gTex : register(t0);
SamplerState gSamp : register(s0);

float RoundedBoxSDF(float2 p, float2 b, float r) {
    float2 q = abs(p) - b + r;
    return length(max(q, 0.0f)) + min(max(q.x, q.y), 0.0f) - r;
}

float4 PSMain(VSOut input) : SV_TARGET {
    float4 tex = gTex.Sample(gSamp, input.uv);
    if (uParams.x <= 0.0f) {
        // 2D premultiplied HUD pass (caption + iTab scrollbar)
        return float4(tex.rgb * uTint.a, tex.a * uTint.a);
    }

    float aspect = max(uParams.z, 0.2f);
    float2 halfSize = float2(aspect * 0.5f, 0.5f);
    float2 p = (input.uv - 0.5f) * float2(aspect, 1.0f);
    float radius = uParams.x;
    float d = RoundedBoxSDF(p, halfSize, radius);
    float aa = 0.005f;
    float mask = 1.0f - smoothstep(-aa, aa, d);

    float fade = 1.0f;
    if (uParams.y > 0.5f) {
        // Glossy floor reflection fade matching alt-tab-flip-3d (0.42 at floor -> 0 downward)
        fade = pow(saturate(1.0f - input.uv.y * 1.55f), 1.65f) * 0.42f;
    }

    float aMul = uTint.a * mask * fade;
    // tex is premultiplied PBGRA from D2D1
    float3 col = tex.rgb * uTint.rgb * aMul;
    float alpha = tex.a * aMul;

    float border = smoothstep(-0.011f, -0.003f, d) * (1.0f - smoothstep(-0.003f, aa, d));
    col = lerp(col, float3(0.92f, 0.92f, 0.94f) * alpha, border * uParams.w);

    return float4(col, alpha);
}
)";

// ============================================================================
// Snapshot & Card Texture Cache
// ============================================================================
struct SnapshotCPU {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> bgra; // bottom-up or top-down BGRA8
    uint64_t timestampMs = 0;
};

struct CardGPU {
    ID3D11Texture2D* tex = nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    int width = 0;
    int height = 0;
    ~CardGPU() {
        SafeRelease(srv);
        SafeRelease(tex);
    }
};

struct CardScreenRect {
    float minX = 0, minY = 0, maxX = 0, maxY = 0;
    float closeMinX = 0, closeMinY = 0, closeMaxX = 0, closeMaxY = 0;
    bool valid = false;
    bool canClose = false;
    int itemIndex = -1; // desktop index or -2 for "+ New Desktop"
};

bool CaptureWindowRectBGRA(HWND hwnd, int maxW, SnapshotCPU& out) {
    if (!hwnd || !IsWindow(hwnd)) return false;
    RECT rc{};
    if (!GetWindowRect(hwnd, &rc)) return false;
    int srcW = rc.right - rc.left;
    int srcH = rc.bottom - rc.top;
    if (srcW <= 0 || srcH <= 0) return false;

    int dstW = std::min(srcW, maxW);
    int dstH = std::max(1, (srcH * dstW) / srcW);

    HDC hdcScreen = GetDC(nullptr);
    if (!hdcScreen) return false;
    HDC hdcFull = CreateCompatibleDC(hdcScreen);
    HDC hdcScaled = CreateCompatibleDC(hdcScreen);
    HBITMAP hBmpFull = CreateCompatibleBitmap(hdcScreen, srcW, srcH);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = dstW;
    bmi.bmiHeader.biHeight = -dstH;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP hBmpScaled = CreateDIBSection(hdcScreen, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);

    bool ok = false;
    if (hdcFull && hdcScaled && hBmpFull && hBmpScaled && bits) {
        HGDIOBJ old1 = SelectObject(hdcFull, hBmpFull);
        BOOL pw = PrintWindow(hwnd, hdcFull, 2 /*PW_RENDERFULLCONTENT*/);
        if (pw) {
            HGDIOBJ old2 = SelectObject(hdcScaled, hBmpScaled);
            SetStretchBltMode(hdcScaled, HALFTONE);
            SetBrushOrgEx(hdcScaled, 0, 0, nullptr);
            if (StretchBlt(hdcScaled, 0, 0, dstW, dstH, hdcFull, 0, 0, srcW, srcH, SRCCOPY)) {
                out.width = dstW;
                out.height = dstH;
                out.bgra.resize(static_cast<size_t>(dstW) * dstH * 4);
                std::memcpy(out.bgra.data(), bits, out.bgra.size());
                uint32_t nonBlack = 0;
                for (size_t i = 0; i < out.bgra.size(); i += 4) {
                    out.bgra[i + 3] = 255;
                    if (out.bgra[i] | out.bgra[i + 1] | out.bgra[i + 2]) nonBlack++;
                }
                ok = (nonBlack > 16);
            }
            SelectObject(hdcScaled, old2);
        }
        SelectObject(hdcFull, old1);
    }

    if (hBmpScaled) DeleteObject(hBmpScaled);
    if (hBmpFull) DeleteObject(hBmpFull);
    if (hdcScaled) DeleteDC(hdcScaled);
    if (hdcFull) DeleteDC(hdcFull);
    ReleaseDC(nullptr, hdcScreen);
    return ok;
}

bool CaptureMonitorBGRA(const RECT& monRect, SnapshotCPU& out) {
    int srcW = monRect.right - monRect.left;
    int srcH = monRect.bottom - monRect.top;
    if (srcW <= 0 || srcH <= 0) return false;

    int dstW = std::min(srcW, 960);
    int dstH = std::max(1, (srcH * dstW) / srcW);

    HDC hdcScreen = GetDC(nullptr);
    if (!hdcScreen) return false;
    HDC hdcMem = CreateCompatibleDC(hdcScreen);
    if (!hdcMem) {
        ReleaseDC(nullptr, hdcScreen);
        return false;
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = dstW;
    bmi.bmiHeader.biHeight = -dstH; // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP hBmp = CreateDIBSection(hdcScreen, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!hBmp || !bits) {
        if (hBmp) DeleteObject(hBmp);
        DeleteDC(hdcMem);
        ReleaseDC(nullptr, hdcScreen);
        return false;
    }

    HGDIOBJ old = SelectObject(hdcMem, hBmp);
    SetStretchBltMode(hdcMem, HALFTONE);
    SetBrushOrgEx(hdcMem, 0, 0, nullptr);
    BOOL ok = StretchBlt(hdcMem, 0, 0, dstW, dstH,
                         hdcScreen, monRect.left, monRect.top, srcW, srcH,
                         SRCCOPY | CAPTUREBLT);
    SelectObject(hdcMem, old);

    if (ok) {
        out.width = dstW;
        out.height = dstH;
        out.bgra.resize(static_cast<size_t>(dstW) * dstH * 4);
        std::memcpy(out.bgra.data(), bits, out.bgra.size());
        // Force opaque alpha
        for (size_t i = 3; i < out.bgra.size(); i += 4) {
            out.bgra[i] = 255;
        }
        out.timestampMs = GetTickCount64();
    }

    DeleteObject(hBmp);
    DeleteDC(hdcMem);
    ReleaseDC(nullptr, hdcScreen);
    return ok != FALSE;
}

// ============================================================================
// Global State & Messages
// ============================================================================
constexpr UINT WM_APP_START = WM_APP + 101;
constexpr UINT WM_APP_STEP = WM_APP + 102;
constexpr UINT WM_APP_COMMIT = WM_APP + 103;
constexpr UINT WM_APP_CANCEL = WM_APP + 104;
constexpr UINT WM_APP_RELOAD_SETTINGS = WM_APP + 105;
constexpr UINT WM_HOOK_MASK_WIN = WM_APP + 110;
constexpr UINT_PTR kTimerCacheId = 1;
constexpr UINT_PTR kTimerAnimId = 2;

HMODULE g_module = nullptr;
std::atomic<bool> g_ready{false};
std::atomic<bool> g_open{false};
std::atomic<DWORD> g_hookThreadId{0};
HWND g_overlayWnd = nullptr;
HANDLE g_uiThread = nullptr;
HANDLE g_hookThread = nullptr;
HHOOK g_keyboardHook = nullptr;

// Track physical Win key & Tab count for tap-vs-hold behavior
std::atomic<bool> g_winHeld{false};
std::atomic<int> g_tabPressCount{0};
bool g_swallowed[256]{};

void SendDummyKeyPress() {
    INPUT inputs[2]{};
    inputs[0].type = INPUT_KEYBOARD;
    inputs[0].ki.wVk = 0xFF;
    inputs[0].ki.dwExtraInfo = 0x57543344; // 'WT3D'
    inputs[1] = inputs[0];
    inputs[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, inputs, sizeof(INPUT));
}

bool IsKeyDownAsync(int vk) {
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

LRESULT CALLBACK LowLevelKeyboardProc(int code, WPARAM wParam, LPARAM lParam) {
    if (code != HC_ACTION || !lParam) {
        return CallNextHookEx(nullptr, code, wParam, lParam);
    }

    const auto* kb = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
    if (kb->dwExtraInfo == 0x57543344) {
        return CallNextHookEx(nullptr, code, wParam, lParam);
    }

    const bool keyDown = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
    const bool injected = (kb->flags & LLKHF_INJECTED) != 0;
    const DWORD vk = kb->vkCode;

    if (!injected && (vk == VK_LWIN || vk == VK_RWIN)) {
        g_winHeld = keyDown;
        if (!keyDown && g_open.load()) {
            // Releasing Win key: commit if user pressed Tab 2+ times OR setting enabled
            PostMessageW(g_overlayWnd, WM_APP_COMMIT, 1 /*fromWinRelease*/, 0);
        }
        return CallNextHookEx(nullptr, code, wParam, lParam);
    }

    if (!g_open.load()) {
        const bool winDown = g_winHeld.load() || IsKeyDownAsync(VK_LWIN) || IsKeyDownAsync(VK_RWIN);
        const bool altDown = (kb->flags & LLKHF_ALTDOWN) != 0 || IsKeyDownAsync(VK_MENU);
        const bool ctrlDown = IsKeyDownAsync(VK_CONTROL);

        if (keyDown && vk == VK_TAB && winDown && !altDown && !ctrlDown && g_ready.load()) {
            g_tabPressCount = 1;
            g_open = true;
            std::fill(std::begin(g_swallowed), std::end(g_swallowed), false);
            g_swallowed[VK_TAB] = true;
            PostThreadMessageW(g_hookThreadId.load(), WM_HOOK_MASK_WIN, 0, 0);
            PostMessageW(g_overlayWnd, WM_APP_START, IsKeyDownAsync(VK_SHIFT) ? 1 : 0, 0);
            return 1;
        }
        if (!keyDown && vk < 256) {
            g_swallowed[vk] = false;
        }
        return CallNextHookEx(nullptr, code, wParam, lParam);
    }

    // While switcher is open:
    if (vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT ||
        vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL ||
        vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU) {
        return CallNextHookEx(nullptr, code, wParam, lParam);
    }

    if (!keyDown) {
        if (vk < 256 && g_swallowed[vk]) {
            g_swallowed[vk] = false;
            return 1;
        }
        return CallNextHookEx(nullptr, code, wParam, lParam);
    }

    if (vk < 256) g_swallowed[vk] = true;

    const bool winDown = g_winHeld.load() || IsKeyDownAsync(VK_LWIN) || IsKeyDownAsync(VK_RWIN);
    const bool shiftDown = IsKeyDownAsync(VK_SHIFT);

    if (vk == VK_TAB) {
        if (!winDown) {
            // Plain Tab/Shift+Tab navigates inside switcher
            PostMessageW(g_overlayWnd, WM_APP_STEP, shiftDown ? -1 : 1, 0);
        } else {
            g_tabPressCount.fetch_add(1);
            PostMessageW(g_overlayWnd, WM_APP_STEP, shiftDown ? -1 : 1, 0);
        }
        return 1;
    }

    switch (vk) {
        case VK_RIGHT:
        case VK_DOWN:
            PostMessageW(g_overlayWnd, WM_APP_STEP, 1, 0);
            return 1;
        case VK_LEFT:
        case VK_UP:
            PostMessageW(g_overlayWnd, WM_APP_STEP, -1, 0);
            return 1;
        case VK_ESCAPE:
            PostMessageW(g_overlayWnd, WM_APP_CANCEL, 0, 0);
            return 1;
        case VK_RETURN:
        case VK_SPACE:
            PostMessageW(g_overlayWnd, WM_APP_COMMIT, 0, 0);
            return 1;
        case 'N':
            PostMessageW(g_overlayWnd, WM_APP_STEP, 9999, 0); // create new desktop
            return 1;
        case VK_DELETE:
        case VK_BACK:
            PostMessageW(g_overlayWnd, WM_APP_STEP, shiftDown ? -9998 : -9999, 0);
            return 1;
        default:
            if (vk >= '1' && vk <= '9') {
                PostMessageW(g_overlayWnd, WM_APP_STEP, 1000 + static_cast<int>(vk - '1'), 0);
                return 1;
            }
            break;
    }

    return 1;
}

DWORD WINAPI HookThreadProc(LPVOID readyEv) {
    MSG msg;
    PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
    g_keyboardHook = SetWindowsHookExW(WH_KEYBOARD_LL, LowLevelKeyboardProc, g_module, 0);
    if (!g_keyboardHook) {
        Wh_Log(L"SetWindowsHookExW failed: %lu", GetLastError());
    }
    SetEvent(reinterpret_cast<HANDLE>(readyEv));

    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_HOOK_MASK_WIN) {
            SendDummyKeyPress();
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_keyboardHook) {
        UnhookWindowsHookEx(g_keyboardHook);
        g_keyboardHook = nullptr;
    }
    return 0;
}

// ============================================================================
// Direct3D11 + Direct2D + DirectComposition Overlay Engine
// ============================================================================
struct DesktopWindowsContext {
    std::vector<HWND> windows;
    DWORD shellProcessId = 0;
    RECT monitor{};
};

BOOL CALLBACK DesktopWindowsProc(HWND hwnd, LPARAM lParam) {
    auto* context = reinterpret_cast<DesktopWindowsContext*>(lParam);
    WCHAR className[32]{};
    DWORD processId = 0;
    RECT rect{}, part{};
    if (IsWindowVisible(hwnd) &&
        GetClassNameW(hwnd, className, ARRAYSIZE(className)) &&
        (_wcsicmp(className, L"Progman") == 0 || _wcsicmp(className, L"WorkerW") == 0) &&
        GetWindowThreadProcessId(hwnd, &processId) &&
        processId == context->shellProcessId &&
        GetWindowRect(hwnd, &rect) &&
        IntersectRect(&part, &rect, &context->monitor)) {
        context->windows.push_back(hwnd);
    }
    return TRUE;
}

class SwitcherOverlay {
public:
    bool Init(HWND hwnd, HWND backdropHwnd) {
        m_hwnd = hwnd;
        m_backdrop = backdropHwnd;
        m_settings = LoadSettings();
        if (!InitD2D() || !InitD3D()) return false;
        return true;
    }

    void ReloadSettings() {
        m_settings = LoadSettings();
        UpdateCacheTimer();
    }

    void UpdateCacheTimer() {
        if (!m_hwnd) return;
        KillTimer(m_hwnd, kTimerCacheId);
        if (m_settings.cacheIntervalMs > 0) {
            SetTimer(m_hwnd, kTimerCacheId, static_cast<UINT>(m_settings.cacheIntervalMs), nullptr);
        }
    }

    void OnCacheTimer() {
        if (g_open.load()) return;

        UINT deskCount = 0;
        if (!m_vd.GetDesktopCount(deskCount) || deskCount == 0) return;

        GUID curId = {};
        if (!m_vd.GetCurrentDesktopId(curId)) return;

        if (m_snapshots.size() > deskCount) {
            std::vector<GUID> ids;
            if (m_vd.GetDesktopIds(ids)) {
                PruneSnapshotIds(ids);
            }
        }

        // Single desktop only needs 1 initial snapshot; Open() refreshes on Win+Tab.
        if (deskCount <= 1 && m_snapshots.contains(curId)) return;

        LASTINPUTINFO lii{sizeof(lii)};
        GetLastInputInfo(&lii);
        if (m_hasLastSnapInfo && IsEqualGUID(curId, m_lastSnapDesktopId) &&
            lii.dwTime == m_lastSnapInputTick) {
            return;
        }

        POINT pt{};
        GetCursorPos(&pt);
        HMONITOR hMon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{sizeof(mi)};
        if (!GetMonitorInfoW(hMon, &mi)) return;

        SnapshotCPU snap;
        if (CaptureMonitorBGRA(mi.rcMonitor, snap)) {
            m_snapshots[curId] = std::move(snap);
            m_lastSnapDesktopId = curId;
            m_lastSnapInputTick = lii.dwTime;
            m_hasLastSnapInfo = true;
        }
    }

    void Open(bool backwards) {
        m_settings = LoadSettings();

        POINT pt{};
        GetCursorPos(&pt);
        HMONITOR hMon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{sizeof(mi)};
        if (!GetMonitorInfoW(hMon, &mi)) {
            Close(false);
            return;
        }
        m_monRect = mi.rcMonitor;
        m_width = std::max<int>(1, m_monRect.right - m_monRect.left);
        m_height = std::max<int>(1, m_monRect.bottom - m_monRect.top);

        // Capture current desktop BEFORE showing the overlay window!
        GUID curId = {};
        if (m_vd.GetCurrentDesktopId(curId)) {
            SnapshotCPU snap;
            if (CaptureMonitorBGRA(m_monRect, snap)) {
                m_snapshots[curId] = std::move(snap);
                LASTINPUTINFO lii{sizeof(lii)};
                GetLastInputInfo(&lii);
                m_lastSnapDesktopId = curId;
                m_lastSnapInputTick = lii.dwTime;
                m_hasLastSnapInfo = true;
            }
        }

        if (!RefreshDesktopCards()) {
            Close(false);
            return;
        }

        int totalItems = static_cast<int>(m_desktops.size()) + 1; // +1 for "+ New Desktop" card
        int startIdx = m_currentDesktopIdx;
        if (totalItems > 1) {
            if (backwards) {
                startIdx = (m_currentDesktopIdx - 1 + static_cast<int>(m_desktops.size())) % static_cast<int>(m_desktops.size());
            }
        }
        m_selectedIndex = startIdx;
        m_scrollPos = static_cast<float>(m_currentDesktopIdx);
        m_scrollVel = 0.0f;
        m_openAnim = 0.0f;
        m_hoverItem = -1;
        m_hoverClose = -1;
        m_hoverCloseOthers = false;
        m_hudDirty = true;

        if (!EnsureSwapChainSize(m_width, m_height)) {
            Close(false);
            return;
        }

        if (m_settings.background == BackdropMode::Desktop) {
            ShowBackdrop();
        }
        SetWindowPos(m_hwnd, HWND_TOPMOST, m_monRect.left, m_monRect.top, m_width, m_height,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
        m_lastFrameQpc = NowQpc();
        RenderFrame();
        EnsureAnimTimer();
    }

    void EnsureAnimTimer() {
        if (!m_hwnd || m_animTimerRunning) return;
        UINT fps = 60;
        if (m_settings.maxRefreshRate > 0) {
            fps = static_cast<UINT>(m_settings.maxRefreshRate);
        } else {
            DEVMODEW dm{sizeof(dm)};
            if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency >= 30) {
                fps = std::min<UINT>(dm.dmDisplayFrequency, 144);
            }
        }
        SetTimer(m_hwnd, kTimerAnimId, std::max<UINT>(6, 1000 / fps), nullptr);
        m_animTimerRunning = true;
        m_lastFrameQpc = NowQpc();
    }

    void StopAnimTimer() {
        if (m_hwnd && m_animTimerRunning) {
            KillTimer(m_hwnd, kTimerAnimId);
        }
        m_animTimerRunning = false;
    }

    void FreeOverlayResources() {
        m_cardTextures.clear();
        m_cardTextures.shrink_to_fit();
        m_hitRects.clear();
        m_hitRects.shrink_to_fit();
        m_desktops.clear();
        m_desktops.shrink_to_fit();
        m_hudGpu.reset();
        SafeRelease(m_hudRt);
        SafeRelease(m_hudWicBmp);
        m_hudW = 0;
        m_hudH = 0;
        m_hudDirty = true;
        m_closeOthersValid = false;
        if (m_ctx) {
            m_ctx->ClearState();
            m_ctx->Flush();
        }
        if (m_dev) {
            IDXGIDevice3* dxgi3 = nullptr;
            if (SUCCEEDED(m_dev->QueryInterface(IID_PPV_ARGS(&dxgi3))) && dxgi3) {
                dxgi3->Trim();
                dxgi3->Release();
            }
        }
    }

    void Step(int deltaOrCmd) {
        if (!g_open.load()) return;

        if (deltaOrCmd == 9999) {
            // Create new desktop & switch
            Close(false);
            m_vd.CreateDesktopAndSwitch(m_settings.animateDesktopSwitch);
            return;
        }
        if (deltaOrCmd == -9998) {
            // Close all desktops except selected
            if (m_selectedIndex >= 0 && m_selectedIndex < static_cast<int>(m_desktops.size()) &&
                m_desktops.size() > 1) {
                if (m_vd.RemoveAllExceptIndex(m_selectedIndex, m_settings.animateDesktopSwitch)) {
                    RefreshDesktopCards();
                    m_selectedIndex = 0;
                    m_scrollPos = 0.0f;
                    m_scrollVel = 0.0f;
                    m_hudDirty = true;
                    RenderFrame();
                    EnsureAnimTimer();
                }
            }
            return;
        }
        if (deltaOrCmd == -9999) {
            // Close selected desktop if valid and >1 desktop
            if (m_selectedIndex >= 0 && m_selectedIndex < static_cast<int>(m_desktops.size()) &&
                m_desktops.size() > 1) {
                if (m_vd.RemoveDesktopByIndex(m_selectedIndex)) {
                    RefreshDesktopCards();
                    m_selectedIndex = std::clamp(m_selectedIndex, 0, static_cast<int>(m_desktops.size()) - 1);
                    m_hudDirty = true;
                    EnsureAnimTimer();
                }
            }
            return;
        }
        if (deltaOrCmd >= 1000 && deltaOrCmd < 1010) {
            int target = deltaOrCmd - 1000;
            if (target >= 0 && target < static_cast<int>(m_desktops.size())) {
                m_selectedIndex = target;
                Commit(false);
            }
            return;
        }

        int totalItems = static_cast<int>(m_desktops.size()) + 1;
        if (totalItems <= 0) return;
        m_selectedIndex = (m_selectedIndex + deltaOrCmd % totalItems + totalItems) % totalItems;
        EnsureAnimTimer();
    }

    void Commit(bool fromWinRelease) {
        if (!g_open.load()) return;
        if (fromWinRelease) {
            // Only commit on Win release if setting enabled OR user pressed Tab 2+ times
            if (!m_settings.releaseWinToSwitch && g_tabPressCount.load() < 2) {
                return;
            }
        }

        const int target = m_selectedIndex;
        const int desktopCount = static_cast<int>(m_desktops.size());
        const int currentIdx = m_currentDesktopIdx;
        Close(false);

        if (target == desktopCount) {
            m_vd.CreateDesktopAndSwitch(m_settings.animateDesktopSwitch);
        } else if (target >= 0 && target < desktopCount) {
            if (target != currentIdx) {
                m_vd.SwitchToIndex(target, m_settings.animateDesktopSwitch);
            }
        }
    }

    void Cancel() {
        Close(false);
    }

    void Close(bool /*unused*/) {
        StopAnimTimer();
        if (m_hwnd) {
            ShowWindow(m_hwnd, SW_HIDE);
        }
        HideBackdrop();
        FreeOverlayResources();
        g_open = false;
        g_tabPressCount = 0;
    }

    void ShowBackdrop() {
        HideBackdrop();
        HWND shell = GetShellWindow();
        if (!m_backdrop || !shell) return;

        DesktopWindowsContext ctx{};
        ctx.monitor = m_monRect;
        GetWindowThreadProcessId(shell, &ctx.shellProcessId);
        EnumWindows(DesktopWindowsProc, reinterpret_cast<LPARAM>(&ctx));

        for (auto it = ctx.windows.rbegin(); it != ctx.windows.rend(); ++it) {
            RECT rect{}, part{};
            HTHUMBNAIL thumb = nullptr;
            if (!GetWindowRect(*it, &rect) ||
                !IntersectRect(&part, &rect, &m_monRect) ||
                FAILED(DwmRegisterThumbnail(m_backdrop, *it, &thumb))) {
                continue;
            }
            DWM_THUMBNAIL_PROPERTIES props{};
            props.dwFlags = DWM_TNP_RECTDESTINATION | DWM_TNP_RECTSOURCE |
                            DWM_TNP_VISIBLE | DWM_TNP_OPACITY | DWM_TNP_SOURCECLIENTAREAONLY;
            props.rcSource = {part.left - rect.left, part.top - rect.top,
                              part.right - rect.left, part.bottom - rect.top};
            props.rcDestination = {part.left - m_monRect.left, part.top - m_monRect.top,
                                   part.right - m_monRect.left, part.bottom - m_monRect.top};
            props.fVisible = TRUE;
            props.opacity = 0;
            props.fSourceClientAreaOnly = FALSE;
            if (FAILED(DwmUpdateThumbnailProperties(thumb, &props))) {
                DwmUnregisterThumbnail(thumb);
                continue;
            }
            m_desktopThumbnails.push_back(thumb);
        }
        if (m_desktopThumbnails.empty()) return;

        m_backdropOpacity = 0;
        SetWindowPos(m_backdrop, HWND_TOPMOST,
                     m_monRect.left, m_monRect.top, m_width, m_height,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }

    void SetBackdropOpacity(float opacity) {
        if (m_desktopThumbnails.empty()) return;
        BYTE val = static_cast<BYTE>(lroundf(std::clamp(opacity, 0.0f, 1.0f) * 255.0f));
        if (val == m_backdropOpacity) return;
        m_backdropOpacity = val;
        DWM_THUMBNAIL_PROPERTIES props{};
        props.dwFlags = DWM_TNP_OPACITY;
        props.opacity = val;
        for (HTHUMBNAIL t : m_desktopThumbnails) {
            DwmUpdateThumbnailProperties(t, &props);
        }
    }

    void HideBackdrop() {
        if (m_backdrop) {
            ShowWindow(m_backdrop, SW_HIDE);
        }
        for (HTHUMBNAIL t : m_desktopThumbnails) {
            DwmUnregisterThumbnail(t);
        }
        m_desktopThumbnails.clear();
        m_backdropOpacity = 0;
    }

    void OnMouseMove(int x, int y) {
        if (!g_open.load()) return;
        float fx = static_cast<float>(x), fy = static_cast<float>(y);
        int prevItem = m_hoverItem;
        int prevClose = m_hoverClose;
        bool prevCloseOthers = m_hoverCloseOthers;
        m_hoverCloseOthers = m_closeOthersValid &&
                             fx >= m_closeOthersRect.left && fx <= m_closeOthersRect.right &&
                             fy >= m_closeOthersRect.top && fy <= m_closeOthersRect.bottom;
        HitTest(fx, fy, m_hoverItem, m_hoverClose);
        if (prevCloseOthers != m_hoverCloseOthers) m_hudDirty = true;
        if (!m_animTimerRunning &&
            (prevItem != m_hoverItem || prevClose != m_hoverClose || prevCloseOthers != m_hoverCloseOthers)) {
            RenderFrame();
        }
    }

    void OnLButtonDown(int x, int y) {
        if (!g_open.load()) return;
        float fx = static_cast<float>(x), fy = static_cast<float>(y);

        if (m_closeOthersValid &&
            fx >= m_closeOthersRect.left && fx <= m_closeOthersRect.right &&
            fy >= m_closeOthersRect.top && fy <= m_closeOthersRect.bottom) {
            Step(-9998);
            return;
        }

        int hitItem = -1, hitClose = -1;
        HitTest(fx, fy, hitItem, hitClose);

        if (hitClose >= 0 && hitClose < static_cast<int>(m_desktops.size()) && m_desktops.size() > 1) {
            if (m_vd.RemoveDesktopByIndex(hitClose)) {
                RefreshDesktopCards();
                m_selectedIndex = std::clamp(m_selectedIndex, 0, static_cast<int>(m_desktops.size()) - 1);
                m_hudDirty = true;
                EnsureAnimTimer();
            }
            return;
        }

        if (hitItem == static_cast<int>(m_desktops.size())) {
            // "+ New Desktop" card
            Close(false);
            m_vd.CreateDesktopAndSwitch(m_settings.animateDesktopSwitch);
            return;
        }

        if (hitItem >= 0 && hitItem < static_cast<int>(m_desktops.size())) {
            if (hitItem == m_selectedIndex) {
                Commit(false);
            } else {
                m_selectedIndex = hitItem;
                EnsureAnimTimer();
            }
            return;
        }

        // Clicked empty background -> cancel
        Cancel();
    }

    void OnMButtonDown(int x, int y) {
        if (!g_open.load()) return;
        int hitItem = -1, hitClose = -1;
        HitTest(static_cast<float>(x), static_cast<float>(y), hitItem, hitClose);
        if (hitItem >= 0 && hitItem < static_cast<int>(m_desktops.size()) && m_desktops.size() > 1) {
            if (m_vd.RemoveDesktopByIndex(hitItem)) {
                RefreshDesktopCards();
                m_selectedIndex = std::clamp(m_selectedIndex, 0, static_cast<int>(m_desktops.size()));
                m_hudDirty = true;
                EnsureAnimTimer();
            }
        }
    }

    void OnWheel(short delta) {
        if (!g_open.load()) return;
        Step(delta < 0 ? 1 : -1);
    }

    void OnAnimTimer() {
        if (!g_open.load()) return;
        RenderFrame();
    }

    void Cleanup() {
        if (m_hwnd) {
            KillTimer(m_hwnd, kTimerAnimId);
            KillTimer(m_hwnd, kTimerCacheId);
        }
        HideBackdrop();
        m_cardTextures.clear();
        m_hudGpu.reset();
        SafeRelease(m_hudWicBmp);
        SafeRelease(m_hudRt);
        SafeRelease(m_hudFontSub);
        SafeRelease(m_hudFontTitle);
        m_snapshots.clear();
        SafeRelease(m_textFmtSub);
        SafeRelease(m_textFmtTitle);
        SafeRelease(m_textFmtBig);
        SafeRelease(m_dwriteFactory);
        SafeRelease(m_d2dFactory);
        SafeRelease(m_wicFactory);
        SafeRelease(m_dcompVisual);
        SafeRelease(m_dcompTarget);
        SafeRelease(m_dcompDevice);
        SafeRelease(m_rtv);
        SafeRelease(m_swapChain);
        SafeRelease(m_blendState);
        SafeRelease(m_sampler);
        SafeRelease(m_rsState);
        SafeRelease(m_cb);
        SafeRelease(m_vb);
        SafeRelease(m_layout);
        SafeRelease(m_ps);
        SafeRelease(m_vs);
        SafeRelease(m_ctx);
        SafeRelease(m_dev);
        m_vd.Cleanup();
    }

private:
    bool InitD2D() {
        HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(&m_wicFactory));
        if (FAILED(hr)) {
            Wh_Log(L"WICImagingFactory failed: 0x%08X", hr);
            return false;
        }
        hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &m_d2dFactory);
        if (FAILED(hr)) {
            Wh_Log(L"D2D1CreateFactory failed: 0x%08X", hr);
            return false;
        }
        hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                 reinterpret_cast<IUnknown**>(&m_dwriteFactory));
        if (FAILED(hr)) {
            Wh_Log(L"DWriteCreateFactory failed: 0x%08X", hr);
            return false;
        }
        m_dwriteFactory->CreateTextFormat(L"Segoe UI Variable Display", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                          DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                          34.0f, L"", &m_textFmtBig);
        m_dwriteFactory->CreateTextFormat(L"Segoe UI Variable Display", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                          DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                          22.0f, L"", &m_textFmtTitle);
        m_dwriteFactory->CreateTextFormat(L"Segoe UI Variable Text", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                          DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                          17.0f, L"", &m_textFmtSub);
        m_dwriteFactory->CreateTextFormat(L"Segoe UI Variable Display", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                          DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                          21.0f, L"", &m_hudFontTitle);
        m_dwriteFactory->CreateTextFormat(L"Segoe UI Variable Text", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                          DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                          16.8f, L"", &m_hudFontSub);
        if (m_hudFontTitle) m_hudFontTitle->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        if (m_hudFontSub) m_hudFontSub->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        return m_textFmtBig && m_textFmtTitle && m_textFmtSub && m_hudFontTitle && m_hudFontSub;
    }

    bool InitD3D() {
        UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
        HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                                       &fl, 1, D3D11_SDK_VERSION, &m_dev, nullptr, &m_ctx);
        if (FAILED(hr)) {
            Wh_Log(L"D3D11CreateDevice failed: 0x%08X", hr);
            return false;
        }

        ID3DBlob* vsBlob = nullptr;
        ID3DBlob* psBlob = nullptr;
        ID3DBlob* errBlob = nullptr;
        hr = D3DCompile(kShaderSrc, strlen(kShaderSrc), nullptr, nullptr, nullptr,
                        "VSMain", "vs_4_0", 0, 0, &vsBlob, &errBlob);
        if (FAILED(hr)) {
            Wh_Log(L"D3DCompile VS failed: 0x%08X", hr);
            SafeRelease(errBlob);
            return false;
        }
        hr = D3DCompile(kShaderSrc, strlen(kShaderSrc), nullptr, nullptr, nullptr,
                        "PSMain", "ps_4_0", 0, 0, &psBlob, &errBlob);
        if (FAILED(hr)) {
            Wh_Log(L"D3DCompile PS failed: 0x%08X", hr);
            SafeRelease(vsBlob);
            SafeRelease(errBlob);
            return false;
        }

        m_dev->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &m_vs);
        m_dev->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &m_ps);

        D3D11_INPUT_ELEMENT_DESC ied[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
        };
        m_dev->CreateInputLayout(ied, 2, vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), &m_layout);
        SafeRelease(vsBlob);
        SafeRelease(psBlob);

        // Unit quad centered at (0,0) in XY, width=1, height=1 (scaled by aspect in Mat4)
        Vertex verts[6] = {
            {-0.5f,  0.5f, 0.0f, 0.0f, 0.0f},
            { 0.5f,  0.5f, 0.0f, 1.0f, 0.0f},
            {-0.5f, -0.5f, 0.0f, 0.0f, 1.0f},
            { 0.5f,  0.5f, 0.0f, 1.0f, 0.0f},
            { 0.5f, -0.5f, 0.0f, 1.0f, 1.0f},
            {-0.5f, -0.5f, 0.0f, 0.0f, 1.0f},
        };
        D3D11_BUFFER_DESC vbd{};
        vbd.ByteWidth = sizeof(verts);
        vbd.Usage = D3D11_USAGE_IMMUTABLE;
        vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        D3D11_SUBRESOURCE_DATA vsd{verts, 0, 0};
        m_dev->CreateBuffer(&vbd, &vsd, &m_vb);

        D3D11_BUFFER_DESC cbd{};
        cbd.ByteWidth = sizeof(CardCB);
        cbd.Usage = D3D11_USAGE_DYNAMIC;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        m_dev->CreateBuffer(&cbd, nullptr, &m_cb);

        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        m_dev->CreateRasterizerState(&rd, &m_rsState);

        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_ANISOTROPIC;
        sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxAnisotropy = 8;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        m_dev->CreateSamplerState(&sd, &m_sampler);

        D3D11_BLEND_DESC bd{};
        bd.RenderTarget[0].BlendEnable = TRUE;
        bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
        bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        m_dev->CreateBlendState(&bd, &m_blendState);

        IDXGIDevice* dxgiDev = nullptr;
        if (FAILED(m_dev->QueryInterface(IID_PPV_ARGS(&dxgiDev)))) return false;
        hr = DCompositionCreateDevice(dxgiDev, IID_PPV_ARGS(&m_dcompDevice));
        dxgiDev->Release();
        if (FAILED(hr) || !m_dcompDevice) return false;

        if (FAILED(hr = m_dcompDevice->CreateTargetForHwnd(m_hwnd, TRUE, &m_dcompTarget))) return false;
        if (FAILED(hr = m_dcompDevice->CreateVisual(&m_dcompVisual))) return false;
        m_dcompTarget->SetRoot(m_dcompVisual);

        return true;
    }

    bool EnsureSwapChainSize(int w, int h) {
        if (m_swapChain && m_scWidth == w && m_scHeight == h) return true;

        SafeRelease(m_rtv);
        if (!m_swapChain) {
            IDXGIDevice* dxgiDev = nullptr;
            IDXGIAdapter* adapter = nullptr;
            IDXGIFactory2* factory = nullptr;
            m_dev->QueryInterface(IID_PPV_ARGS(&dxgiDev));
            dxgiDev->GetAdapter(&adapter);
            adapter->GetParent(IID_PPV_ARGS(&factory));

            DXGI_SWAP_CHAIN_DESC1 desc{};
            desc.Width = w;
            desc.Height = h;
            desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            desc.SampleDesc.Count = 1;
            desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            desc.BufferCount = 2;
            desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
            desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;

            HRESULT hr = factory->CreateSwapChainForComposition(m_dev, &desc, nullptr, &m_swapChain);
            SafeRelease(factory);
            SafeRelease(adapter);
            SafeRelease(dxgiDev);
            if (FAILED(hr) || !m_swapChain) return false;

            m_dcompVisual->SetContent(m_swapChain);
            m_dcompDevice->Commit();
        } else {
            m_swapChain->ResizeBuffers(2, w, h, DXGI_FORMAT_B8G8R8A8_UNORM, 0);
        }

        ID3D11Texture2D* back = nullptr;
        if (FAILED(m_swapChain->GetBuffer(0, IID_PPV_ARGS(&back)))) return false;
        m_dev->CreateRenderTargetView(back, nullptr, &m_rtv);
        back->Release();
        m_scWidth = w;
        m_scHeight = h;
        return m_rtv != nullptr;
    }

    std::unique_ptr<CardGPU> BuildCardTexture(int cardW, int cardH,
                                              const SnapshotCPU* snap,
                                              const SnapshotCPU* cleanDesktopSnap,
                                              const VirtualDesktopEntry* desktop,
                                              bool isNewDesktopCard,
                                              bool canClose) {
        IWICBitmap* wicBmp = nullptr;
        if (FAILED(m_wicFactory->CreateBitmap(cardW, cardH, GUID_WICPixelFormat32bppPBGRA,
                                              WICBitmapCacheOnLoad, &wicBmp))) {
            return nullptr;
        }

        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        ID2D1RenderTarget* rt = nullptr;
        if (FAILED(m_d2dFactory->CreateWicBitmapRenderTarget(wicBmp, props, &rt))) {
            wicBmp->Release();
            return nullptr;
        }

        rt->BeginDraw();
        rt->Clear(D2D1::ColorF(0.03f, 0.03f, 0.03f, 0.96f));

        if (isNewDesktopCard) {
            ID2D1SolidColorBrush* bg = nullptr;
            ID2D1SolidColorBrush* fg = nullptr;
            ID2D1SolidColorBrush* sub = nullptr;
            rt->CreateSolidColorBrush(D2D1::ColorF(0.05f, 0.05f, 0.06f, 0.94f), &bg);
            rt->CreateSolidColorBrush(D2D1::ColorF(0.96f, 0.96f, 0.96f, 1.0f), &fg);
            rt->CreateSolidColorBrush(D2D1::ColorF(0.68f, 0.68f, 0.70f, 0.95f), &sub);

            rt->FillRectangle(D2D1::RectF(0, 0, (float)cardW, (float)cardH), bg);
            // Big '+' icon
            float cx = cardW * 0.5f, cy = cardH * 0.43f;
            float arm = cardH * 0.12f;
            rt->FillRectangle(D2D1::RectF(cx - arm, cy - 5, cx + arm, cy + 5), fg);
            rt->FillRectangle(D2D1::RectF(cx - 5, cy - arm, cx + 5, cy + arm), fg);

            m_textFmtBig->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            rt->DrawText(L"New Desktop", 11, m_textFmtBig,
                         D2D1::RectF(20, cy + arm + 24, (float)cardW - 20, cy + arm + 80), fg);
            m_textFmtSub->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            const wchar_t* hint = L"Click or press N to create";
            rt->DrawText(hint, (UINT32)wcslen(hint), m_textFmtSub,
                         D2D1::RectF(20, cy + arm + 74, (float)cardW - 20, cy + arm + 110), sub);

            SafeRelease(bg);
            SafeRelease(fg);
            SafeRelease(sub);
        } else if (snap && !snap->bgra.empty()) {
            // Draw cached desktop screenshot
            ID2D1Bitmap* bmp = nullptr;
            D2D1_BITMAP_PROPERTIES bprops = D2D1::BitmapProperties(
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
            if (SUCCEEDED(rt->CreateBitmap(D2D1::SizeU(snap->width, snap->height),
                                           snap->bgra.data(), snap->width * 4, &bprops, &bmp))) {
                rt->DrawBitmap(bmp, D2D1::RectF(0, 0, (float)cardW, (float)cardH));
                bmp->Release();
            }
        } else if (desktop) {
            // Unvisited desktop: show real desktop (Progman/Lively capture or wallpaper) + window previews
            bool drewBg = false;
            if (cleanDesktopSnap && !cleanDesktopSnap->bgra.empty()) {
                ID2D1Bitmap* bmp = nullptr;
                D2D1_BITMAP_PROPERTIES bprops = D2D1::BitmapProperties(
                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
                if (SUCCEEDED(rt->CreateBitmap(D2D1::SizeU(cleanDesktopSnap->width, cleanDesktopSnap->height),
                                               cleanDesktopSnap->bgra.data(), cleanDesktopSnap->width * 4,
                                               &bprops, &bmp))) {
                    rt->DrawBitmap(bmp, D2D1::RectF(0, 0, (float)cardW, (float)cardH));
                    bmp->Release();
                    drewBg = true;
                }
            }

            if (!drewBg) {
                std::wstring wallPath = desktop->wallpaperPath;
                if (wallPath.empty()) {
                    WCHAR wp[MAX_PATH]{};
                    if (SystemParametersInfoW(SPI_GETDESKWALLPAPER, MAX_PATH, wp, 0) && wp[0]) {
                        wallPath = wp;
                    }
                }
                if (!wallPath.empty()) {
                    IWICBitmapDecoder* dec = nullptr;
                    if (SUCCEEDED(m_wicFactory->CreateDecoderFromFilename(
                            wallPath.c_str(), nullptr, GENERIC_READ,
                            WICDecodeMetadataCacheOnDemand, &dec)) && dec) {
                        IWICBitmapFrameDecode* frame = nullptr;
                        IWICFormatConverter* conv = nullptr;
                        if (SUCCEEDED(dec->GetFrame(0, &frame)) && frame &&
                            SUCCEEDED(m_wicFactory->CreateFormatConverter(&conv)) && conv &&
                            SUCCEEDED(conv->Initialize(frame, GUID_WICPixelFormat32bppPBGRA,
                                                       WICBitmapDitherTypeNone, nullptr, 0.0,
                                                       WICBitmapPaletteTypeCustom))) {
                            ID2D1Bitmap* wbmp = nullptr;
                            if (SUCCEEDED(rt->CreateBitmapFromWicBitmap(conv, nullptr, &wbmp)) && wbmp) {
                                rt->DrawBitmap(wbmp, D2D1::RectF(0, 0, (float)cardW, (float)cardH));
                                wbmp->Release();
                                drewBg = true;
                            }
                        }
                        SafeRelease(conv);
                        SafeRelease(frame);
                        SafeRelease(dec);
                    }
                }
            }

            // Composite any non-minimized windows on that desktop onto the preview
            for (auto it = desktop->windows.rbegin(); it != desktop->windows.rend(); ++it) {
                if (IsIconic(it->hwnd)) continue;
                RECT wr{};
                if (!GetWindowRect(it->hwnd, &wr)) continue;
                SnapshotCPU wSnap;
                if (CaptureWindowRectBGRA(it->hwnd, 640, wSnap)) {
                    ID2D1Bitmap* wbmp = nullptr;
                    D2D1_BITMAP_PROPERTIES bprops = D2D1::BitmapProperties(
                        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
                    if (SUCCEEDED(rt->CreateBitmap(D2D1::SizeU(wSnap.width, wSnap.height),
                                                   wSnap.bgra.data(), wSnap.width * 4, &bprops, &wbmp))) {
                        float sx = static_cast<float>(cardW) / std::max(1, m_width);
                        float sy = static_cast<float>(cardH) / std::max(1, m_height);
                        D2D1_RECT_F dst{
                            (wr.left - m_monRect.left) * sx,
                            (wr.top - m_monRect.top) * sy,
                            (wr.right - m_monRect.left) * sx,
                            (wr.bottom - m_monRect.top) * sy};
                        rt->DrawBitmap(wbmp, dst);
                        wbmp->Release();
                    }
                }
            }
        }

        // Clean card: subtle top-right close button only (title, apps & scrollbar live in the iTab HUD below)
        if (desktop && !isNewDesktopCard && canClose) {
            ID2D1SolidColorBrush* closeBg = nullptr;
            ID2D1SolidColorBrush* fg = nullptr;
            rt->CreateSolidColorBrush(D2D1::ColorF(0.05f, 0.05f, 0.05f, 0.72f), &closeBg);
            rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.90f), &fg);
            D2D1_ROUNDED_RECT cr = D2D1::RoundedRect(
                D2D1::RectF((float)cardW - 42.0f, 10.0f, (float)cardW - 10.0f, 42.0f), 8.0f, 8.0f);
            rt->FillRoundedRectangle(cr, closeBg);
            rt->DrawLine(D2D1::Point2F((float)cardW - 31.0f, 21.0f),
                         D2D1::Point2F((float)cardW - 21.0f, 31.0f), fg, 2.2f);
            rt->DrawLine(D2D1::Point2F((float)cardW - 21.0f, 21.0f),
                         D2D1::Point2F((float)cardW - 31.0f, 31.0f), fg, 2.2f);
            SafeRelease(fg);
            SafeRelease(closeBg);
        }

        rt->EndDraw();
        rt->Release();

        // Copy WIC bitmap to D3D11 texture
        IWICBitmapLock* lock = nullptr;
        WICRect rc{0, 0, cardW, cardH};
        if (FAILED(wicBmp->Lock(&rc, WICBitmapLockRead, &lock))) {
            wicBmp->Release();
            return nullptr;
        }
        UINT bufSz = 0, stride = 0;
        BYTE* ptr = nullptr;
        lock->GetStride(&stride);
        lock->GetDataPointer(&bufSz, &ptr);

        D3D11_TEXTURE2D_DESC td{};
        td.Width = cardW;
        td.Height = cardH;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

        D3D11_SUBRESOURCE_DATA init{ptr, stride, 0};
        auto gpu = std::make_unique<CardGPU>();
        gpu->width = cardW;
        gpu->height = cardH;
        if (SUCCEEDED(m_dev->CreateTexture2D(&td, &init, &gpu->tex))) {
            m_dev->CreateShaderResourceView(gpu->tex, nullptr, &gpu->srv);
        }
        lock->Release();
        wicBmp->Release();

        return gpu->srv ? std::move(gpu) : nullptr;
    }

    bool RefreshDesktopCards() {
        if (!m_vd.EnumerateDesktops(m_desktops, m_currentDesktopIdx)) return false;
        PruneSnapshots(m_desktops);

        m_cardTextures.clear();
        const int cardW = 960;
        const int cardH = std::max(360, (960 * m_height) / std::max(1, m_width));
        m_cardAspect = static_cast<float>(cardW) / static_cast<float>(cardH);

        SnapshotCPU cleanDesktopSnap;
        bool hasCleanSnap = false;
        for (const auto& d : m_desktops) {
            if (!m_snapshots.contains(d.id)) {
                HWND shell = GetShellWindow();
                if (shell) {
                    hasCleanSnap = CaptureWindowRectBGRA(shell, 960, cleanDesktopSnap);
                }
                break;
            }
        }

        const bool canClose = m_desktops.size() > 1;
        for (const auto& d : m_desktops) {
            auto it = m_snapshots.find(d.id);
            const SnapshotCPU* snap = (it != m_snapshots.end()) ? &it->second : nullptr;
            m_cardTextures.push_back(BuildCardTexture(
                cardW, cardH, snap, hasCleanSnap ? &cleanDesktopSnap : nullptr, &d, false, canClose));
        }
        // Append "+ New Desktop" card
        m_cardTextures.push_back(BuildCardTexture(cardW, cardH, nullptr, nullptr, nullptr, true, false));
        m_hudDirty = true;
        return true;
    }

    void PruneSnapshotIds(const std::vector<GUID>& ids) {
        for (auto it = m_snapshots.begin(); it != m_snapshots.end();) {
            bool found = false;
            for (const auto& id : ids) {
                if (IsEqualGUID(id, it->first)) {
                    found = true;
                    break;
                }
            }
            it = found ? std::next(it) : m_snapshots.erase(it);
        }
    }

    void PruneSnapshots(const std::vector<VirtualDesktopEntry>& list) {
        std::vector<GUID> ids;
        ids.reserve(list.size());
        for (const auto& d : list) ids.push_back(d.id);
        PruneSnapshotIds(ids);
    }

    static int64_t NowQpc() {
        LARGE_INTEGER li{};
        QueryPerformanceCounter(&li);
        return li.QuadPart;
    }

    static float QpcDeltaSec(int64_t a, int64_t b) {
        static int64_t freq = []() {
            LARGE_INTEGER f{};
            QueryPerformanceFrequency(&f);
            return f.QuadPart ? f.QuadPart : 1;
        }();
        return std::clamp(static_cast<float>(b - a) / static_cast<float>(freq), 0.001f, 0.05f);
    }

    void GetCardBoxSize(float& outW, float& outH) const {
        float boxW = m_width * 0.30f;
        float boxH = m_height * 0.42f;
        if (boxW / m_cardAspect <= boxH) {
            outW = boxW;
            outH = boxW / m_cardAspect;
        } else {
            outH = boxH;
            outW = boxH * m_cardAspect;
        }
    }

    Mat4 ComputeCardWorldMatrix(int idx, float scroll, int total, float openT,
                                float& outShade, float& outOpacity,
                                bool isRefl = false) const {
        float offset = static_cast<float>(idx) - scroll;
        float absOff = fabsf(offset);
        float sign = (offset >= 0.0f) ? 1.0f : -1.0f;

        float baseW = 0.0f, baseH = 0.0f;
        GetCardBoxSize(baseW, baseH);
        float focal = m_width * 0.95f;
        float floorY = m_height * 0.14f;

        float x = 0.0f, y = 0.0f, z = focal;
        float yaw = 0.0f, pitch = 0.0f, sc = 0.88f + 0.12f * openT;
        outShade = 1.0f;
        outOpacity = openT;

        switch (m_settings.style) {
            case SwitcherStyle::ITab:
            case SwitcherStyle::CoverFlow: {
                // Exact alt-tab-flip-3d iTabBackground proportions
                float frontX = (m_width * 0.30f) * 0.84f;
                float stepX = (m_width * 0.30f) * 0.22f;
                float stepZ = (m_width * 0.30f) * 0.40f;
                float inner = std::min(absOff, 1.0f);
                float outer = std::max(absOff - 1.0f, 0.0f);
                x = sign * (inner * frontX + outer * stepX);
                z = focal + inner * stepZ + outer * (m_width * 0.012f);
                y = (m_settings.style == SwitcherStyle::ITab)
                        ? (-floorY + (isRefl ? -((baseH * sc) * 0.5f + 2.0f) : ((baseH * sc) * 0.5f)))
                        : 0.0f;
                yaw = -std::clamp(offset, -1.0f, 1.0f) * 1.05f; // ~60 deg
                outShade = 1.0f - inner * 0.10f - std::min(outer * 0.03f, 0.30f);
                outOpacity = std::clamp(10.0f - absOff, 0.0f, 1.0f) * openT;
                break;
            }
            case SwitcherStyle::Flip3D: {
                float boxW = m_width * 0.44f;
                float boxH = boxW / m_cardAspect;
                baseW = boxW;
                baseH = boxH;
                x = m_width * 0.10f - offset * m_width * 0.07f;
                y = -m_height * 0.04f + offset * m_height * 0.08f;
                z = focal + std::max(0.0f, offset) * m_width * 0.22f;
                yaw = 0.52f;
                pitch = -0.05f;
                outShade = 1.0f - std::min(absOff * 0.07f, 0.55f);
                outOpacity = (offset < 0.0f) ? std::max(0.0f, (1.0f + offset) * (1.0f + offset)) : openT;
                break;
            }
            case SwitcherStyle::Carousel: {
                float angle = offset * (6.283185f / std::max(total, 5));
                float radius = m_width * 0.30f;
                x = sinf(angle) * radius;
                z = focal + radius * (1.0f - cosf(angle));
                y = -m_height * 0.05f - (z - focal) * 0.12f;
                yaw = angle * 0.55f;
                outShade = 1.0f - (1.0f - cosf(angle)) * 0.22f;
                outOpacity = std::clamp(3.5f - fabsf(angle), 0.0f, 1.0f) * openT;
                break;
            }
            case SwitcherStyle::Grid: {
                float areaW = m_width * 0.90f;
                float areaH = m_height * 0.72f;
                int cols = std::clamp(static_cast<int>(ceilf(sqrtf(total * areaW / areaH / 1.6f))), 1, std::max(total, 1));
                int rows = (total + cols - 1) / cols;
                int r = idx / cols;
                int c = idx % cols;
                int inRow = std::min(cols, total - r * cols);
                float cellW = areaW / cols;
                float cellH = areaH / rows;
                float fit = std::min(cellW * 0.88f / baseW, cellH * 0.84f / baseH);
                float sel = std::max(0.0f, 1.0f - absOff);
                sc *= fit * (1.0f + sel * 0.05f);
                x = (c - (inRow - 1) * 0.5f) * cellW;
                y = (m_height * 0.38f) - (r + 0.5f) * cellH;
                z = focal - sel * m_width * 0.02f;
                outShade = 0.75f + sel * 0.25f;
                outOpacity = openT;
                break;
            }
        }

        Mat4 m = Scale(baseW * sc, isRefl ? -(baseH * sc) : (baseH * sc), 1.0f);
        if (pitch != 0.0f) m = Mul(m, RotateX(pitch));
        if (yaw != 0.0f) m = Mul(m, RotateY(yaw));
        m = Mul(m, Translate(x, y, z));
        return m;
    }

    void RenderCaptionHUD(float opacity) {
        if (!m_hudFontTitle || !m_hudFontSub) return;
        const int total = static_cast<int>(m_cardTextures.size());
        if (total <= 0 || opacity < 0.01f) return;

        const float dpiScale = std::max(1.0f, m_height / 1080.0f);
        const int hudW = m_width;
        const int hudH = std::max(160, static_cast<int>(roundf(230.0f * dpiScale)));

        if (!m_hudWicBmp || m_hudW != hudW || m_hudH != hudH) {
            SafeRelease(m_hudRt);
            SafeRelease(m_hudWicBmp);
            m_hudGpu.reset();
            if (FAILED(m_wicFactory->CreateBitmap(hudW, hudH, GUID_WICPixelFormat32bppPBGRA,
                                                  WICBitmapCacheOnLoad, &m_hudWicBmp))) {
                return;
            }
            D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
                D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
            if (FAILED(m_d2dFactory->CreateWicBitmapRenderTarget(m_hudWicBmp, props, &m_hudRt))) {
                SafeRelease(m_hudWicBmp);
                return;
            }

            D3D11_TEXTURE2D_DESC td{};
            td.Width = hudW;
            td.Height = hudH;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            auto gpu = std::make_unique<CardGPU>();
            gpu->width = hudW;
            gpu->height = hudH;
            if (SUCCEEDED(m_dev->CreateTexture2D(&td, nullptr, &gpu->tex))) {
                m_dev->CreateShaderResourceView(gpu->tex, nullptr, &gpu->srv);
            }
            if (!gpu->srv) return;
            m_hudGpu = std::move(gpu);
            m_hudW = hudW;
            m_hudH = hudH;
            m_hudDirty = true;
        }

        const int deskCount = static_cast<int>(m_desktops.size());
        const bool needsRedraw = m_hudDirty ||
                                 m_hudLastTotal != total ||
                                 m_hudLastDesktopCount != deskCount ||
                                 m_hudLastSelected != m_selectedIndex ||
                                 m_hudLastHoverCloseOthers != m_hoverCloseOthers ||
                                 fabsf(m_hudLastScrollPos - m_scrollPos) > 0.0002f ||
                                 fabsf(m_hudLastOpacity - opacity) > 0.002f;

        if (needsRedraw) {
            const float floorScreenY = m_height * 0.5f + m_height * 0.14f;
            const float fontSize = roundf(21.0f * dpiScale);
            const float barScreenY = roundf(std::min(floorScreenY + m_height * 0.29f, m_height - fontSize * 1.5f));
            const float hudTopY = static_cast<float>(m_height - hudH);
            const float barY = barScreenY - hudTopY;

            m_hudRt->BeginDraw();
        m_hudRt->Clear(D2D1::ColorF(0, 0, 0, 0));

        ID2D1SolidColorBrush* br = nullptr;
        m_hudRt->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &br);
        if (br) {
            // iTab pill scrollbar (exact alt-tab-flip-3d geometry)
            if (total > 1) {
                const float barWidth = roundf(m_width * 0.34f);
                const float barHeight = roundf(10.0f * dpiScale);
                const float left = roundf((m_width - barWidth) * 0.5f);
                const float radius = barHeight * 0.5f;
                const D2D1_ROUNDED_RECT track{
                    {left, barY - radius, left + barWidth, barY + radius}, radius, radius};
                br->SetColor(D2D1::ColorF(1, 1, 1, 0.08f * opacity));
                m_hudRt->FillRoundedRectangle(track, br);
                br->SetColor(D2D1::ColorF(1, 1, 1, 0.28f * opacity));
                m_hudRt->DrawRoundedRectangle(track, br, std::max(1.0f, dpiScale));

                const float inset = roundf(2.0f * dpiScale);
                const float room = barWidth - inset * 2.0f;
                const float thumbWidth = std::max(room / total, barHeight * 3.0f);
                const float pos = std::clamp(m_scrollPos / (total - 1), 0.0f, 1.0f);
                const float thumbLeft = left + inset + (room - thumbWidth) * pos;
                const D2D1_ROUNDED_RECT thumb{
                    {thumbLeft, barY - radius + inset, thumbLeft + thumbWidth, barY + radius - inset},
                    radius - inset, radius - inset};
                br->SetColor(D2D1::ColorF(1, 1, 1, 0.62f * opacity));
                m_hudRt->FillRoundedRectangle(thumb, br);
            }

            // "Close others" pill button beside the scrollbar when >1 desktop & desktop card selected
            m_closeOthersValid = false;
            if (m_desktops.size() > 1 && m_selectedIndex >= 0 &&
                m_selectedIndex < static_cast<int>(m_desktops.size())) {
                const float barWidth = roundf(m_width * 0.34f);
                const float barRight = roundf((m_width + barWidth) * 0.5f);
                const float btnW = roundf(128.0f * dpiScale);
                const float btnH = roundf(28.0f * dpiScale);
                const float btnX = barRight + roundf(14.0f * dpiScale);
                const float btnY = barY - btnH * 0.5f;
                const float btnR = btnH * 0.5f;

                D2D1_ROUNDED_RECT btnRc{{btnX, btnY, btnX + btnW, btnY + btnH}, btnR, btnR};
                br->SetColor(D2D1::ColorF(0.05f, 0.05f, 0.06f, (m_hoverCloseOthers ? 0.85f : 0.62f) * opacity));
                m_hudRt->FillRoundedRectangle(btnRc, br);
                br->SetColor(D2D1::ColorF(1, 1, 1, (m_hoverCloseOthers ? 0.65f : 0.28f) * opacity));
                m_hudRt->DrawRoundedRectangle(btnRc, br, std::max(1.0f, dpiScale));

                if (m_textFmtSub) {
                    m_textFmtSub->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                    br->SetColor(D2D1::ColorF(0.95f, 0.95f, 0.96f, (m_hoverCloseOthers ? 1.0f : 0.85f) * opacity));
                    const wchar_t* btnTxt = L"Close others";
                    m_hudRt->DrawText(btnTxt, 12, m_textFmtSub,
                                      D2D1::RectF(btnX, btnY + roundf(2.0f * dpiScale), btnX + btnW, btnY + btnH), br);
                }

                m_closeOthersRect = {btnX, hudTopY + btnY, btnX + btnW, hudTopY + btnY + btnH};
                m_closeOthersValid = true;
            }

            // Title & app list subtitle (fades while flipping, crisp when settled)
            const float nearest = roundf(m_scrollPos);
            const float settle = 1.0f - std::clamp(fabsf(m_scrollPos - nearest) * 3.0f, 0.0f, 1.0f);
            const float textOpacity = opacity * settle;
            const int idx = std::clamp(static_cast<int>(nearest), 0, total - 1);

            if (textOpacity >= 0.01f) {
                std::wstring titleText;
                std::wstring subText;
                if (idx < static_cast<int>(m_desktops.size())) {
                    const auto& d = m_desktops[idx];
                    titleText = d.name + (d.isCurrent ? L" (Current)" : L"");
                    if (d.windows.empty()) {
                        subText = L"No open windows";
                    } else {
                        subText = std::to_wstring(d.windows.size()) +
                                  (d.windows.size() == 1 ? L" app: " : L" apps: ");
                        int shown = std::min<int>(3, static_cast<int>(d.windows.size()));
                        for (int k = 0; k < shown; ++k) {
                            if (k > 0) subText += L", ";
                            std::wstring t = d.windows[k].title;
                            if (t.size() > 28) t = t.substr(0, 27) + L"…";
                            subText += t;
                        }
                        if (static_cast<int>(d.windows.size()) > shown) subText += L", …";
                    }
                } else {
                    titleText = L"New Desktop";
                    subText = L"Click or press N to create";
                }

                const float lineGap = roundf(fontSize * 1.35f);
                const float titleY = barY - roundf(fontSize * 1.6f) - lineGap;

                m_hudFontTitle->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                m_hudFontSub->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);

                D2D1_RECT_F tr = D2D1::RectF(m_width * 0.15f, titleY - 18.0f, m_width * 0.85f, titleY + 22.0f);
                D2D1_RECT_F trSh = D2D1::RectF(tr.left, tr.top + 2.0f, tr.right, tr.bottom + 2.0f);
                br->SetColor(D2D1::ColorF(0, 0, 0, 0.55f * textOpacity));
                m_hudRt->DrawText(titleText.c_str(), (UINT32)titleText.size(), m_hudFontTitle, trSh, br);
                br->SetColor(D2D1::ColorF(1, 1, 1, textOpacity));
                m_hudRt->DrawText(titleText.c_str(), (UINT32)titleText.size(), m_hudFontTitle, tr, br);

                D2D1_RECT_F sr = D2D1::RectF(m_width * 0.15f, titleY + lineGap - 16.0f,
                                            m_width * 0.85f, titleY + lineGap + 20.0f);
                D2D1_RECT_F srSh = D2D1::RectF(sr.left, sr.top + 2.0f, sr.right, sr.bottom + 2.0f);
                br->SetColor(D2D1::ColorF(0, 0, 0, 0.55f * textOpacity));
                m_hudRt->DrawText(subText.c_str(), (UINT32)subText.size(), m_hudFontSub, srSh, br);
                br->SetColor(D2D1::ColorF(0.72f, 0.72f, 0.74f, textOpacity));
                m_hudRt->DrawText(subText.c_str(), (UINT32)subText.size(), m_hudFontSub, sr, br);
            }
            br->Release();
        }

        m_hudRt->EndDraw();

        IWICBitmapLock* lock = nullptr;
        WICRect rc{0, 0, hudW, hudH};
        if (SUCCEEDED(m_hudWicBmp->Lock(&rc, WICBitmapLockRead, &lock))) {
            UINT bufSz = 0, stride = 0;
            BYTE* ptr = nullptr;
            lock->GetStride(&stride);
            lock->GetDataPointer(&bufSz, &ptr);
            m_ctx->UpdateSubresource(m_hudGpu->tex, 0, nullptr, ptr, stride, 0);
            lock->Release();
        }
            m_hudLastTotal = total;
            m_hudLastDesktopCount = deskCount;
            m_hudLastSelected = m_selectedIndex;
            m_hudLastHoverCloseOthers = m_hoverCloseOthers;
            m_hudLastScrollPos = m_scrollPos;
            m_hudLastOpacity = opacity;
            m_hudDirty = false;
        }

        // Draw HUD quad at bottom of screen in clip space
        float ndcBottom = -1.0f;
        float ndcTop = -1.0f + (2.0f * hudH) / static_cast<float>(m_height);
        float hudCy = (ndcBottom + ndcTop) * 0.5f;
        float hudSy = ndcTop - ndcBottom;
        Mat4 hudMvp = Mul(Scale(2.0f, hudSy, 1.0f), Translate(0.0f, hudCy, 0.5f));
        DrawQuad(m_hudGpu->srv, hudMvp, 1.0f, 1.0f, -1.0f /*disable rounded SDF*/, false, 0.0f);
    }

    void RenderFrame() {
        int64_t now = NowQpc();
        float dt = QpcDeltaSec(m_lastFrameQpc, now);
        m_lastFrameQpc = now;

        // Spring animation toward m_selectedIndex
        float target = static_cast<float>(m_selectedIndex);
        float force = (target - m_scrollPos) * 190.0f;
        m_scrollVel = (m_scrollVel + force * dt) * expf(-19.0f * dt);
        m_scrollPos += m_scrollVel * dt;
        if (fabsf(target - m_scrollPos) < 0.001f && fabsf(m_scrollVel) < 0.001f) {
            m_scrollPos = target;
            m_scrollVel = 0.0f;
        }
        m_openAnim = std::min(1.0f, m_openAnim + dt * 7.5f);
        if (m_settings.background == BackdropMode::Desktop) {
            SetBackdropOpacity(m_openAnim);
        }

        float bgAlpha = 0.0f;
        if (m_settings.background == BackdropMode::Solid) bgAlpha = 0.94f;
        else bgAlpha = (m_settings.dimOpacity / 100.0f) * m_openAnim;

        const float clearCol[4] = {0.0f, 0.0f, 0.0f, bgAlpha};
        m_ctx->ClearRenderTargetView(m_rtv, clearCol);
        m_ctx->OMSetRenderTargets(1, &m_rtv, nullptr);

        D3D11_VIEWPORT vp{0, 0, static_cast<float>(m_width), static_cast<float>(m_height), 0.0f, 1.0f};
        m_ctx->RSSetViewports(1, &vp);
        m_ctx->RSSetState(m_rsState);
        m_ctx->OMSetBlendState(m_blendState, nullptr, 0xFFFFFFFF);
        m_ctx->IASetInputLayout(m_layout);
        UINT stride = sizeof(Vertex), offset = 0;
        m_ctx->IASetVertexBuffers(0, 1, &m_vb, &stride, &offset);
        m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        m_ctx->VSSetShader(m_vs, nullptr, 0);
        m_ctx->PSSetShader(m_ps, nullptr, 0);
        m_ctx->PSSetSamplers(0, 1, &m_sampler);

        const float focal = m_width * 0.95f;
        Mat4 proj = FocalPerspective(static_cast<float>(m_width), static_cast<float>(m_height),
                                     focal, 10.0f, 20000.0f);

        int total = static_cast<int>(m_cardTextures.size());
        std::vector<int> order(total);
        for (int i = 0; i < total; ++i) order[i] = i;
        // Draw far cards first, closest to scrollPos last
        std::sort(order.begin(), order.end(), [&](int a, int b) {
            return fabsf(a - m_scrollPos) > fabsf(b - m_scrollPos);
        });

        m_hitRects.assign(total, {});

        for (int idx : order) {
            auto& gpu = m_cardTextures[idx];
            if (!gpu || !gpu->srv) continue;

            float shade = 1.0f, opacity = 1.0f;
            Mat4 world = ComputeCardWorldMatrix(idx, m_scrollPos, total, m_openAnim,
                                                shade, opacity, false);
            if (opacity < 0.01f) continue;

            Mat4 mvp = Mul(world, proj);
            UpdateHitRect(idx, mvp, total);

            if (idx == m_hoverItem) shade = std::min(1.10f, shade + 0.08f);

            // Glossy floor reflection directly below each card's bottom edge (iTab style)
            if (m_settings.style == SwitcherStyle::ITab) {
                float rShade = 1.0f, rOp = 1.0f;
                Mat4 refl = ComputeCardWorldMatrix(idx, m_scrollPos, total, m_openAnim,
                                                   rShade, rOp, true);
                Mat4 reflMvp = Mul(refl, proj);
                DrawQuad(gpu->srv, reflMvp, shade * 0.9f, opacity * m_openAnim, 0.018f, true, 0.08f);
            }

            float borderA = (idx == m_selectedIndex) ? 0.45f : 0.20f;
            DrawQuad(gpu->srv, mvp, shade, opacity, 0.018f, false, borderA);
        }

        // Draw exact iTab caption + pill scrollbar HUD at bottom
        RenderCaptionHUD(m_openAnim * m_openAnim);

        m_swapChain->Present(1, 0);

        if (m_openAnim >= 1.0f && fabsf(target - m_scrollPos) < 0.001f && m_scrollVel == 0.0f) {
            StopAnimTimer();
        }
    }

    void DrawQuad(ID3D11ShaderResourceView* srv, const Mat4& mvp,
                  float shade, float alpha, float radius, bool isRefl, float borderAlpha) {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(m_ctx->Map(m_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            auto* cb = reinterpret_cast<CardCB*>(mapped.pData);
            cb->mvp = mvp;
            cb->tint[0] = cb->tint[1] = cb->tint[2] = shade;
            cb->tint[3] = alpha;
            cb->params[0] = radius;
            cb->params[1] = isRefl ? 1.0f : 0.0f;
            cb->params[2] = m_cardAspect;
            cb->params[3] = borderAlpha;
            m_ctx->Unmap(m_cb, 0);
        }
        m_ctx->VSSetConstantBuffers(0, 1, &m_cb);
        m_ctx->PSSetConstantBuffers(0, 1, &m_cb);
        m_ctx->PSSetShaderResources(0, 1, &srv);
        m_ctx->Draw(6, 0);
    }

    void UpdateHitRect(int idx, const Mat4& mvp, int total) {
        const float corners[4][3] = {
            {-0.5f,  0.5f, 0.0f},
            { 0.5f,  0.5f, 0.0f},
            {-0.5f, -0.5f, 0.0f},
            { 0.5f, -0.5f, 0.0f},
        };
        float minX = 1e9f, minY = 1e9f, maxX = -1e9f, maxY = -1e9f;
        for (auto& c : corners) {
            float x = c[0] * mvp.m[0][0] + c[1] * mvp.m[1][0] + c[2] * mvp.m[2][0] + mvp.m[3][0];
            float y = c[0] * mvp.m[0][1] + c[1] * mvp.m[1][1] + c[2] * mvp.m[2][1] + mvp.m[3][1];
            float w = c[0] * mvp.m[0][3] + c[1] * mvp.m[1][3] + c[2] * mvp.m[2][3] + mvp.m[3][3];
            if (w <= 0.01f) continue;
            float sx = (x / w * 0.5f + 0.5f) * m_width;
            float sy = (-y / w * 0.5f + 0.5f) * m_height;
            minX = std::min(minX, sx); maxX = std::max(maxX, sx);
            minY = std::min(minY, sy); maxY = std::max(maxY, sy);
        }
        if (minX < maxX && minY < maxY) {
            CardScreenRect r;
            r.minX = minX; r.minY = minY; r.maxX = maxX; r.maxY = maxY;
            r.valid = true;
            r.itemIndex = idx;
            r.canClose = (idx < static_cast<int>(m_desktops.size()) && m_desktops.size() > 1);
            r.closeMinX = maxX - 36.0f;
            r.closeMaxX = maxX - 6.0f;
            r.closeMinY = minY + 6.0f;
            r.closeMaxY = minY + 36.0f;
            m_hitRects[idx] = r;
        }
        (void)total;
    }

    void HitTest(float x, float y, int& outItem, int& outClose) const {
        outItem = -1;
        outClose = -1;
        // Iterate from closest to m_scrollPos first
        std::vector<int> order(m_hitRects.size());
        for (size_t i = 0; i < order.size(); ++i) order[i] = static_cast<int>(i);
        std::sort(order.begin(), order.end(), [&](int a, int b) {
            return fabsf(a - m_scrollPos) < fabsf(b - m_scrollPos);
        });
        for (int idx : order) {
            const auto& r = m_hitRects[idx];
            if (!r.valid) continue;
            if (x >= r.minX && x <= r.maxX && y >= r.minY && y <= r.maxY) {
                outItem = idx;
                if (r.canClose && x >= r.closeMinX && x <= r.closeMaxX &&
                    y >= r.closeMinY && y <= r.closeMaxY) {
                    outClose = idx;
                }
                return;
            }
        }
    }

    HWND m_hwnd = nullptr;
    HWND m_backdrop = nullptr;
    std::vector<HTHUMBNAIL> m_desktopThumbnails;
    BYTE m_backdropOpacity = 0;
    ModSettings m_settings;
    VirtualDesktopController m_vd;

    RECT m_monRect{};
    int m_width = 1920;
    int m_height = 1080;
    int m_scWidth = 0;
    int m_scHeight = 0;

    ID3D11Device* m_dev = nullptr;
    ID3D11DeviceContext* m_ctx = nullptr;
    ID3D11VertexShader* m_vs = nullptr;
    ID3D11PixelShader* m_ps = nullptr;
    ID3D11InputLayout* m_layout = nullptr;
    ID3D11Buffer* m_vb = nullptr;
    ID3D11Buffer* m_cb = nullptr;
    ID3D11RasterizerState* m_rsState = nullptr;
    ID3D11SamplerState* m_sampler = nullptr;
    ID3D11BlendState* m_blendState = nullptr;

    IDXGISwapChain1* m_swapChain = nullptr;
    ID3D11RenderTargetView* m_rtv = nullptr;
    IDCompositionDevice* m_dcompDevice = nullptr;
    IDCompositionTarget* m_dcompTarget = nullptr;
    IDCompositionVisual* m_dcompVisual = nullptr;

    IWICImagingFactory* m_wicFactory = nullptr;
    ID2D1Factory* m_d2dFactory = nullptr;
    IDWriteFactory* m_dwriteFactory = nullptr;
    IDWriteTextFormat* m_textFmtBig = nullptr;
    IDWriteTextFormat* m_textFmtTitle = nullptr;
    IDWriteTextFormat* m_textFmtSub = nullptr;
    IDWriteTextFormat* m_hudFontTitle = nullptr;
    IDWriteTextFormat* m_hudFontSub = nullptr;
    IWICBitmap* m_hudWicBmp = nullptr;
    ID2D1RenderTarget* m_hudRt = nullptr;
    std::unique_ptr<CardGPU> m_hudGpu;
    int m_hudW = 0;
    int m_hudH = 0;
    D2D1_RECT_F m_closeOthersRect{};
    bool m_closeOthersValid = false;
    bool m_hoverCloseOthers = false;

    std::unordered_map<GUID, SnapshotCPU, GuidHash, GuidEq> m_snapshots;
    std::vector<VirtualDesktopEntry> m_desktops;
    std::vector<std::unique_ptr<CardGPU>> m_cardTextures;
    std::vector<CardScreenRect> m_hitRects;

    int m_currentDesktopIdx = 0;
    int m_selectedIndex = 0;
    int m_hoverItem = -1;
    int m_hoverClose = -1;
    float m_scrollPos = 0.0f;
    float m_scrollVel = 0.0f;
    float m_openAnim = 0.0f;
    float m_cardAspect = 16.0f / 9.0f;
    int64_t m_lastFrameQpc = 0;
    bool m_animTimerRunning = false;

    bool m_hudDirty = true;
    int m_hudLastTotal = -1;
    int m_hudLastDesktopCount = -1;
    int m_hudLastSelected = -1;
    bool m_hudLastHoverCloseOthers = false;
    float m_hudLastScrollPos = -999.0f;
    float m_hudLastOpacity = -1.0f;

    GUID m_lastSnapDesktopId{};
    DWORD m_lastSnapInputTick = 0;
    bool m_hasLastSnapInfo = false;
};

SwitcherOverlay* g_overlay = nullptr;

LRESULT CALLBACK OverlayWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_APP_START:
            if (g_overlay) g_overlay->Open(wParam != 0);
            return 0;
        case WM_APP_STEP:
            if (g_overlay) g_overlay->Step(static_cast<int>(static_cast<INT_PTR>(wParam)));
            return 0;
        case WM_APP_COMMIT:
            if (g_overlay) g_overlay->Commit(wParam != 0);
            return 0;
        case WM_APP_CANCEL:
            if (g_overlay) g_overlay->Cancel();
            return 0;
        case WM_APP_RELOAD_SETTINGS:
            if (g_overlay) g_overlay->ReloadSettings();
            return 0;
        case WM_TIMER:
            if (g_overlay) {
                if (wParam == kTimerAnimId) g_overlay->OnAnimTimer();
                else if (wParam == kTimerCacheId) g_overlay->OnCacheTimer();
            }
            return 0;
        case WM_MOUSEMOVE:
            if (g_overlay) g_overlay->OnMouseMove(static_cast<short>(LOWORD(lParam)),
                                                  static_cast<short>(HIWORD(lParam)));
            return 0;
        case WM_LBUTTONDOWN:
            if (g_overlay) g_overlay->OnLButtonDown(static_cast<short>(LOWORD(lParam)),
                                                    static_cast<short>(HIWORD(lParam)));
            return 0;
        case WM_MBUTTONDOWN:
            if (g_overlay) g_overlay->OnMButtonDown(static_cast<short>(LOWORD(lParam)),
                                                    static_cast<short>(HIWORD(lParam)));
            return 0;
        case WM_MOUSEWHEEL:
            if (g_overlay) g_overlay->OnWheel(GET_WHEEL_DELTA_WPARAM(wParam));
            return 0;
        case WM_ACTIVATE:
            if (LOWORD(wParam) == WA_INACTIVE && g_open.load() && g_overlay) {
                g_overlay->Cancel();
            }
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

DWORD WINAPI UiThreadProc(LPVOID readyEv) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    HMODULE combase = LoadLibraryW(L"combase.dll");
    if (combase) {
        g_pWindowsGetStringRawBuffer = reinterpret_cast<PFN_WindowsGetStringRawBuffer>(
            GetProcAddress(combase, "WindowsGetStringRawBuffer"));
        g_pWindowsDeleteString = reinterpret_cast<PFN_WindowsDeleteString>(
            GetProcAddress(combase, "WindowsDeleteString"));
    }

    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = OverlayWndProc;
    wc.hInstance = g_module;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"WinTab3DDesktopsOverlay";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP,
        wc.lpszClassName, L"WinTab3DDesktops", WS_POPUP,
        0, 0, 100, 100, nullptr, nullptr, g_module, nullptr);

    WNDCLASSEXW bwc{sizeof(bwc)};
    bwc.lpfnWndProc = DefWindowProcW;
    bwc.hInstance = g_module;
    bwc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    bwc.lpszClassName = L"WinTab3DDesktopsBackdrop";
    RegisterClassExW(&bwc);

    HWND backdropHwnd = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP,
        bwc.lpszClassName, L"", WS_POPUP,
        0, 0, 0, 0, nullptr, nullptr, g_module, nullptr);

    BOOL disableTrans = TRUE;
    DWM_WINDOW_CORNER_PREFERENCE corners = DWMWCP_DONOTROUND;
    if (hwnd) {
        DwmSetWindowAttribute(hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &disableTrans, sizeof(disableTrans));
        DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof(corners));
    }
    if (backdropHwnd) {
        DwmSetWindowAttribute(backdropHwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &disableTrans, sizeof(disableTrans));
        DwmSetWindowAttribute(backdropHwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof(corners));
    }

    SwitcherOverlay overlay;
    if (hwnd && overlay.Init(hwnd, backdropHwnd)) {
        g_overlayWnd = hwnd;
        g_overlay = &overlay;
        overlay.UpdateCacheTimer();
        g_ready = true;
    } else {
        Wh_Log(L"Overlay Init failed");
    }

    SetEvent(reinterpret_cast<HANDLE>(readyEv));

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    g_ready = false;
    g_overlay = nullptr;
    g_overlayWnd = nullptr;
    overlay.Cleanup();
    if (backdropHwnd) DestroyWindow(backdropHwnd);
    UnregisterClassW(bwc.lpszClassName, g_module);
    UnregisterClassW(wc.lpszClassName, g_module);
    CoUninitialize();
    return 0;
}

} // namespace

BOOL WhTool_ModInit() {
    Wh_Log(L"Initializing Win+Tab Flip 3D");
    g_module = GetModuleHandleW(nullptr);

    HANDLE uiReady = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    g_uiThread = CreateThread(nullptr, 0, UiThreadProc, uiReady, 0, nullptr);
    if (uiReady) {
        WaitForSingleObject(uiReady, 5000);
        CloseHandle(uiReady);
    }

    HANDLE hookReady = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    DWORD hookTid = 0;
    g_hookThread = CreateThread(nullptr, 0, HookThreadProc, hookReady, 0, &hookTid);
    g_hookThreadId = hookTid;
    if (hookReady) {
        WaitForSingleObject(hookReady, 5000);
        CloseHandle(hookReady);
    }

    return g_ready.load();
}

void WhTool_ModUninit() {
    Wh_Log(L"Uninitializing Win+Tab 3D Desktop Switcher");
    g_ready = false;
    g_open = false;

    if (g_hookThreadId.load()) {
        PostThreadMessageW(g_hookThreadId.load(), WM_QUIT, 0, 0);
    }
    if (g_hookThread) {
        WaitForSingleObject(g_hookThread, 3000);
        CloseHandle(g_hookThread);
        g_hookThread = nullptr;
    }
    g_hookThreadId = 0;

    if (g_overlayWnd) {
        PostMessageW(g_overlayWnd, WM_CLOSE, 0, 0);
    }
    if (g_uiThread) {
        WaitForSingleObject(g_uiThread, 3000);
        CloseHandle(g_uiThread);
        g_uiThread = nullptr;
    }
}

void WhTool_ModSettingsChanged() {
    if (g_overlayWnd) {
        PostMessageW(g_overlayWnd, WM_APP_RELOAD_SETTINGS, 0, 0);
    }
}

// Windhawk tool-mod launcher pattern (dedicated windhawk.exe -tool-mod process)
bool g_isToolModProcessLauncher = false;
HANDLE g_toolModProcessMutex = nullptr;

void WINAPI EntryPoint_Hook() {
    Wh_Log(L">");
    ExitThread(0);
}

BOOL Wh_ModInit() {
    bool isService = false;
    bool isToolModProcess = false;
    bool isCurrentToolModProcess = false;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) {
        Wh_Log(L"CommandLineToArgvW failed");
        return FALSE;
    }

    for (int i = 1; i < argc; i++) {
        if (wcscmp(argv[i], L"-service") == 0) {
            isService = true;
            break;
        }
    }

    for (int i = 1; i < argc - 1; i++) {
        if (wcscmp(argv[i], L"-tool-mod") == 0) {
            isToolModProcess = true;
            if (wcscmp(argv[i + 1], WH_MOD_ID) == 0) {
                isCurrentToolModProcess = true;
            }
            break;
        }
    }

    LocalFree(argv);

    if (isService) {
        return FALSE;
    }

    if (isCurrentToolModProcess) {
        g_toolModProcessMutex = CreateMutexW(nullptr, TRUE, L"windhawk-tool-mod_" WH_MOD_ID);
        if (!g_toolModProcessMutex) {
            Wh_Log(L"CreateMutex failed");
            ExitProcess(1);
        }
        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            Wh_Log(L"Tool mod already running (%s)", WH_MOD_ID);
            ExitProcess(1);
        }
        if (!WhTool_ModInit()) {
            ExitProcess(1);
        }

        IMAGE_DOS_HEADER* dosHeader = reinterpret_cast<IMAGE_DOS_HEADER*>(GetModuleHandleW(nullptr));
        IMAGE_NT_HEADERS* ntHeaders = reinterpret_cast<IMAGE_NT_HEADERS*>(
            reinterpret_cast<BYTE*>(dosHeader) + dosHeader->e_lfanew);
        DWORD entryPointRVA = ntHeaders->OptionalHeader.AddressOfEntryPoint;
        void* entryPoint = reinterpret_cast<BYTE*>(dosHeader) + entryPointRVA;
        Wh_SetFunctionHook(entryPoint, reinterpret_cast<void*>(EntryPoint_Hook), nullptr);
        return TRUE;
    }

    if (isToolModProcess) {
        return FALSE;
    }

    g_isToolModProcessLauncher = true;
    return TRUE;
}

void Wh_ModAfterInit() {
    if (!g_isToolModProcessLauncher) return;

    WCHAR currentProcessPath[MAX_PATH];
    switch (GetModuleFileNameW(nullptr, currentProcessPath, ARRAYSIZE(currentProcessPath))) {
        case 0:
        case ARRAYSIZE(currentProcessPath):
            return;
    }

    WCHAR commandLine[MAX_PATH + 2 + (sizeof(L" -tool-mod \"" WH_MOD_ID "\"") / sizeof(WCHAR)) - 1];
    swprintf_s(commandLine, L"\"%s\" -tool-mod \"%s\"", currentProcessPath, WH_MOD_ID);

    HMODULE kernelModule = GetModuleHandleW(L"kernelbase.dll");
    if (!kernelModule) kernelModule = GetModuleHandleW(L"kernel32.dll");
    if (!kernelModule) return;

    using CreateProcessInternalW_t = BOOL(WINAPI*)(
        HANDLE, LPCWSTR, LPWSTR, LPSECURITY_ATTRIBUTES, LPSECURITY_ATTRIBUTES,
        BOOL, DWORD, LPVOID, LPCWSTR, LPSTARTUPINFOW, LPPROCESS_INFORMATION, PHANDLE);
    auto pCreateProcessInternalW = reinterpret_cast<CreateProcessInternalW_t>(
        GetProcAddress(kernelModule, "CreateProcessInternalW"));
    if (!pCreateProcessInternalW) return;

    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_FORCEOFFFEEDBACK;
    PROCESS_INFORMATION pi{};
    if (pCreateProcessInternalW(nullptr, currentProcessPath, commandLine,
                                nullptr, nullptr, FALSE, NORMAL_PRIORITY_CLASS,
                                nullptr, nullptr, &si, &pi, nullptr)) {
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
}

void Wh_ModSettingsChanged() {
    if (g_isToolModProcessLauncher) return;
    WhTool_ModSettingsChanged();
}

void Wh_ModUninit() {
    if (g_isToolModProcessLauncher) return;
    WhTool_ModUninit();
    ExitProcess(0);
}
