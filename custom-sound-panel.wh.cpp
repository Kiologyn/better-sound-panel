// ==WindhawkMod==
// @id              custom-sound-panel
// @name            Custom Sound Panel
// @description     Reworks the Windows 11 Quick Settings sound page: input devices, disabled devices, volume sliders, a page that grows with its content, no Spatial sound
// @version         0.1.0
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
# Custom Sound Panel

Changes the Sound output page of Windows 11 Quick Settings (the arrow next to
the volume slider, or Win+Ctrl+V). The page keeps its own look: the mod
changes and adds elements instead of replacing it.

- **Output device**: the system list stays.
- **Input device**: a new section with the microphones, built the same way.
- **A click** makes a device the default device; a click on a disabled one
  enables it first.
- **Volume sliders** for the default output and input device, with a
  mute button.
- **On/off switch** on every device to disable or enable it.
- **Disabled devices**: the eye button next to a section title shows them,
  dimmed. Unplugged devices are not shown.
- **Right click** on a device: set as default, disable or enable.
- **Spatial sound** is hidden.
- **Volume mixer** stays as it is.
- **Hide on focus loss** (optional): Quick Settings take the focus when
  they open, also from the tray, and close as soon as another window
  takes it.
- **Taller page**: the page grows with its devices, up to twice the
  height of the main Quick Settings page, before it starts to scroll. It
  shrinks again when there is less to show.

Everything comes back as it was when the mod is disabled.
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- hideSpatialSound: true
  $name: Hide Spatial sound
- showInputDevices: true
  $name: Show input devices
  $description: Adds a section for microphones and other input devices.
- allowDisable: true
  $name: Disable and enable devices
  $description: >-
    The on/off switches, the eye button that shows disabled devices, and
    "Disable device" / "Enable device" in the right-click menu.
- hideOnFocusLoss: false
  $name: Hide on focus loss
  $description: >-
    Quick Settings take the focus when they open (also from the tray) and
    close as soon as another window takes it, also when that happens
    without a click outside the panel.
- pageHeight: 200
  $name: Maximum page height, %
  $description: >-
    How tall the sound page can grow to fit its devices, in percent of the
    system's height (the main Quick Settings page). 100 keeps the system
    height. It never grows past the screen.
*/
// ==/WindhawkModSettings==

#include <inspectable.h>

#pragma push_macro("GetCurrentTime")
#undef GetCurrentTime

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Text.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/Windows.UI.Xaml.Automation.h>
#include <winrt/Windows.UI.Xaml.Controls.Primitives.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Input.h>
#include <winrt/Windows.UI.Xaml.Media.h>

#pragma pop_macro("GetCurrentTime")

#include <windhawk_utils.h>

#include <initguid.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>

#include <cstdarg>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

namespace wf = winrt::Windows::Foundation;
namespace wux = winrt::Windows::UI::Xaml;
namespace wuxc = winrt::Windows::UI::Xaml::Controls;
namespace wuxcp = winrt::Windows::UI::Xaml::Controls::Primitives;
namespace wuxm = winrt::Windows::UI::Xaml::Media;

namespace {

// ===========================================================================
// Log
// ===========================================================================
//
// Wh_Log, and for development a copy in %TEMP%\custom-sound-panel.log: only
// when that file already exists, so users never get one. The shared
// debug-output reader can be taken by another tool; the file cannot.

void Log(const wchar_t* format, ...) {
    wchar_t buf[1024];
    va_list args;
    va_start(args, format);
    _vsnwprintf_s(buf, _TRUNCATE, format, args);
    va_end(args);
    Wh_Log(L"%ls", buf);

    wchar_t path[MAX_PATH];
    DWORD n = GetTempPathW(MAX_PATH, path);
    if (!n || n > MAX_PATH - 32) {
        return;
    }
    wcscat_s(path, L"custom-sound-panel.log");
    HANDLE file = CreateFileW(path, FILE_APPEND_DATA,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t line[1100];
    swprintf_s(line, L"%02u:%02u:%02u.%03u %ls\r\n", t.wHour, t.wMinute,
               t.wSecond, t.wMilliseconds, buf);
    char utf8[3300];
    int len = WideCharToMultiByte(CP_UTF8, 0, line, -1, utf8, sizeof(utf8),
                                  nullptr, nullptr);
    if (len > 1) {
        DWORD written;
        WriteFile(file, utf8, len - 1, &written, nullptr);
    }
    CloseHandle(file);
}

// ===========================================================================
// Settings
// ===========================================================================

struct Settings {
    bool hideSpatialSound = true;
    bool showInputDevices = true;
    bool allowDisable = true;
    int pageHeight = 200;
    bool hideOnFocusLoss = false;
};
Settings g_settings;

void ReadSettings() {
    g_settings.hideSpatialSound = Wh_GetIntSetting(L"hideSpatialSound");
    g_settings.showInputDevices = Wh_GetIntSetting(L"showInputDevices");
    g_settings.allowDisable = Wh_GetIntSetting(L"allowDisable");
    g_settings.pageHeight = Wh_GetIntSetting(L"pageHeight");
    g_settings.hideOnFocusLoss = Wh_GetIntSetting(L"hideOnFocusLoss");
    if (g_settings.pageHeight < 100) {
        g_settings.pageHeight = 100;
    } else if (g_settings.pageHeight > 400) {
        g_settings.pageHeight = 400;
    }
}

// ===========================================================================
// Audio devices
// ===========================================================================

// Undocumented, but stable since Windows 7 and used by the sound control
// panel itself, SoundSwitch, EarTrumpet and others. Only the last two
// methods are called; the others are declared to keep the vtable in order.
struct IPolicyConfig : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetMixFormat(PCWSTR, void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDeviceFormat(PCWSTR, INT, void**) = 0;
    virtual HRESULT STDMETHODCALLTYPE ResetDeviceFormat(PCWSTR) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDeviceFormat(PCWSTR, void*, void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetProcessingPeriod(PCWSTR, INT, PINT64,
                                                          PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetProcessingPeriod(PCWSTR, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetShareMode(PCWSTR, void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetShareMode(PCWSTR, void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPropertyValue(PCWSTR, INT, const void*,
                                                       PROPVARIANT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetPropertyValue(PCWSTR, INT, const void*,
                                                       PROPVARIANT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDefaultEndpoint(PCWSTR, ERole) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetEndpointVisibility(PCWSTR, INT) = 0;
};

// {f8679f50-850a-41cf-9c72-430f290290c8}
constexpr GUID IID_IPolicyConfig = {
    0xf8679f50, 0x850a, 0x41cf, {0x9c, 0x72, 0x43, 0x0f, 0x29, 0x02, 0x90, 0xc8}};

// {870af99c-171d-4f9e-af0d-e63df40c2bc9}
constexpr GUID CLSID_PolicyConfigClient = {
    0x870af99c, 0x171d, 0x4f9e, {0xaf, 0x0d, 0xe6, 0x3d, 0xf4, 0x0c, 0x2b, 0xc9}};

struct Device {
    std::wstring id;
    std::wstring name;
    bool active = false;  // otherwise disabled; unplugged/absent are skipped
};

struct Snapshot {
    std::vector<Device> outputs, inputs;
    std::wstring defaultOutput, defaultInput;

    std::vector<Device> const& List(EDataFlow flow) const {
        return flow == eRender ? outputs : inputs;
    }
    std::wstring const& Default(EDataFlow flow) const {
        return flow == eRender ? defaultOutput : defaultInput;
    }
};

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

winrt::com_ptr<IMMDeviceEnumerator> CreateEnumerator() {
    winrt::com_ptr<IMMDeviceEnumerator> e;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr,
                                  CLSCTX_ALL, IID_PPV_ARGS(e.put()));
    if (FAILED(hr)) {
        Log(L"MMDeviceEnumerator failed: %08X", hr);
        return nullptr;
    }
    return e;
}

std::vector<Device> ListDevices(IMMDeviceEnumerator* e, EDataFlow flow) {
    std::vector<Device> result;
    winrt::com_ptr<IMMDeviceCollection> list;
    if (FAILED(e->EnumAudioEndpoints(
            flow, DEVICE_STATE_ACTIVE | DEVICE_STATE_DISABLED, list.put()))) {
        return result;
    }
    UINT count = 0;
    list->GetCount(&count);
    for (UINT i = 0; i < count; i++) {
        winrt::com_ptr<IMMDevice> device;
        if (FAILED(list->Item(i, device.put()))) {
            continue;
        }
        Device d;
        LPWSTR id = nullptr;
        if (FAILED(device->GetId(&id))) {
            continue;
        }
        d.id = id;
        CoTaskMemFree(id);
        DWORD state = 0;
        device->GetState(&state);
        d.active = state == DEVICE_STATE_ACTIVE;
        winrt::com_ptr<IPropertyStore> props;
        if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, props.put()))) {
            PROPVARIANT v;
            PropVariantInit(&v);
            if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &v)) &&
                v.vt == VT_LPWSTR) {
                d.name = v.pwszVal;
            }
            PropVariantClear(&v);
        }
        if (d.name.empty()) {
            d.name = d.id;
        }
        result.push_back(std::move(d));
    }
    // Active first, then by name, so the list does not jump around.
    std::stable_sort(result.begin(), result.end(),
                     [](Device const& a, Device const& b) {
                         if (a.active != b.active) {
                             return a.active;
                         }
                         return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0;
                     });
    return result;
}

// Declared here: the mingw headers give the interface no __uuidof.
constexpr GUID kIID_IAudioEndpointVolume = {
    0x5cdf2c82, 0x841e, 0x4546, {0x97, 0x22, 0x0c, 0xf7, 0x40, 0x78, 0x22, 0x9a}};

winrt::com_ptr<IAudioEndpointVolume> EndpointVolume(std::wstring const& id) {
    auto e = id.empty() ? nullptr : CreateEnumerator();
    if (!e) {
        return nullptr;
    }
    winrt::com_ptr<IMMDevice> device;
    winrt::com_ptr<IAudioEndpointVolume> volume;
    HRESULT hr = e->GetDevice(id.c_str(), device.put());
    if (SUCCEEDED(hr)) {
        hr = device->Activate(kIID_IAudioEndpointVolume, CLSCTX_ALL, nullptr,
                              volume.put_void());
    }
    if (FAILED(hr)) {
        Log(L"volume of %ls: %08X", id.c_str(), hr);
        return nullptr;
    }
    return volume;
}

Snapshot ReadSnapshot() {
    Snapshot s;
    auto e = CreateEnumerator();
    if (!e) {
        return s;
    }
    s.outputs = ListDevices(e.get(), eRender);
    s.inputs = ListDevices(e.get(), eCapture);
    s.defaultOutput = DefaultId(e.get(), eRender, eConsole);
    s.defaultInput = DefaultId(e.get(), eCapture, eConsole);
    return s;
}

winrt::com_ptr<IPolicyConfig> PolicyConfig() {
    winrt::com_ptr<IPolicyConfig> config;
    HRESULT hr = CoCreateInstance(CLSID_PolicyConfigClient, nullptr, CLSCTX_ALL,
                                  IID_IPolicyConfig, config.put_void());
    if (FAILED(hr)) {
        Log(L"PolicyConfigClient failed: %08X", hr);
        return nullptr;
    }
    return config;
}

void SetDefault(std::wstring const& id, std::initializer_list<ERole> roles) {
    auto config = PolicyConfig();
    if (!config) {
        return;
    }
    for (ERole role : roles) {
        HRESULT hr = config->SetDefaultEndpoint(id.c_str(), role);
        Log(L"set default role %d: %08X  %ls", role, hr, id.c_str());
    }
}

void SetEnabled(std::wstring const& id, bool enabled) {
    auto config = PolicyConfig();
    if (!config) {
        return;
    }
    HRESULT hr = config->SetEndpointVisibility(id.c_str(), enabled);
    Log(L"%ls device: %08X  %ls", enabled ? L"enable" : L"disable", hr,
           id.c_str());
}

// Device events arrive on an audio-service thread. They only raise a flag;
// the XAML thread picks it up on its timer, so nothing is ever queued to the
// XAML thread that could still be pending when the mod unloads.
std::atomic<bool> g_devicesDirty{true};

class NotificationClient : public IMMNotificationClient {
   public:
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (riid == __uuidof(IUnknown) ||
            riid == __uuidof(IMMNotificationClient)) {
            *ppv = static_cast<IMMNotificationClient*>(this);
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    // A static object: the audio service holds it only while registered.
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }

    STDMETHODIMP OnDeviceStateChanged(LPCWSTR, DWORD) override {
        g_devicesDirty = true;
        return S_OK;
    }
    STDMETHODIMP OnDeviceAdded(LPCWSTR) override {
        g_devicesDirty = true;
        return S_OK;
    }
    STDMETHODIMP OnDeviceRemoved(LPCWSTR) override {
        g_devicesDirty = true;
        return S_OK;
    }
    STDMETHODIMP OnDefaultDeviceChanged(EDataFlow, ERole, LPCWSTR) override {
        g_devicesDirty = true;
        return S_OK;
    }
    STDMETHODIMP OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY key) override {
        if (key == PKEY_Device_FriendlyName) {
            g_devicesDirty = true;
        }
        return S_OK;
    }
};

NotificationClient g_notificationClient;
winrt::com_ptr<IMMDeviceEnumerator> g_notifyEnumerator;

void RegisterNotifications() {
    if (g_notifyEnumerator) {
        return;
    }
    g_notifyEnumerator = CreateEnumerator();
    if (g_notifyEnumerator) {
        HRESULT hr = g_notifyEnumerator->RegisterEndpointNotificationCallback(
            &g_notificationClient);
        if (FAILED(hr)) {
            Log(L"RegisterEndpointNotificationCallback failed: %08X", hr);
            g_notifyEnumerator = nullptr;
        }
    }
}

void UnregisterNotifications() {
    if (g_notifyEnumerator) {
        g_notifyEnumerator->UnregisterEndpointNotificationCallback(
            &g_notificationClient);
        g_notifyEnumerator = nullptr;
    }
}

// ===========================================================================
// XAML helpers
// ===========================================================================

std::atomic<DWORD> g_xamlThreadId{0};

template <typename T>
T FindDescendant(wux::DependencyObject const& root,
                 std::function<bool(T const&)> const& match, int depth = 0) {
    if (!root || depth > 60) {
        return nullptr;
    }
    if (auto t = root.try_as<T>(); t && match(t)) {
        return t;
    }
    int n = wuxm::VisualTreeHelper::GetChildrenCount(root);
    for (int i = 0; i < n; i++) {
        if (auto found = FindDescendant<T>(
                wuxm::VisualTreeHelper::GetChild(root, i), match, depth + 1)) {
            return found;
        }
    }
    return nullptr;
}

wux::FrameworkElement FindByName(wux::DependencyObject const& root,
                                 std::wstring_view name) {
    return FindDescendant<wux::FrameworkElement>(
        root, [&](wux::FrameworkElement const& e) { return e.Name() == name; });
}

template <typename T>
void ForEachDescendant(wux::DependencyObject const& root,
                       std::function<void(T const&)> const& fn, int depth = 0) {
    if (!root || depth > 60) {
        return;
    }
    if (auto t = root.try_as<T>()) {
        fn(t);
    }
    int n = wuxm::VisualTreeHelper::GetChildrenCount(root);
    for (int i = 0; i < n; i++) {
        ForEachDescendant<T>(wuxm::VisualTreeHelper::GetChild(root, i), fn,
                             depth + 1);
    }
}

template <typename T>
T FindAncestor(wux::DependencyObject const& from, int maxUp = 20) {
    auto node = from ? wuxm::VisualTreeHelper::GetParent(from) : nullptr;
    for (int i = 0; node && i < maxUp; i++) {
        if (auto t = node.try_as<T>()) {
            return t;
        }
        node = wuxm::VisualTreeHelper::GetParent(node);
    }
    return nullptr;
}

bool RemoveFromParent(wux::UIElement const& element) {
    if (!element) {
        return false;
    }
    auto parent = wuxm::VisualTreeHelper::GetParent(element)
                      .try_as<wuxc::Panel>();
    if (!parent) {
        return false;
    }
    uint32_t index;
    if (parent.Children().IndexOf(element, index)) {
        parent.Children().RemoveAt(index);
        return true;
    }
    return false;
}

// Every event handler and property callback the mod registers on a system
// element goes through here, so all of them can be removed before the DLL
// is unloaded: a delegate released after that would call into freed code.
struct Undo {
    winrt::weak_ref<wux::DependencyObject> target;
    std::function<void(wux::DependencyObject const&)> fn;
};
std::vector<Undo>* g_undo = nullptr;

void Track(wux::DependencyObject const& target,
           std::function<void(wux::DependencyObject const&)> fn) {
    if (!g_undo) {
        g_undo = new std::vector<Undo>();
    }
    g_undo->push_back(Undo{winrt::make_weak(target), std::move(fn)});
}

void RunAllUndo() {
    if (!g_undo) {
        return;
    }
    // Last registered first, like a destructor.
    for (auto it = g_undo->rbegin(); it != g_undo->rend(); ++it) {
        try {
            if (auto t = it->target.get()) {
                it->fn(t);
            }
        } catch (...) {
            Log(L"undo threw: %08X", winrt::to_hresult());
        }
    }
    delete g_undo;
    g_undo = nullptr;
}

void PruneUndo() {
    if (!g_undo) {
        return;
    }
    std::erase_if(*g_undo, [](Undo const& u) { return !u.target.get(); });
}

// ===========================================================================
// The sound page
// ===========================================================================

constexpr wchar_t kTag[] = L"CustomSoundPanel";
constexpr wchar_t kGlyphView[] = L"\uE890";
constexpr wchar_t kGlyphHide[] = L"\uED1A";
constexpr wchar_t kGlyphSpeaker[] = L"\uE7F5";
constexpr wchar_t kGlyphMic[] = L"\uE720";
constexpr wchar_t kGlyphMicOff[] = L"\uEC54";
constexpr wchar_t kGlyphMute[] = L"\uE74F";
constexpr wchar_t kGlyphVolume0[] = L"\uE992";
constexpr wchar_t kGlyphVolume1[] = L"\uE993";
constexpr wchar_t kGlyphVolume2[] = L"\uE994";
constexpr wchar_t kGlyphVolume3[] = L"\uE995";

struct Section {
    EDataFlow flow = eRender;
    bool showDisabled = false;
    wuxc::Grid header{nullptr};          // our title row with the eye button
    wuxc::Button eye{nullptr};
    wuxc::ListView list{nullptr};        // our rows (input: all; output: disabled)
    // The default device's volume.
    wuxc::Grid volumeRow{nullptr};
    wuxc::Button mute{nullptr};
    wuxc::Slider slider{nullptr};
    winrt::com_ptr<IAudioEndpointVolume> volume;
    std::wstring volumeId;
    bool updating = false;               // setting the slider from the device
};

struct Page {
    winrt::weak_ref<wux::FrameworkElement> page;
    winrt::weak_ref<wuxc::StackPanel> outputStack;
    winrt::weak_ref<wuxc::ListView> outputList;   // the system's own list
    winrt::weak_ref<wux::FrameworkElement> outputTitle;
    winrt::weak_ref<wux::FrameworkElement> spatialContainer;
    winrt::weak_ref<wuxc::StackPanel> spatialStack;

    // Styles taken from the system's elements so ours look the same.
    wux::Style titleStyle{nullptr};
    wux::Thickness titleMargin{};
    double titleFontSize = 0;
    wux::Style listStyle{nullptr};
    wux::Style itemStyle{nullptr};
    wux::Style sliderStyle{nullptr};
    wux::Thickness listMargin{}, listPadding{};
    wux::Style rowTextStyle{nullptr};
    double rowTextSize = 0;
    wuxm::FontFamily iconFont{nullptr};
    double iconSize = 16;

    Section output, input;
    Section& Of(EDataFlow flow) { return flow == eRender ? output : input; }
    wuxc::StackPanel inputSection{nullptr};
    winrt::weak_ref<wf::IInspectable> frameContent;  // what #L2Frame shows
    winrt::weak_ref<wuxc::ScrollViewer> scroller;     // #ListContent
    std::vector<winrt::weak_ref<wux::UIElement>> collapsed;  // to restore
    std::vector<wux::UIElement> added;                       // to remove
};
Page* g_page = nullptr;
Snapshot g_snapshot;

wux::DispatcherTimer g_timer{nullptr};
std::vector<winrt::weak_ref<wux::FrameworkElement>>* g_roots = nullptr;

void Rebuild();
void ChooseDevice(std::wstring const& id, EDataFlow flow);

void Collapse(wux::UIElement const& element) {
    if (!element) {
        return;
    }
    if (element.Visibility() != wux::Visibility::Collapsed) {
        element.Visibility(wux::Visibility::Collapsed);
    }
    for (auto const& w : g_page->collapsed) {
        if (w.get() == element) {
            return;
        }
    }
    g_page->collapsed.push_back(winrt::make_weak(element));
    // The page sets it back when its data changes; keep it collapsed.
    auto token = element.RegisterPropertyChangedCallback(
        wux::UIElement::VisibilityProperty(),
        [](wux::DependencyObject const& sender, wux::DependencyProperty const&) {
            auto e = sender.as<wux::UIElement>();
            if (g_page && e.Visibility() != wux::Visibility::Collapsed) {
                e.Visibility(wux::Visibility::Collapsed);
            }
        });
    Track(element, [token](wux::DependencyObject const& o) {
        auto e = o.as<wux::UIElement>();
        e.UnregisterPropertyChangedCallback(
            wux::UIElement::VisibilityProperty(), token);
        e.Visibility(wux::Visibility::Visible);
    });
}

wuxc::TextBlock Glyph(std::wstring_view glyph, double size) {
    wuxc::TextBlock t;
    t.Text(glyph);
    if (g_page->iconFont) {
        t.FontFamily(g_page->iconFont);
    } else {
        t.FontFamily(wuxm::FontFamily(L"Segoe Fluent Icons, Segoe MDL2 Assets"));
    }
    t.FontSize(size);
    t.VerticalAlignment(wux::VerticalAlignment::Center);
    t.HorizontalAlignment(wux::HorizontalAlignment::Center);
    return t;
}

wuxc::Button IconButton(std::wstring_view glyph, std::wstring_view tip) {
    wuxc::Button b;
    b.Content(Glyph(glyph, 14));
    b.Width(32);
    b.Height(32);
    b.Padding(wux::Thickness{0, 0, 0, 0});
    b.BorderThickness(wux::Thickness{0, 0, 0, 0});
    b.Background(wuxm::SolidColorBrush(winrt::Windows::UI::Colors::Transparent()));
    b.VerticalAlignment(wux::VerticalAlignment::Center);
    wuxc::ToolTipService::SetToolTip(b, winrt::box_value(winrt::hstring{tip}));
    wux::Automation::AutomationProperties::SetName(b, tip);
    return b;
}

// The on/off switch on every device row.
wuxc::ToggleSwitch MakeToggle(std::wstring const& id, std::wstring const& name,
                              bool on) {
    wuxc::ToggleSwitch t;
    t.IsOn(on);
    t.OnContent(winrt::box_value(L""));
    t.OffContent(winrt::box_value(L""));
    t.MinWidth(0);
    t.Margin(wux::Thickness{8, -8, -12, -8});
    t.VerticalAlignment(wux::VerticalAlignment::Center);
    t.HorizontalAlignment(wux::HorizontalAlignment::Right);
    wux::Automation::AutomationProperties::SetName(t, L"Enabled: " + name);
    // Set before the handler is attached: Toggled also fires for code.
    t.Toggled([id](wf::IInspectable const& sender, wf::IInspectable const&) {
        auto ts = sender.as<wuxc::ToggleSwitch>();
        SetEnabled(id, ts.IsOn());
        g_devicesDirty = true;
    });
    return t;
}

// ---------------------------------------------------------------------------
// Volume
// ---------------------------------------------------------------------------

void UpdateMuteGlyph(Section& s, bool muted, double value) {
    std::wstring_view glyph;
    if (s.flow == eCapture) {
        glyph = muted ? kGlyphMicOff : kGlyphMic;
    } else if (muted) {
        glyph = kGlyphMute;
    } else {
        glyph = value <= 0    ? kGlyphVolume0
                : value < 34  ? kGlyphVolume1
                : value < 67  ? kGlyphVolume2
                              : kGlyphVolume3;
    }
    auto text = s.mute.Content().as<wuxc::TextBlock>();
    if (std::wstring_view{text.Text()} != glyph) {
        text.Text(glyph);
    }
    std::wstring tip = muted ? L"Unmute" : L"Mute";
    if (std::wstring_view{wux::Automation::AutomationProperties::GetName(s.mute)} != tip) {
        wuxc::ToolTipService::SetToolTip(s.mute,
                                         winrt::box_value(winrt::hstring{tip}));
        wux::Automation::AutomationProperties::SetName(s.mute, tip);
    }
}

// Follows the default device and its volume (keys, other apps): from
// Rebuild and from the timer while the page is open.
void SyncVolume(Section& s) {
    if (!s.slider) {
        return;
    }
    auto const& id = g_snapshot.Default(s.flow);
    if (id != s.volumeId) {
        s.volumeId = id;
        s.volume = EndpointVolume(id);
    }
    float level = 0;
    BOOL muted = FALSE;
    if (s.volume && (FAILED(s.volume->GetMasterVolumeLevelScalar(&level)) ||
                     FAILED(s.volume->GetMute(&muted)))) {
        s.volume = nullptr;  // the device went away; Rebuild picks the next
    }
    s.volumeRow.Visibility(s.volume ? wux::Visibility::Visible
                                    : wux::Visibility::Collapsed);
    if (!s.volume) {
        return;
    }
    double value = std::round(level * 100);
    if (s.slider.Value() != value) {
        s.updating = true;
        s.slider.Value(value);
        s.updating = false;
    }
    UpdateMuteGlyph(s, muted, value);
}

wuxc::Grid MakeVolumeRow(Section& section) {
    EDataFlow flow = section.flow;
    wuxc::Grid row;
    wuxc::ColumnDefinition c0, c1;
    c0.Width(wux::GridLengthHelper::Auto());
    c1.Width(wux::GridLengthHelper::FromValueAndType(1, wux::GridUnitType::Star));
    row.ColumnDefinitions().Append(c0);
    row.ColumnDefinitions().Append(c1);
    row.Margin(wux::Thickness{g_page->listMargin.Left + 8, 0,
                              g_page->listMargin.Right + 16, 4});

    section.mute = IconButton(flow == eRender ? kGlyphVolume3 : kGlyphMic, L"Mute");
    section.mute.Width(36);
    section.mute.Height(36);
    section.mute.Content().as<wuxc::TextBlock>().FontSize(g_page->iconSize);
    section.mute.Click([flow](auto&&, auto&&) {
        if (!g_page) {
            return;
        }
        auto& s = g_page->Of(flow);
        BOOL muted = FALSE;
        if (s.volume && SUCCEEDED(s.volume->GetMute(&muted))) {
            s.volume->SetMute(!muted, nullptr);
            SyncVolume(s);
        }
    });
    row.Children().Append(section.mute);

    wuxc::Slider slider;
    if (g_page->sliderStyle) {
        slider.Style(g_page->sliderStyle);
    }
    slider.Minimum(0);
    slider.Maximum(100);
    slider.StepFrequency(1);
    slider.SmallChange(1);
    slider.LargeChange(10);
    slider.VerticalAlignment(wux::VerticalAlignment::Center);
    slider.Margin(wux::Thickness{8, 0, 0, 0});
    wux::Automation::AutomationProperties::SetName(
        slider, flow == eRender ? L"Output volume" : L"Input volume");
    wuxc::Grid::SetColumn(slider, 1);
    slider.ValueChanged([flow](wf::IInspectable const&,
                               wuxcp::RangeBaseValueChangedEventArgs const& args) {
        if (!g_page) {
            return;
        }
        auto& s = g_page->Of(flow);
        if (s.updating || !s.volume) {
            return;
        }
        s.volume->SetMasterVolumeLevelScalar(
            static_cast<float>(args.NewValue() / 100), nullptr);
        BOOL muted = FALSE;
        s.volume->GetMute(&muted);
        UpdateMuteGlyph(s, muted, args.NewValue());
    });
    row.Children().Append(slider);

    section.slider = slider;
    section.volumeRow = row;
    return row;
}

void ShowDeviceMenu(wux::UIElement const& anchor, Device const& device,
                    EDataFlow flow, wux::Input::RightTappedRoutedEventArgs const& args) {
    wuxc::MenuFlyout menu;
    std::wstring id = device.id;
    if (device.active) {
        if (g_snapshot.Default(flow) != id) {
            wuxc::MenuFlyoutItem item;
            item.Text(L"Set as default device");
            item.Click([id](auto&&, auto&&) {
                SetDefault(id, {eConsole, eMultimedia, eCommunications});
                g_devicesDirty = true;
            });
            menu.Items().Append(item);
        }
        if (g_settings.allowDisable) {
            wuxc::MenuFlyoutItem item;
            item.Text(L"Disable device");
            item.Click([id](auto&&, auto&&) {
                SetEnabled(id, false);
                g_devicesDirty = true;
            });
            menu.Items().Append(item);
        }
    } else if (g_settings.allowDisable) {
        wuxc::MenuFlyoutItem item;
        item.Text(L"Enable device");
        item.Click([id](auto&&, auto&&) {
            SetEnabled(id, true);
            g_devicesDirty = true;
        });
        menu.Items().Append(item);
    }
    if (menu.Items().Size() == 0) {
        return;
    }
    // Closing the flyout drops its items, and with them these handlers,
    // while the mod is still loaded. RunAllUndo hides any open one.
    Track(menu, [](wux::DependencyObject const& o) {
        o.as<wuxc::MenuFlyout>().Hide();
    });
    menu.ShowAt(anchor, args.GetPosition(anchor));
    args.Handled(true);
}

// ---------------------------------------------------------------------------
// The system's output list: a switch and a menu on each device
// ---------------------------------------------------------------------------

Device const* FindDevice(EDataFlow flow, std::wstring_view name) {
    Device const* match = nullptr;
    for (auto const& d : g_snapshot.List(flow)) {
        if (d.active && d.name == name) {
            if (match) {
                return nullptr;  // two devices with the same name: unknown
            }
            match = &d;
        }
    }
    return match;
}

void DecorateNativeOutputs() {
    auto list = g_page->outputList.get();
    if (!list) {
        return;
    }
    ForEachDescendant<wuxc::ListViewItem>(list, [&](wuxc::ListViewItem const& item) {
        // The row grid carries the device name as its automation name.
        auto row = FindDescendant<wuxc::Grid>(item, [](wuxc::Grid const& g) {
            return !wux::Automation::AutomationProperties::GetName(g).empty();
        });
        if (!row) {
            return;
        }
        std::wstring name{wux::Automation::AutomationProperties::GetName(row)};
        Device const* device = FindDevice(eRender, name);

        // Our switch, found again by its tag so a row gets only one.
        wuxc::ToggleSwitch toggle{nullptr};
        for (auto child : row.Children()) {
            if (auto t = child.try_as<wuxc::ToggleSwitch>(); t && t.Tag() &&
                winrt::unbox_value_or<winrt::hstring>(t.Tag(), L"") == kTag) {
                toggle = t;
            }
        }
        bool wanted = device && g_settings.allowDisable;
        if (toggle && (!wanted || toggle.IsOn() != device->active)) {
            RemoveFromParent(toggle);
            toggle = nullptr;
        }
        if (!toggle && wanted) {
            toggle = MakeToggle(device->id, device->name, device->active);
            toggle.Tag(winrt::box_value(winrt::hstring{kTag}));
            int columns = row.ColumnDefinitions().Size();
            if (columns > 0) {
                wuxc::Grid::SetColumn(toggle, columns - 1);
            }
            row.Children().Append(toggle);
            Track(row, [weak = winrt::make_weak(toggle)](
                           wux::DependencyObject const&) {
                if (auto t = weak.get()) {
                    RemoveFromParent(t);
                }
            });
        }

        // The right-click menu, once per item container.
        if (winrt::unbox_value_or<winrt::hstring>(item.Tag(), L"") != kTag) {
            item.Tag(winrt::box_value(winrt::hstring{kTag}));
            auto token = item.RightTapped(
                [row](wf::IInspectable const& sender,
                      wux::Input::RightTappedRoutedEventArgs const& args) {
                    std::wstring n{
                        wux::Automation::AutomationProperties::GetName(row)};
                    if (auto d = FindDevice(eRender, n)) {
                        ShowDeviceMenu(sender.as<wux::UIElement>(), *d, eRender,
                                       args);
                    }
                });
            // The system's click sets only the default device, not the
            // communications one: set every role, like our own lists.
            auto tapToken = item.Tapped(
                [row](wf::IInspectable const&,
                      wux::Input::TappedRoutedEventArgs const& args) {
                    auto source =
                        args.OriginalSource().try_as<wux::DependencyObject>();
                    if (source && (source.try_as<wuxc::ToggleSwitch>() ||
                                   FindAncestor<wuxc::ToggleSwitch>(source))) {
                        return;  // the on/off switch
                    }
                    std::wstring n{
                        wux::Automation::AutomationProperties::GetName(row)};
                    if (auto d = FindDevice(eRender, n); d && d->active) {
                        Log(L"click (system list): %ls", d->id.c_str());
                        ChooseDevice(d->id, eRender);
                    }
                });
            Track(item, [token, tapToken](wux::DependencyObject const& o) {
                auto i = o.as<wuxc::ListViewItem>();
                i.RightTapped(token);
                i.Tapped(tapToken);
                i.ClearValue(wux::FrameworkElement::TagProperty());
            });
        }
    });
}

// ---------------------------------------------------------------------------
// Our own rows
// ---------------------------------------------------------------------------

// A click on a disabled device enables it and makes it the default once
// it has become active, which takes a moment. XAML thread.
std::wstring g_pendingDefault;
ULONGLONG g_pendingSince = 0;

void ChooseDevice(std::wstring const& id, EDataFlow flow) {
    for (auto const& d : g_snapshot.List(flow)) {
        if (d.id != id) {
            continue;
        }
        if (d.active) {
            // Like the system's output list: all roles, even when the
            // device is the default already (the roles can differ).
            SetDefault(id, {eConsole, eMultimedia, eCommunications});
        } else if (g_settings.allowDisable) {
            SetEnabled(id, true);
            g_pendingDefault = id;
            g_pendingSince = GetTickCount64();
        }
        g_devicesDirty = true;
        return;
    }
    Log(L"click: device not in the list");
}

// From Rebuild, with a fresh snapshot.
void FinishPendingDefault() {
    if (g_pendingDefault.empty()) {
        return;
    }
    if (GetTickCount64() - g_pendingSince > 5000) {
        Log(L"enabled device did not become active: %ls",
            g_pendingDefault.c_str());
        g_pendingDefault.clear();
        return;
    }
    for (EDataFlow flow : {eRender, eCapture}) {
        for (auto const& d : g_snapshot.List(flow)) {
            if (d.id == g_pendingDefault && d.active) {
                SetDefault(d.id, {eConsole, eMultimedia, eCommunications});
                g_pendingDefault.clear();
                g_devicesDirty = true;
                return;
            }
        }
    }
}

wuxc::ListViewItem MakeRow(Device const& device, EDataFlow flow) {
    wuxc::ListViewItem item;
    if (g_page->itemStyle) {
        item.Style(g_page->itemStyle);
    }
    item.Tag(winrt::box_value(winrt::hstring{device.id}));
    wux::Automation::AutomationProperties::SetName(item, device.name);

    wuxc::Grid grid;
    wuxc::ColumnDefinition c0, c1, c2;
    c0.Width(wux::GridLengthHelper::Auto());
    c1.Width(wux::GridLengthHelper::FromValueAndType(1, wux::GridUnitType::Star));
    c2.Width(wux::GridLengthHelper::Auto());
    grid.ColumnDefinitions().Append(c0);
    grid.ColumnDefinitions().Append(c1);
    grid.ColumnDefinitions().Append(c2);

    auto icon = Glyph(flow == eRender ? kGlyphSpeaker : kGlyphMic,
                      g_page->iconSize);
    icon.Margin(wux::Thickness{0, 0, 12, 0});
    grid.Children().Append(icon);

    wuxc::TextBlock text;
    if (g_page->rowTextStyle) {
        text.Style(g_page->rowTextStyle);
    }
    if (g_page->rowTextSize > 0) {
        text.FontSize(g_page->rowTextSize);
    }
    text.Text(device.name);
    text.TextTrimming(wux::TextTrimming::CharacterEllipsis);
    text.VerticalAlignment(wux::VerticalAlignment::Center);
    wuxc::Grid::SetColumn(text, 1);
    grid.Children().Append(text);

    if (!device.active) {
        icon.Opacity(0.45);
        text.Opacity(0.45);
    }
    if (g_settings.allowDisable) {
        auto toggle = MakeToggle(device.id, device.name, device.active);
        wuxc::Grid::SetColumn(toggle, 2);
        grid.Children().Append(toggle);
    }

    grid.Tag(winrt::box_value(winrt::hstring{device.id}));
    item.Content(grid);
    item.RightTapped([device, flow](wf::IInspectable const& sender,
                                    wux::Input::RightTappedRoutedEventArgs const& args) {
        ShowDeviceMenu(sender.as<wux::UIElement>(), device, flow, args);
    });
    return item;
}

wuxc::ListView MakeList(EDataFlow flow, bool selectable) {
    wuxc::ListView list;
    if (g_page->listStyle) {
        list.Style(g_page->listStyle);
    }
    list.Margin(g_page->listMargin);
    list.Padding(g_page->listPadding);
    list.SelectionMode(selectable ? wuxc::ListViewSelectionMode::Single
                                  : wuxc::ListViewSelectionMode::None);
    list.IsItemClickEnabled(true);
    list.ItemClick([flow](wf::IInspectable const&,
                          wuxc::ItemClickEventArgs const& args) {
        // For an item that is its own container ClickedItem is its
        // content, so the row grid carries the device id as well.
        auto element = args.ClickedItem().try_as<wux::FrameworkElement>();
        std::wstring id;
        if (element) {
            id = winrt::unbox_value_or<winrt::hstring>(element.Tag(), L"");
        }
        Log(L"click: %ls", id.empty() ? L"(no device id)" : id.c_str());
        if (!id.empty()) {
            ChooseDevice(id, flow);
        }
    });
    wux::Automation::AutomationProperties::SetName(list, L"Devices");
    return list;
}

wuxc::Grid MakeHeader(std::wstring_view title, Section& section) {
    wuxc::Grid header;
    wuxc::ColumnDefinition c0, c1;
    c0.Width(wux::GridLengthHelper::FromValueAndType(1, wux::GridUnitType::Star));
    c1.Width(wux::GridLengthHelper::Auto());
    header.ColumnDefinitions().Append(c0);
    header.ColumnDefinitions().Append(c1);

    wuxc::TextBlock text;
    if (g_page->titleStyle) {
        text.Style(g_page->titleStyle);
    }
    if (g_page->titleFontSize > 0) {
        text.FontSize(g_page->titleFontSize);
    }
    text.FontWeight(winrt::Windows::UI::Text::FontWeights::SemiBold());
    text.Margin(g_page->titleMargin);
    text.Text(title);
    text.VerticalAlignment(wux::VerticalAlignment::Center);
    header.Children().Append(text);

    section.eye = IconButton(kGlyphView, L"Show disabled devices");
    section.eye.Margin(wux::Thickness{0, -8, 8, -8});
    wuxc::Grid::SetColumn(section.eye, 1);
    Section* s = &section;
    section.eye.Click([s](auto&&, auto&&) {
        s->showDisabled = !s->showDisabled;
        Rebuild();
    });
    header.Children().Append(section.eye);
    section.header = header;
    return header;
}

void UpdateEye(Section& section, size_t disabledCount) {
    if (!section.eye) {
        return;
    }
    section.eye.Visibility(g_settings.allowDisable ? wux::Visibility::Visible
                                                   : wux::Visibility::Collapsed);
    auto glyph = section.eye.Content().as<wuxc::TextBlock>();
    glyph.Text(section.showDisabled ? kGlyphHide : kGlyphView);
    glyph.Opacity(section.showDisabled ? 1 : 0.6);
    std::wstring tip = (section.showDisabled ? L"Hide disabled devices ("
                                             : L"Show disabled devices (") +
                       std::to_wstring(disabledCount) + L")";
    wuxc::ToolTipService::SetToolTip(section.eye,
                                     winrt::box_value(winrt::hstring{tip}));
    wux::Automation::AutomationProperties::SetName(section.eye, tip);
}

void FillSection(Section& section) {
    if (!section.list) {
        return;
    }
    auto const& devices = g_snapshot.List(section.flow);
    size_t disabled = 0;
    auto items = section.list.Items();
    items.Clear();
    int selected = -1;
    for (auto const& d : devices) {
        if (!d.active) {
            disabled++;
        }
        // The output section's active devices are the system's own list.
        if (section.flow == eRender && d.active) {
            continue;
        }
        if (!d.active && !(section.showDisabled && g_settings.allowDisable)) {
            continue;
        }
        if (d.active && d.id == g_snapshot.Default(section.flow)) {
            selected = items.Size();
        }
        items.Append(MakeRow(d, section.flow));
    }
    section.list.SelectedIndex(selected);
    section.list.Visibility(items.Size() ? wux::Visibility::Visible
                                         : wux::Visibility::Collapsed);
    UpdateEye(section, disabled);
}

void Rebuild() {
    if (!g_page) {
        return;
    }
    g_snapshot = ReadSnapshot();
    FinishPendingDefault();
    FillSection(g_page->output);
    FillSection(g_page->input);
    SyncVolume(g_page->output);
    SyncVolume(g_page->input);
    DecorateNativeOutputs();
}

// ---------------------------------------------------------------------------
// Taking over a freshly built page
// ---------------------------------------------------------------------------

void ReleasePage() {
    if (!g_page) {
        return;
    }
    for (auto& element : g_page->added) {
        RemoveFromParent(element);
    }
    delete g_page;
    g_page = nullptr;
}

void TakeStyles(wux::FrameworkElement const& title, wuxc::ListView const& list) {
    if (auto t = title.try_as<wuxc::TextBlock>()) {
        g_page->titleStyle = t.Style();
        g_page->titleMargin = t.Margin();
        g_page->titleFontSize = t.FontSize();
    }
    if (list) {
        g_page->listStyle = list.Style();
        g_page->listMargin = list.Margin();
        g_page->listPadding = list.Padding();
        g_page->itemStyle = list.ItemContainerStyle();
        if (auto item = FindDescendant<wuxc::ListViewItem>(
                list, [](auto const&) { return true; })) {
            if (!g_page->itemStyle) {
                g_page->itemStyle = item.Style();
            }
            if (auto text = FindByName(item, L"TitleText").try_as<wuxc::TextBlock>()) {
                g_page->rowTextStyle = text.Style();
                g_page->rowTextSize = text.FontSize();
            }
            // The first TextBlock of the row is the device icon.
            if (auto icon = FindDescendant<wuxc::TextBlock>(
                    item, [](wuxc::TextBlock const& t) {
                        return t.Text().size() == 1 && t.Text()[0] >= 0xE000;
                    })) {
                g_page->iconFont = icon.FontFamily();
                g_page->iconSize = icon.FontSize();
            }
        }
    }
    Log(L"styles: title %ls, list %ls, item %ls, row text %ls, icon %ls",
           g_page->titleStyle ? L"yes" : L"no",
           g_page->listStyle ? L"yes" : L"no",
           g_page->itemStyle ? L"yes" : L"no",
           g_page->rowTextStyle ? L"yes" : L"no",
           g_page->iconFont ? L"yes" : L"no");
}

void Insert(wuxc::Panel const& panel, wux::UIElement const& element,
            uint32_t index) {
    auto children = panel.Children();
    if (index > children.Size()) {
        index = children.Size();
    }
    children.InsertAt(index, element);
    g_page->added.push_back(element);
}

bool TakeOverPage(wux::FrameworkElement const& pageRoot) {
    auto outputTitle = FindByName(pageRoot, L"OutputGroupTitle");
    if (!outputTitle) {
        return false;
    }
    auto outputStack = wuxm::VisualTreeHelper::GetParent(outputTitle)
                           .try_as<wuxc::StackPanel>();
    auto outputList =
        FindByName(pageRoot, L"ListWithOutputGroupTitle").try_as<wuxc::ListView>();
    if (!outputStack || !outputList) {
        Log(L"sound page: output title found, but not its panel/list");
        return false;
    }

    ReleasePage();
    g_page = new Page();
    g_page->page = winrt::make_weak(pageRoot);
    g_page->outputStack = winrt::make_weak(outputStack);
    g_page->outputList = winrt::make_weak(outputList);
    g_page->outputTitle = winrt::make_weak(outputTitle);
    g_page->output.flow = eRender;
    g_page->input.flow = eCapture;
    TakeStyles(outputTitle, outputList);
    // The volume mixer's sliders, if it has any yet.
    if (auto slider = FindDescendant<wuxc::Slider>(
            pageRoot, [](auto const&) { return true; })) {
        g_page->sliderStyle = slider.Style();
    }

    // Spatial sound: its group is the ContentPresenter one level under the
    // page's group list.
    wux::FrameworkElement spatialContainer{nullptr};
    wuxc::StackPanel spatialStack{nullptr};
    if (auto spatialTitle = FindByName(pageRoot, L"SpatialGroupTitle")) {
        spatialStack = wuxm::VisualTreeHelper::GetParent(spatialTitle)
                           .try_as<wuxc::StackPanel>();
        wux::DependencyObject node = spatialTitle;
        for (int i = 0; i < 20 && node; i++) {
            auto parent = wuxm::VisualTreeHelper::GetParent(node);
            if (parent && parent.try_as<wuxc::StackPanel>() &&
                node.try_as<wuxc::ContentPresenter>() &&
                FindAncestor<wuxc::ItemsControl>(node) &&
                !FindAncestor<wuxc::GridViewItem>(node)) {
                spatialContainer = node.as<wux::FrameworkElement>();
                break;
            }
            node = parent;
        }
    }
    g_page->spatialContainer = winrt::make_weak(spatialContainer);
    g_page->spatialStack = winrt::make_weak(spatialStack);

    // Output: our title row (with the eye) replaces the system's title, and
    // the disabled devices go right under the system's list.
    uint32_t titleIndex = 0;
    outputStack.Children().IndexOf(outputTitle, titleIndex);
    Insert(outputStack, MakeHeader(L"Output device", g_page->output), titleIndex);
    Insert(outputStack, MakeVolumeRow(g_page->output), titleIndex + 1);
    Collapse(outputTitle);
    uint32_t listIndex = 0;
    outputStack.Children().IndexOf(outputList, listIndex);
    g_page->output.list = MakeList(eRender, false);
    Insert(outputStack, g_page->output.list, listIndex + 1);

    // Input: in the Spatial sound slot when that is hidden (it keeps the
    // page's spacing and separators), otherwise under the output section.
    if (g_settings.showInputDevices) {
        wuxc::StackPanel section;
        section.Children().Append(MakeHeader(L"Input device", g_page->input));
        section.Children().Append(MakeVolumeRow(g_page->input));
        g_page->input.list = MakeList(eCapture, true);
        section.Children().Append(g_page->input.list);
        g_page->inputSection = section;
        if (g_settings.hideSpatialSound && spatialStack) {
            for (auto child : spatialStack.Children()) {
                Collapse(child);
            }
            Insert(spatialStack, section, spatialStack.Children().Size());
        } else {
            section.Margin(wux::Thickness{0, 12, 0, 0});
            Insert(outputStack, section, outputStack.Children().Size());
        }
    } else if (g_settings.hideSpatialSound && spatialContainer) {
        Collapse(spatialContainer);
    }

    Log(L"sound page: taken over (spatial %ls, input %ls)",
           spatialStack ? L"found" : L"not found",
           g_settings.showInputDevices ? L"shown" : L"off");
    Rebuild();
    g_devicesDirty = false;
    Log(L"devices: outputs %zu, inputs %zu",
           g_snapshot.outputs.size(), g_snapshot.inputs.size());
    return true;
}

// ---------------------------------------------------------------------------
// The page's height
// ---------------------------------------------------------------------------
//
// Second-level pages are shown in #L2Frame, whose Height the system sets to
// the main page's; what does not fit scrolls in #ListContent. While the
// sound page is in it, the frame grows by what does not fit, up to
// pageHeight percent of the system's height; for other pages and on unload
// the system's value comes back. XAML thread.

struct Stretch {
    winrt::weak_ref<wuxc::ContentControl> frame;  // the one with our callback
    double native = 0;   // the system's height, 0 if none seen yet
    double ours = 0;     // what we set, 0 if not stretched
    bool setting = false;
};
Stretch g_stretch;

double MaxHeight(wuxc::ContentControl const& frame) {
    double h = g_stretch.native * g_settings.pageHeight / 100.0;
    // Leave room for the rest of the flyout above and below the frame.
    if (auto xamlRoot = frame.XamlRoot()) {
        double limit = xamlRoot.Size().Height - 120;
        if (limit > g_stretch.native && h > limit) {
            h = limit;
        }
    }
    return h;
}

void SetFrameHeight(wuxc::ContentControl const& frame, double h) {
    g_stretch.setting = true;
    frame.Height(h);
    g_stretch.setting = false;
}

void WatchFrame(wuxc::ContentControl const& frame) {
    if (g_stretch.frame.get() == frame) {
        return;
    }
    g_stretch = Stretch{};
    g_stretch.frame = winrt::make_weak(frame);
    // The system sets the height again (resolution, scale, its own pages):
    // remember its value and keep ours on top while stretched.
    auto token = frame.RegisterPropertyChangedCallback(
        wux::FrameworkElement::HeightProperty(),
        [](wux::DependencyObject const& sender, wux::DependencyProperty const&) {
            auto f = sender.as<wuxc::ContentControl>();
            if (g_stretch.setting || g_stretch.frame.get() != f) {
                return;
            }
            double h = f.Height();
            if (!(h > 0)) {
                return;  // NaN: auto height
            }
            g_stretch.native = h;
            if (g_stretch.ours > 0) {
                g_stretch.ours =
                    std::clamp(g_stretch.ours, h, std::max(h, MaxHeight(f)));
                SetFrameHeight(f, g_stretch.ours);
            }
        });
    Track(frame, [token](wux::DependencyObject const& o) {
        auto f = o.as<wuxc::ContentControl>();
        f.UnregisterPropertyChangedCallback(
            wux::FrameworkElement::HeightProperty(), token);
        if (g_stretch.ours > 0 && g_stretch.native > 0) {
            SetFrameHeight(f, g_stretch.native);
            Log(L"page height: back to %.0f", g_stretch.native);
        }
        g_stretch = Stretch{};
    });
}

// Runs on every layout pass: after one, the frame's ActualHeight and the
// scroller's viewport agree, so the frame's height plus what does not fit
// is what the page needs. Once set, the result is stable.
void UpdateStretch(wuxc::ContentControl const& frame, bool soundShown) {
    WatchFrame(frame);
    auto scroller = soundShown && g_page && g_settings.pageHeight > 100
                        ? g_page->scroller.get()
                        : nullptr;
    if (!scroller) {
        if (g_stretch.ours > 0) {
            g_stretch.ours = 0;
            SetFrameHeight(frame, g_stretch.native);
            Log(L"page height: back to %.0f", g_stretch.native);
        }
        return;
    }
    if (g_stretch.ours <= 0) {
        double h = frame.Height();
        if (!(h > 0)) {
            return;  // auto height: nothing to grow from
        }
        g_stretch.native = h;
        g_stretch.ours = h;
    }
    // The content's own height: the extent never gets smaller than the
    // viewport, so it would not show the room left over when rows go away.
    auto content = scroller.Content().try_as<wux::UIElement>();
    if (!content) {
        return;
    }
    double needed = frame.ActualHeight() + content.DesiredSize().Height -
                    scroller.ViewportHeight();
    double h = std::clamp(needed, g_stretch.native,
                          std::max(g_stretch.native, MaxHeight(frame)));
    if (std::abs(h - g_stretch.ours) < 1) {
        return;
    }
    g_stretch.ours = h;
    SetFrameHeight(frame, h);
    Log(L"page height: %.0f (system %.0f)", h, g_stretch.native);
}

// The frame that shows second-level pages (#L2Frame) and what it showed when
// last looked at. XAML thread.
winrt::weak_ref<wuxc::ContentControl> g_frame;
winrt::weak_ref<wf::IInspectable> g_frameContent;
int g_attempts = 0;
ULONGLONG g_lastFrameSearch = 0;

// Called from LayoutUpdated, which fires on every layout pass: the common
// path is a property read and a pointer compare, the tree is only walked
// when the frame's page changed and until the page's lists have appeared.
void CheckRoot(wux::FrameworkElement const& root) {
    auto frame = g_frame.get();
    if (!frame) {
        ULONGLONG now = GetTickCount64();
        if (now - g_lastFrameSearch < 500) {
            return;
        }
        g_lastFrameSearch = now;
        frame = FindByName(root, L"L2Frame").try_as<wuxc::ContentControl>();
        if (!frame) {
            return;
        }
        Log(L"page frame found");
        g_frame = winrt::make_weak(frame);
    }
    auto content = frame.Content();
    bool visible = frame.Visibility() == wux::Visibility::Visible;
    UpdateStretch(frame, content && visible && g_page &&
                             content == g_page->frameContent.get());
    if (!content || !visible) {
        return;
    }
    if (content != g_frameContent.get()) {
        g_frameContent = winrt::make_weak(content);
        g_attempts = 0;
    } else if (g_attempts < 0 || g_attempts > 60) {
        return;  // taken over, or not a sound page
    }
    g_attempts++;
    auto pageWindow = FindByName(content.try_as<wux::DependencyObject>(),
                                 L"PageWindow");
    if (pageWindow && FindByName(pageWindow, L"OutputGroupTitle") &&
        TakeOverPage(pageWindow)) {
        g_attempts = -1;
        g_page->frameContent = winrt::make_weak(content);
        g_page->scroller = winrt::make_weak(
            FindByName(pageWindow, L"ListContent").try_as<wuxc::ScrollViewer>());
        UpdateStretch(frame, true);
    }
}

// ---------------------------------------------------------------------------
// Hide on focus loss
// ---------------------------------------------------------------------------
//
// ControlCenterApplication is the panel's own singleton. OnDeactivated is
// its light dismiss: it calls Hide, which sets a "hiding" flag and starts
// the dismiss animation; when that ends, a handler clears the flag and
// calls HideWindow. If the animation never ends the flag stays set and
// every later Hide returns at once, so the panel no longer closes when it
// loses the focus. Here: the normal path first, and if the panel is still
// shown half a second later (or the flag is stuck already), what that
// handler does: clear the flag and call HideWindow. XAML thread.

using GetInstance_t = void*(WINAPI*)();
using AppMethod_t = void(WINAPI*)(void* pThis);
GetInstance_t g_appGetInstance = nullptr;
AppMethod_t g_appOnDeactivated = nullptr;
AppMethod_t g_appHideWindow = nullptr;
void* g_appHide = nullptr;      // only read, to find the flag's offset
uint32_t g_hidingOffset = 0;    // 0: not found, the flag is left alone
bool g_panelHadFocus = false;
bool g_focusPending = false;    // the panel is to take the focus
bool g_panelWasShown = false;
HWND g_shownOver = nullptr;     // in front when the panel appeared (tray click)
ULONGLONG g_dismissAt = 0;      // when the normal path was asked, 0: not yet
ULONGLONG g_taskbarSince = 0;   // the taskbar in front, mouse released
ULONGLONG g_lastShowAt = 0;     // the last Show (a launch, e.g. a tray button)
using AppShow_t = void(WINAPI*)(void* pThis, void* args);
AppShow_t g_appShow = nullptr;

// The taskbar: its tray button opens and closes the panel itself.
bool IsTaskbar(HWND wnd) {
    wchar_t cls[32] = L"";
    GetClassNameW(GetAncestor(wnd, GA_ROOT), cls, ARRAYSIZE(cls));
    return !wcscmp(cls, L"Shell_TrayWnd") ||
           !wcscmp(cls, L"Shell_SecondaryTrayWnd");
}

// Hide sets the flag with "mov byte ptr [reg+disp32], 1" (C6 8x disp32 01)
// before it starts the animation: take the offset from there.
void FindHidingFlag() {
    auto code = static_cast<BYTE const*>(g_appHide);
    if (!code) {
        return;
    }
    for (int i = 0; i < 0x300 - 7; i++) {
        if (code[i] == 0xC6 && (code[i + 1] & 0xF8) == 0x80 &&
            code[i + 1] != 0x84 && code[i + 6] == 1) {
            uint32_t disp = *reinterpret_cast<uint32_t const*>(code + i + 2);
            if (disp >= 0x40 && disp < 0x1000) {
                g_hidingOffset = disp;
                return;
            }
        }
        if (code[i] == 0xC3 && code[i + 1] == 0xCC) {
            return;  // end of the function
        }
    }
}

// The panel's window: the HWND is the singleton's first field after its
// interfaces (ShowAndPositionWindow passes [this+20h] to SetForegroundWindow).
constexpr size_t kAppWindowOffset = 0x20;

HWND PanelWindow(void* app) {
    HWND wnd = *reinterpret_cast<HWND*>(static_cast<BYTE*>(app) +
                                        kAppWindowOffset);
    DWORD pid = 0;
    if (!wnd || !IsWindow(wnd) || !GetWindowThreadProcessId(wnd, &pid) ||
        pid != GetCurrentProcessId()) {
        return nullptr;
    }
    return wnd;
}

// When the panel is opened from the tray, its own SetForegroundWindow is
// refused (the click went to the taskbar, another process), so it never
// has the focus. Joining the foreground window's input queue for the call
// lets it through.
void TakeFocus(HWND foreground) {
    void* app = g_appGetInstance();
    HWND wnd = app ? PanelWindow(app) : nullptr;
    if (!wnd) {
        Log(L"focus: the panel window was not found");
        return;
    }
    DWORD me = GetCurrentThreadId();
    DWORD them = foreground ? GetWindowThreadProcessId(foreground, nullptr) : 0;
    bool attached = them && them != me && AttachThreadInput(me, them, TRUE);
    BOOL ok = SetForegroundWindow(wnd);
    if (attached) {
        AttachThreadInput(me, them, FALSE);
    }
    bool taken = ok && GetForegroundWindow() == wnd;
    if (taken) {
        g_panelHadFocus = true;
        g_lastShowAt = 0;  // this launch is handled
    }
    Log(L"focus: taken by the panel: %ls", taken ? L"yes" : L"no");
}

// The panel's window when it can be found: XamlRoot.IsHostVisible stays
// true after HideWindow, so it is only the fallback.
bool PanelShown() {
    if (void* app = g_appGetInstance ? g_appGetInstance() : nullptr) {
        if (HWND wnd = PanelWindow(app)) {
            return IsWindowVisible(wnd);
        }
    }
    if (!g_roots) {
        return false;
    }
    for (auto const& weak : *g_roots) {
        auto root = weak.get();
        auto xamlRoot = root ? root.XamlRoot() : nullptr;
        if (xamlRoot && xamlRoot.IsHostVisible()) {
            return true;
        }
    }
    return false;
}

void WINAPI AppOnDeactivated_Hook(void* pThis) {
    HWND foreground = GetForegroundWindow();
    wchar_t cls[64] = L"";
    if (foreground) {
        GetClassNameW(foreground, cls, ARRAYSIZE(cls));
    }
    // The taskbar takes the focus on every click on it: right after the
    // panel is opened from the tray, and on the tray click that closes it.
    // The light dismiss would close the panel there, and in the second case
    // the tray button would then open it again. Left to the tray button and
    // to the timer (a click elsewhere on the taskbar).
    if (g_settings.hideOnFocusLoss && (!foreground || IsTaskbar(foreground))) {
        Log(L"system: panel deactivated by the taskbar, left open");
        return;
    }
    Log(L"system: panel deactivated, foreground %ls", cls);
    g_appOnDeactivated(pThis);
}

// Show runs on every launch, also when the panel is open already and a
// tray button only switches its page.
void WINAPI AppShow_Hook(void* pThis, void* args) {
    g_lastShowAt = GetTickCount64();
    g_appShow(pThis, args);
}

void ResetFocusState() {
    g_panelHadFocus = false;
    g_panelWasShown = false;
    g_focusPending = false;
    g_dismissAt = 0;
    g_taskbarSince = 0;
}

void WINAPI AppHideWindow_Hook(void* pThis) {
    Log(L"system: panel window hidden");
    g_appHideWindow(pThis);
    ResetFocusState();  // also when it is shown again before the next tick
}

void CheckFocus() {
    if (!g_settings.hideOnFocusLoss || !g_appGetInstance ||
        !g_appOnDeactivated) {
        return;
    }
    if (!PanelShown()) {
        ResetFocusState();
        return;
    }
    HWND foreground = GetForegroundWindow();
    if (!g_panelWasShown) {
        g_panelWasShown = true;
        g_shownOver = foreground;
        DWORD shownPid = 0;
        if (foreground) {
            GetWindowThreadProcessId(foreground, &shownPid);
        }
        g_focusPending = shownPid != GetCurrentProcessId();
    }
    if (g_focusPending) {
        // Not while the tray click is still held: on release the taskbar
        // takes the focus back and the system's light dismiss closes the
        // panel at once.
        if ((GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_RBUTTON)) &
            0x8000) {
            return;
        }
        g_focusPending = false;
        if (foreground == g_shownOver) {
            TakeFocus(foreground);
            foreground = GetForegroundWindow();
        }
    }
    if (!foreground) {
        return;  // between two windows
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(foreground, &pid);
    if (pid == GetCurrentProcessId()) {
        g_panelHadFocus = true;
        g_dismissAt = 0;
        return;
    }
    if (IsTaskbar(foreground)) {
        // The tray button closes the panel on its own; a click elsewhere on
        // the taskbar does not: once the mouse is released and the panel is
        // still shown a moment later, that is a focus loss.
        if (!g_panelHadFocus) {
            return;
        }
        if ((GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_RBUTTON)) &
            0x8000) {
            g_taskbarSince = 0;
            return;
        }
        ULONGLONG t = GetTickCount64();
        if (g_lastShowAt && t - g_lastShowAt < 1500) {
            // A tray button that opened another page of the open panel.
            g_lastShowAt = 0;
            g_taskbarSince = 0;
            Log(L"focus: the panel was launched again from the taskbar");
            TakeFocus(foreground);
            return;
        }
        if (!g_taskbarSince) {
            g_taskbarSince = t;
        }
        if (t - g_taskbarSince < 400) {
            return;
        }
    } else {
        g_taskbarSince = 0;
    }
    if (!g_panelHadFocus && foreground == g_shownOver) {
        return;  // opened without taking the focus; nothing else came in front
    }
    void* app = g_appGetInstance();
    if (!app) {
        return;
    }
    BYTE* hiding = g_hidingOffset
                       ? static_cast<BYTE*>(app) + g_hidingOffset
                       : nullptr;
    ULONGLONG now = GetTickCount64();
    if (!g_dismissAt) {
        wchar_t cls[64] = L"";
        GetClassNameW(foreground, cls, ARRAYSIZE(cls));
        g_dismissAt = now;
        if (hiding && *hiding) {
            // The system's light dismiss is already at it (or its flag is
            // stuck from before): wait. Hiding the window under a running
            // animation lets that animation hide the panel again later,
            // when it has been opened anew.
            Log(L"focus lost to %ls: the system is hiding the panel", cls);
        } else {
            Log(L"focus lost to %ls: hiding the panel", cls);
            g_appOnDeactivated(app);
        }
        return;
    }
    if (now - g_dismissAt < 1500) {
        return;  // the dismiss animation is running
    }
    if (!g_appHideWindow) {
        Log(L"focus lost: the panel is still shown");
        g_panelHadFocus = false;
        g_shownOver = foreground;
        return;
    }
    Log(L"focus lost: the panel is still shown, hiding the window");
    if (hiding) {
        *hiding = 0;
    }
    g_appHideWindow(app);
    ResetFocusState();
    g_shownOver = foreground;
}

void OnTimer() {
    CheckFocus();
    if (!g_page) {
        return;
    }
    auto page = g_page->page.get();
    if (!page) {
        ReleasePage();
        PruneUndo();
        return;
    }
    if (g_devicesDirty.exchange(false)) {
        Rebuild();
    } else {
        // Recycled or new item containers in the system's list.
        DecorateNativeOutputs();
        SyncVolume(g_page->output);
        SyncVolume(g_page->input);
    }
}

void AttachRoot(wux::FrameworkElement const& anyElement) {
    auto xamlRoot = anyElement.XamlRoot();
    auto root = xamlRoot ? xamlRoot.Content().try_as<wux::FrameworkElement>()
                         : nullptr;
    if (!root) {
        return;
    }
    if (!g_roots) {
        g_roots = new std::vector<winrt::weak_ref<wux::FrameworkElement>>();
    }
    for (auto const& r : *g_roots) {
        if (r.get() == root) {
            return;
        }
    }
    g_roots->push_back(winrt::make_weak(root));
    g_xamlThreadId = GetCurrentThreadId();
    Log(L"attached to %ls", winrt::get_class_name(root).c_str());

    auto weakRoot = winrt::make_weak(root);
    auto token = root.LayoutUpdated([weakRoot](auto&&, auto&&) {
        try {
            if (auto r = weakRoot.get()) {
                CheckRoot(r);
            }
        } catch (...) {
            Log(L"CheckRoot threw: %08X", winrt::to_hresult());
        }
    });
    Track(root, [token](wux::DependencyObject const& o) {
        o.as<wux::FrameworkElement>().LayoutUpdated(token);
    });

    if (!g_timer) {
        RegisterNotifications();
        g_timer = wux::DispatcherTimer();
        g_timer.Interval(std::chrono::milliseconds(250));
        g_timer.Tick([](auto&&, auto&&) {
            try {
                OnTimer();
            } catch (...) {
                Log(L"timer threw: %08X", winrt::to_hresult());
            }
        });
        g_timer.Start();
    }
    CheckRoot(root);
}

void CleanupOnXamlThread() {
    if (g_timer) {
        g_timer.Stop();
        g_timer = nullptr;
    }
    RunAllUndo();
    ReleasePage();
    delete g_roots;
    g_roots = nullptr;
    UnregisterNotifications();
}

// ===========================================================================
// Running code on the XAML thread (for settings changes and unload)
// ===========================================================================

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
        return true;  // never attached: nothing to do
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
                            Log(L"marshalled call threw: %08X",
                                   winrt::to_hresult());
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

// ===========================================================================
// Discovery
// ===========================================================================
//
// ControlCenter.dll's ControlCenterView::OnGotFocus override. The linker
// folded it with the same override of other ControlCenter classes, so `this`
// may be any of them; all that is used is the XAML root it lives in.

std::atomic<bool> g_discoveryHooked{false};

using OnGotFocus_t = int(WINAPI*)(void* pThis, void* args);
OnGotFocus_t OnGotFocus_Original;

int WINAPI OnGotFocus_Hook(void* pThis, void* args) {
    int ret = OnGotFocus_Original(pThis, args);
    try {
        wux::FrameworkElement element{nullptr};
        static_cast<::IUnknown*>(pThis)->QueryInterface(
            winrt::guid_of<wux::FrameworkElement>(), winrt::put_abi(element));
        if (element) {
            AttachRoot(element);
        }
    } catch (...) {
        Log(L"OnGotFocus hook threw: %08X", winrt::to_hresult());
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
            &OnGotFocus_Original,
            OnGotFocus_Hook,
        },
    };
    if (!WindhawkUtils::HookSymbols(controlCenter, hooks, ARRAYSIZE(hooks))) {
        Log(L"ControlCenterView::OnGotFocus not found; the mod is inactive");
        return;
    }
    // Only looked up, not hooked: for "hide on focus loss".
    WindhawkUtils::SYMBOL_HOOK appSymbols[] = {
        {
            {LR"(public: static class winrt::ControlCenter::ControlCenterApplication & __cdecl winrt::ControlCenter::ControlCenterApplication::GetInstance(void))"},
            reinterpret_cast<void**>(&g_appGetInstance),
            nullptr,
            true,
        },
        {
            {LR"(private: void __cdecl winrt::ControlCenter::ControlCenterApplication::OnDeactivated(void))"},
            reinterpret_cast<void**>(&g_appOnDeactivated),
            reinterpret_cast<void*>(AppOnDeactivated_Hook),
            true,
        },
        {
            {LR"(private: void __cdecl winrt::ControlCenter::ControlCenterApplication::HideWindow(void))"},
            reinterpret_cast<void**>(&g_appHideWindow),
            reinterpret_cast<void*>(AppHideWindow_Hook),
            true,
        },
        {
            {LR"(public: void __cdecl winrt::ControlCenter::ControlCenterApplication::Show(struct winrt::ControlCenter::ControlCenterLaunchArgs))"},
            reinterpret_cast<void**>(&g_appShow),
            reinterpret_cast<void*>(AppShow_Hook),
            true,
        },
        {
            {LR"(public: void __cdecl winrt::ControlCenter::ControlCenterApplication::Hide(struct winrt::ControlCenter::ControlCenterDismissArgs))"},
            &g_appHide,
            nullptr,
            true,
        },
    };
    WindhawkUtils::HookSymbols(controlCenter, appSymbols, ARRAYSIZE(appSymbols));
    FindHidingFlag();
    Log(L"panel dismiss: light dismiss %ls, hide window %ls, show %ls, "
        L"hiding flag %X",
        g_appGetInstance && g_appOnDeactivated ? L"found" : L"not found",
        g_appHideWindow ? L"found" : L"not found",
        g_appShow ? L"found" : L"not found", g_hidingOffset);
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

// In a starting ShellHost, ControlCenter.dll is loaded first and its
// ControlCenterMain then calls CoInitializeSecurity, which fails (and takes
// the process down) if COM has been used before it. Looking up symbols
// does, so the hooks wait for that call; if it never comes (COM security
// was set up already), they are installed a few seconds later.
std::atomic<bool> g_comSecurityDone{false};
HANDLE g_fallbackStop = nullptr;
HANDLE g_fallbackThread = nullptr;
std::atomic<bool> g_fallbackStarted{false};

void InstallWhenSafe() {
    if (g_discoveryHooked.load()) {
        return;
    }
    HMODULE module = GetModuleHandleW(L"ControlCenter.dll");
    if (!module) {
        return;
    }
    if (g_comSecurityDone.load()) {
        InstallDiscoveryHooks(module, true);
        return;
    }
    // Called from the loader hook and from Wh_ModAfterInit: one thread only.
    if (!g_fallbackStop || g_fallbackStarted.exchange(true)) {
        return;
    }
    Log(L"ControlCenter.dll loaded: waiting for its COM setup");
    g_fallbackThread = CreateThread(
        nullptr, 0,
        [](void*) -> DWORD {
            if (WaitForSingleObject(g_fallbackStop, 5000) == WAIT_TIMEOUT &&
                !g_discoveryHooked.load()) {
                Log(L"no COM setup seen: hooking now");
                g_comSecurityDone = true;
                InstallWhenSafe();
            }
            return 0;
        },
        nullptr, 0, nullptr);
}

using CoInitializeSecurity_t = decltype(&CoInitializeSecurity);
CoInitializeSecurity_t CoInitializeSecurity_Original;

HRESULT WINAPI CoInitializeSecurity_Hook(PSECURITY_DESCRIPTOR desc,
                                         LONG authCount,
                                         SOLE_AUTHENTICATION_SERVICE* auth,
                                         void* reserved1,
                                         DWORD authnLevel,
                                         DWORD impLevel,
                                         void* authList,
                                         DWORD capabilities,
                                         void* reserved3) {
    HRESULT hr = CoInitializeSecurity_Original(
        desc, authCount, auth, reserved1, authnLevel, impLevel, authList,
        capabilities, reserved3);
    if (!g_comSecurityDone.exchange(true)) {
        Log(L"COM setup done (%08X)", hr);
        InstallWhenSafe();
    }
    return hr;
}

using LoadLibraryExW_t = decltype(&LoadLibraryExW);
LoadLibraryExW_t LoadLibraryExW_Original;

HMODULE WINAPI LoadLibraryExW_Hook(LPCWSTR path, HANDLE file, DWORD flags) {
    HMODULE result = LoadLibraryExW_Original(path, file, flags);
    if (result && path && !g_discoveryHooked.load() &&
        IsControlCenterDll(path)) {
        // By name, not the returned handle: a data-file mapping is not code.
        InstallWhenSafe();
    }
    return result;
}

}  // namespace

BOOL Wh_ModInit() {
    Log(L"init");
    ReadSettings();
    if (HMODULE module = GetModuleHandleW(L"ControlCenter.dll")) {
        InstallDiscoveryHooks(module, false);
        return TRUE;
    }
    // Loaded by WinRT activation the first time Quick Settings opens.
    HMODULE kernelBase = GetModuleHandleW(L"kernelbase.dll");
    auto target = kernelBase ? reinterpret_cast<LoadLibraryExW_t>(
                                   GetProcAddress(kernelBase, "LoadLibraryExW"))
                             : nullptr;
    if (target) {
        WindhawkUtils::SetFunctionHook(target, LoadLibraryExW_Hook,
                                       &LoadLibraryExW_Original);
        Log(L"waiting for ControlCenter.dll");
    }
    HMODULE combase = LoadLibraryW(L"combase.dll");
    auto coSecurity = combase ? reinterpret_cast<CoInitializeSecurity_t>(
                                    GetProcAddress(combase, "CoInitializeSecurity"))
                              : nullptr;
    if (coSecurity) {
        WindhawkUtils::SetFunctionHook(coSecurity, CoInitializeSecurity_Hook,
                                       &CoInitializeSecurity_Original);
    } else {
        g_comSecurityDone = true;
    }
    g_fallbackStop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    return TRUE;
}

void Wh_ModAfterInit() {
    InstallWhenSafe();
}

void Wh_ModUninit() {
    Log(L"uninit");
    if (g_fallbackStop) {
        SetEvent(g_fallbackStop);
        if (g_fallbackThread) {
            WaitForSingleObject(g_fallbackThread, INFINITE);
            CloseHandle(g_fallbackThread);
        }
        CloseHandle(g_fallbackStop);
    }
    for (int attempt = 0; attempt < 25; attempt++) {
        if (RunOnXamlThread(&CleanupOnXamlThread)) {
            Log(L"restored");
            return;
        }
        Sleep(200);
    }
    Log(L"could not reach the XAML thread; the page may keep the changes");
}

BOOL Wh_ModSettingsChanged(BOOL* bReload) {
    // The page is rebuilt from scratch with the new settings.
    *bReload = TRUE;
    return TRUE;
}
