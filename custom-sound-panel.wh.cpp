// ==WindhawkMod==
// @id              custom-sound-panel
// @name            Custom Sound Panel
// @description     Probe build: logs the Quick Settings sound page tree and the audio devices, changes nothing
// @version         0.0.2
// @author          Kiologyn
// @github          https://github.com/Kiologyn
// @homepage        https://github.com/Kiologyn/custom-sound-panel
// @license         GPL-3.0
// @include         ShellHost.exe
// @architecture    x86-64
// @compilerOptions -lole32 -loleaut32 -lruntimeobject
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# Custom Sound Panel (probe)

Development build. It does not change anything on screen: it writes the
structure of the Quick Settings panels and the list of audio devices to the
log, so the real mod can be built on top of the system's own sound page.
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- maxDumps: 40
  $name: Maximum tree dumps
  $description: How many times the panel tree is written to the log per session.
*/
// ==/WindhawkModSettings==

#include <inspectable.h>

#pragma push_macro("GetCurrentTime")
#undef GetCurrentTime

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/Windows.UI.Xaml.Automation.h>
#include <winrt/Windows.UI.Xaml.Controls.Primitives.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Media.h>

#pragma pop_macro("GetCurrentTime")

#include <windhawk_utils.h>

#include <initguid.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mmdeviceapi.h>

#include <cstdarg>
#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace wf = winrt::Windows::Foundation;
namespace wux = winrt::Windows::UI::Xaml;
namespace wuxc = winrt::Windows::UI::Xaml::Controls;
namespace wuxcp = winrt::Windows::UI::Xaml::Controls::Primitives;
namespace wuxm = winrt::Windows::UI::Xaml::Media;

namespace {

// Probe only: the shared debug-output reader may be taken by another tool, so
// every line also goes to %TEMP%\custom-sound-panel.log.
std::mutex g_logMutex;

void Log(const wchar_t* format, ...) {
    wchar_t buf[2048];
    va_list args;
    va_start(args, format);
    _vsnwprintf_s(buf, _TRUNCATE, format, args);
    va_end(args);
    Wh_Log(L"%ls", buf);

    std::lock_guard<std::mutex> lock(g_logMutex);
    wchar_t path[MAX_PATH];
    DWORD n = GetTempPathW(MAX_PATH, path);
    if (!n || n > MAX_PATH - 32) {
        return;
    }
    wcscat_s(path, L"custom-sound-panel.log");
    HANDLE file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t line[2100];
    swprintf_s(line, L"%02u:%02u:%02u.%03u %ls\r\n", t.wHour, t.wMinute, t.wSecond,
               t.wMilliseconds, buf);
    char utf8[6400];
    int len = WideCharToMultiByte(CP_UTF8, 0, line, -1, utf8, sizeof(utf8), nullptr, nullptr);
    if (len > 1) {
        DWORD written;
        WriteFile(file, utf8, len - 1, &written, nullptr);
    }
    CloseHandle(file);
}

std::atomic<DWORD> g_xamlThreadId{0};
std::atomic<bool> g_discoveryHooked{false};
int g_maxDumps = 40;

// XAML thread only.
struct Watch {
    winrt::weak_ref<wux::FrameworkElement> view;
    wux::DispatcherTimer timer{nullptr};
    std::wstring lastSignature;
};
std::vector<Watch>* g_watches = nullptr;
int g_dumps = 0;
bool g_devicesLogged = false;

// ---------------------------------------------------------------------------
// Audio devices
// ---------------------------------------------------------------------------

const wchar_t* StateName(DWORD state) {
    switch (state) {
        case DEVICE_STATE_ACTIVE: return L"active";
        case DEVICE_STATE_DISABLED: return L"disabled";
        case DEVICE_STATE_NOTPRESENT: return L"notpresent";
        case DEVICE_STATE_UNPLUGGED: return L"unplugged";
    }
    return L"?";
}

std::wstring DefaultId(IMMDeviceEnumerator* e, EDataFlow flow, ERole role) {
    winrt::com_ptr<IMMDevice> device;
    if (FAILED(e->GetDefaultAudioEndpoint(flow, role, device.put()))) {
        return L"";
    }
    LPWSTR id = nullptr;
    std::wstring result;
    if (SUCCEEDED(device->GetId(&id))) {
        result = id;
        CoTaskMemFree(id);
    }
    return result;
}

void LogDevices() {
    winrt::com_ptr<IMMDeviceEnumerator> e;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr,
                                  CLSCTX_ALL, IID_PPV_ARGS(e.put()));
    if (FAILED(hr)) {
        Log(L"devices: MMDeviceEnumerator failed %08X", hr);
        return;
    }
    for (EDataFlow flow : {eRender, eCapture}) {
        std::wstring console = DefaultId(e.get(), flow, eConsole);
        std::wstring multimedia = DefaultId(e.get(), flow, eMultimedia);
        std::wstring comms = DefaultId(e.get(), flow, eCommunications);
        winrt::com_ptr<IMMDeviceCollection> list;
        if (FAILED(e->EnumAudioEndpoints(flow, DEVICE_STATEMASK_ALL,
                                         list.put()))) {
            continue;
        }
        UINT count = 0;
        list->GetCount(&count);
        Log(L"devices: %ls, %u endpoints",
               flow == eRender ? L"output" : L"input", count);
        for (UINT i = 0; i < count; i++) {
            winrt::com_ptr<IMMDevice> device;
            if (FAILED(list->Item(i, device.put()))) {
                continue;
            }
            LPWSTR id = nullptr;
            device->GetId(&id);
            DWORD state = 0;
            device->GetState(&state);
            std::wstring name = L"?";
            winrt::com_ptr<IPropertyStore> props;
            if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, props.put()))) {
                PROPVARIANT v;
                PropVariantInit(&v);
                if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &v)) &&
                    v.vt == VT_LPWSTR) {
                    name = v.pwszVal;
                }
                PropVariantClear(&v);
            }
            std::wstring roles;
            if (id && console == id) roles += L" [console]";
            if (id && multimedia == id) roles += L" [multimedia]";
            if (id && comms == id) roles += L" [comms]";
            Log(L"  %-10ls %ls%ls  id=%ls", StateName(state), name.c_str(),
                   roles.c_str(), id ? id : L"?");
            if (id) {
                CoTaskMemFree(id);
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Tree dump
// ---------------------------------------------------------------------------

std::wstring Describe(wux::DependencyObject const& obj) {
    std::wstring s{winrt::get_class_name(obj)};
    auto fe = obj.try_as<wux::FrameworkElement>();
    if (!fe) {
        return s;
    }
    if (auto name = fe.Name(); !name.empty()) {
        s += L" #" + std::wstring{name};
    }
    if (auto an = wux::Automation::AutomationProperties::GetName(fe);
        !an.empty()) {
        s += L" a=\"" + std::wstring{an} + L"\"";
    }
    if (auto aid = wux::Automation::AutomationProperties::GetAutomationId(fe);
        !aid.empty()) {
        s += L" aid=" + std::wstring{aid};
    }
    if (auto tb = obj.try_as<wuxc::TextBlock>()) {
        s += L" text=\"" + std::wstring{tb.Text()} + L"\"";
    }
    if (auto cc = obj.try_as<wuxc::ContentControl>()) {
        if (auto str = cc.Content().try_as<winrt::hstring>()) {
            s += L" content=\"" + std::wstring{*str} + L"\"";
        } else if (auto c = cc.Content()) {
            s += L" content:" + std::wstring{winrt::get_class_name(c)};
        }
    }
    if (auto tb = obj.try_as<wuxcp::ToggleButton>()) {
        auto checked = tb.IsChecked();
        s += checked ? (checked.Value() ? L" checked" : L" unchecked")
                     : L" indeterminate";
    }
    if (auto sel = obj.try_as<wuxcp::SelectorItem>()) {
        s += sel.IsSelected() ? L" selected" : L"";
    }
    if (auto ts = obj.try_as<wuxc::ToggleSwitch>()) {
        s += ts.IsOn() ? L" on" : L" off";
    }
    if (auto rb = obj.try_as<wuxcp::RangeBase>()) {
        s += L" value=" + std::to_wstring(rb.Value());
    }
    if (auto ic = obj.try_as<wuxc::ItemsControl>()) {
        s += L" items=" + std::to_wstring(ic.Items().Size());
        if (auto src = ic.ItemsSource()) {
            s += L" source:" + std::wstring{winrt::get_class_name(src)};
        }
    }
    if (fe.Visibility() == wux::Visibility::Collapsed) {
        s += L" COLLAPSED";
    }
    if (auto dc = fe.DataContext()) {
        auto parent = wuxm::VisualTreeHelper::GetParent(fe)
                          .try_as<wux::FrameworkElement>();
        if (!parent || parent.DataContext() != dc) {
            s += L" dc:" + std::wstring{winrt::get_class_name(dc)};
        }
    }
    wchar_t size[64];
    swprintf_s(size, L" %.0fx%.0f", fe.ActualWidth(), fe.ActualHeight());
    s += size;
    return s;
}

void Walk(wux::DependencyObject const& obj, int depth,
          std::function<void(wux::DependencyObject const&, int)> const& fn) {
    if (!obj || depth > 80) {
        return;
    }
    fn(obj, depth);
    int n = wuxm::VisualTreeHelper::GetChildrenCount(obj);
    for (int i = 0; i < n; i++) {
        Walk(wuxm::VisualTreeHelper::GetChild(obj, i), depth + 1, fn);
    }
}

std::vector<wux::DependencyObject> Roots(wux::FrameworkElement const& view) {
    std::vector<wux::DependencyObject> roots;
    auto xamlRoot = view.XamlRoot();
    if (xamlRoot && xamlRoot.Content()) {
        roots.push_back(xamlRoot.Content());
        for (auto popup :
             wuxm::VisualTreeHelper::GetOpenPopupsForXamlRoot(xamlRoot)) {
            roots.push_back(popup.Child());
        }
    } else {
        roots.push_back(view);
    }
    return roots;
}

// Cheap description of what is in the tree, to dump only when it changes.
std::wstring Signature(std::vector<wux::DependencyObject> const& roots) {
    std::wstring sig;
    for (auto const& root : roots) {
        Walk(root, 0, [&](wux::DependencyObject const& o, int depth) {
            sig += std::to_wstring(depth);
            sig += winrt::get_class_name(o);
            if (auto tb = o.try_as<wuxc::TextBlock>()) {
                sig += tb.Text();
            }
            if (auto fe = o.try_as<wux::UIElement>();
                fe && fe.Visibility() == wux::Visibility::Collapsed) {
                sig += L"-";
            }
        });
    }
    return sig;
}

void Dump(std::vector<wux::DependencyObject> const& roots) {
    g_dumps++;
    Log(L"===== dump %d, %zu root(s) =====", g_dumps, roots.size());
    int lines = 0;
    for (auto const& root : roots) {
        Walk(root, 0, [&](wux::DependencyObject const& o, int depth) {
            if (lines++ > 4000) {
                return;
            }
            try {
                Log(L"%*ls%ls", depth, L"", Describe(o).c_str());
            } catch (...) {
                Log(L"%*ls<describe threw %08X>", depth, L"",
                       winrt::to_hresult());
            }
        });
    }
    Log(L"===== end dump %d (%d lines) =====", g_dumps, lines);
}

void Tick(Watch& watch) {
    auto view = watch.view.get();
    if (!view) {
        watch.timer.Stop();
        Log(L"view gone, watch stopped");
        return;
    }
    if (g_dumps >= g_maxDumps) {
        return;
    }
    auto roots = Roots(view);
    std::wstring sig = Signature(roots);
    if (sig != watch.lastSignature) {
        watch.lastSignature = std::move(sig);
        Dump(roots);
    }
}

void StartWatch(wux::FrameworkElement const& view) {
    if (!g_watches) {
        g_watches = new std::vector<Watch>();
    }
    for (auto& w : *g_watches) {
        if (w.view.get() == view) {
            return;
        }
    }
    Log(L"view found: %ls, starting watch",
           winrt::get_class_name(view).c_str());
    g_watches->push_back(Watch{winrt::make_weak(view), nullptr, L""});
    size_t index = g_watches->size() - 1;
    auto timer = wux::DispatcherTimer();
    timer.Interval(std::chrono::milliseconds(500));
    timer.Tick([index](wf::IInspectable const&, wf::IInspectable const&) {
        try {
            if (g_watches && index < g_watches->size()) {
                Tick((*g_watches)[index]);
            }
        } catch (...) {
            Log(L"tick threw %08X", winrt::to_hresult());
        }
    });
    (*g_watches)[index].timer = timer;
    timer.Start();

    if (!g_devicesLogged) {
        g_devicesLogged = true;
        LogDevices();
    }
}

void StopWatches() {
    if (!g_watches) {
        return;
    }
    for (auto& w : *g_watches) {
        if (w.timer) {
            w.timer.Stop();
        }
    }
    delete g_watches;
    g_watches = nullptr;
}

// ---------------------------------------------------------------------------
// Running code on the XAML thread (for unload)
// ---------------------------------------------------------------------------

BOOL CALLBACK FirstThreadWindow(HWND hwnd, LPARAM lParam) {
    *reinterpret_cast<HWND*>(lParam) = hwnd;
    return FALSE;
}

bool RunOnXamlThread(std::function<void()> fn) {
    static const UINT kRunMsg =
        RegisterWindowMessage(L"Windhawk_RunFromWindowThread_" WH_MOD_ID);
    struct RunParam {
        std::function<void()>* fn;
        bool ran;
    };
    DWORD threadId = g_xamlThreadId.load();
    if (!threadId) {
        return true;
    }
    HWND target = nullptr;
    EnumThreadWindows(threadId, FirstThreadWindow,
                      reinterpret_cast<LPARAM>(&target));
    if (!target || !kRunMsg) {
        return false;
    }
    HHOOK hook = SetWindowsHookEx(
        WH_CALLWNDPROC,
        [](int code, WPARAM wParam, LPARAM lParam) -> LRESULT {
            if (code == HC_ACTION) {
                auto* cwp = reinterpret_cast<const CWPSTRUCT*>(lParam);
                if (cwp->message == kRunMsg && cwp->lParam) {
                    auto* param = reinterpret_cast<RunParam*>(cwp->lParam);
                    if (!param->ran) {
                        param->ran = true;
                        try {
                            (*param->fn)();
                        } catch (...) {
                        }
                    }
                }
            }
            return CallNextHookEx(nullptr, code, wParam, lParam);
        },
        nullptr, threadId);
    if (!hook) {
        return false;
    }
    RunParam param{&fn, false};
    SendMessage(target, kRunMsg, 0, reinterpret_cast<LPARAM>(&param));
    UnhookWindowsHookEx(hook);
    return param.ran;
}

// ---------------------------------------------------------------------------
// Discovery: ControlCenterView::OnGotFocus in ControlCenter.dll
// ---------------------------------------------------------------------------

using OnGotFocus_t = int(WINAPI*)(void* pThis, void* args);
OnGotFocus_t ControlCenterView_OnGotFocus_Original;

int WINAPI ControlCenterView_OnGotFocus_Hook(void* pThis, void* args) {
    int ret = ControlCenterView_OnGotFocus_Original(pThis, args);
    try {
        wux::FrameworkElement view{nullptr};
        static_cast<::IUnknown*>(pThis)->QueryInterface(
            winrt::guid_of<wux::FrameworkElement>(), winrt::put_abi(view));
        if (view) {
            g_xamlThreadId.store(GetCurrentThreadId());
            StartWatch(view);
        }
    } catch (...) {
        Log(L"OnGotFocus hook threw %08X", winrt::to_hresult());
    }
    return ret;
}

void InstallDiscoveryHooks(HMODULE controlCenter, bool applyNow) {
    if (g_discoveryHooked.exchange(true)) {
        return;
    }
    WindhawkUtils::SYMBOL_HOOK hooks[] = {
        {
            {LR"(public: virtual int __cdecl winrt::impl::produce<struct winrt::ControlCenter::implementation::ControlCenterView,struct winrt::Windows::UI::Xaml::Controls::IControlOverrides>::OnGotFocus(void *))"},
            &ControlCenterView_OnGotFocus_Original,
            ControlCenterView_OnGotFocus_Hook,
        },
    };
    if (!WindhawkUtils::HookSymbols(controlCenter, hooks, ARRAYSIZE(hooks))) {
        Log(L"ControlCenterView::OnGotFocus not found");
        return;
    }
    if (applyNow && !Wh_ApplyHookOperations()) {
        Log(L"hook registered but not armed");
        return;
    }
    Log(L"ControlCenterView::OnGotFocus hooked");
}

bool IsControlCenterDll(LPCWSTR path) {
    const wchar_t* name = path;
    for (const wchar_t* p = path; *p; ++p) {
        if (*p == L'\\' || *p == L'/') {
            name = p + 1;
        }
    }
    return _wcsicmp(name, L"ControlCenter.dll") == 0 ||
           _wcsicmp(name, L"ControlCenter") == 0;
}

using LoadLibraryExW_t = decltype(&LoadLibraryExW);
LoadLibraryExW_t LoadLibraryExW_Original;

HMODULE WINAPI LoadLibraryExW_Hook(LPCWSTR path, HANDLE file, DWORD flags) {
    HMODULE result = LoadLibraryExW_Original(path, file, flags);
    if (result && path && !g_discoveryHooked.load() &&
        IsControlCenterDll(path)) {
        if (HMODULE module = GetModuleHandleW(L"ControlCenter.dll")) {
            InstallDiscoveryHooks(module, true);
        }
    }
    return result;
}

}  // namespace

BOOL Wh_ModInit() {
    Log(L">");
    g_maxDumps = Wh_GetIntSetting(L"maxDumps");
    if (g_maxDumps <= 0) {
        g_maxDumps = 40;
    }
    if (HMODULE module = GetModuleHandleW(L"ControlCenter.dll")) {
        InstallDiscoveryHooks(module, false);
        return TRUE;
    }
    HMODULE kernelBase = GetModuleHandleW(L"kernelbase.dll");
    auto target = kernelBase ? reinterpret_cast<LoadLibraryExW_t>(
                                   GetProcAddress(kernelBase, "LoadLibraryExW"))
                             : nullptr;
    if (target) {
        WindhawkUtils::SetFunctionHook(target, LoadLibraryExW_Hook,
                                       &LoadLibraryExW_Original);
        Log(L"waiting for ControlCenter.dll");
    }
    return TRUE;
}

void Wh_ModAfterInit() {
    if (!g_discoveryHooked.load()) {
        if (HMODULE module = GetModuleHandleW(L"ControlCenter.dll")) {
            InstallDiscoveryHooks(module, true);
        }
    }
}

void Wh_ModUninit() {
    Log(L">");
    for (int attempt = 0; attempt < 25; attempt++) {
        if (RunOnXamlThread(&StopWatches)) {
            return;
        }
        Sleep(200);
    }
    Log(L"could not reach the XAML thread to stop the watch");
}

BOOL Wh_ModSettingsChanged(BOOL* bReload) {
    *bReload = TRUE;
    return TRUE;
}
