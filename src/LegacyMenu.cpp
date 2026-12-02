// SPDX-License-Identifier: GPL-3.0-only
#include <Windows.h>
#include <CommCtrl.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <iterator>
#include <mutex>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "Functions.h"
#include "Globals.h"
#include "IPluginInterface.h"
#include "SGameUpdateEvent.h"
#include "ZActor.h"

namespace {
constexpr wchar_t WindowClass[] = L"Hitman3LegacyModMenu";
constexpr int ActorListId = 100;
constexpr int RefreshId = 101;
constexpr int WakeId = 102;
constexpr int NoPauseId = 103;
constexpr UINT_PTR RefreshTimer = 1;

void WriteLog(const char* message, DWORD error = ERROR_SUCCESS, bool reset = false) noexcept {
    constexpr wchar_t name[] = L"HITMAN3-LegacyModMenu.log";
    wchar_t path[MAX_PATH]{};
    const DWORD length = GetTempPathW(static_cast<DWORD>(std::size(path)), path);
    if (!length || length + std::size(name) > std::size(path))
        return;

    std::copy(std::begin(name), std::end(name), path + length);
    const DWORD access = reset ? GENERIC_WRITE : FILE_APPEND_DATA;
    const HANDLE file = CreateFileW(path, access, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, reset ? CREATE_ALWAYS : OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return;

    SYSTEMTIME time{};
    GetLocalTime(&time);
    char line[256]{};
    const int size = std::snprintf(line, sizeof(line), "%02d:%02d:%02d [PID %lu] %s (Win32=%lu)\r\n",
        static_cast<int>(time.wHour), static_cast<int>(time.wMinute), static_cast<int>(time.wSecond),
        GetCurrentProcessId(), message, error);
    if (size > 0 && static_cast<size_t>(size) < sizeof(line)) {
        DWORD written = 0;
        WriteFile(file, line, static_cast<DWORD>(size), &written, nullptr);
    }
    CloseHandle(file);
}

bool IsLaunchBuild() {
    wchar_t image[MAX_PATH]{};
    if (!GetModuleFileNameW(nullptr, image, MAX_PATH))
        return false;

    DWORD ignored = 0;
    DWORD size = GetFileVersionInfoSizeW(image, &ignored);
    if (!size)
        return false;

    std::vector<std::uint8_t> version(size);
    if (!GetFileVersionInfoW(image, 0, size, version.data()))
        return false;

    void* data = nullptr;
    UINT length = 0;
    if (!VerQueryValueW(version.data(), L"\\", &data, &length) || length < sizeof(VS_FIXEDFILEINFO))
        return false;

    const auto* fixed = static_cast<const VS_FIXEDFILEINFO*>(data);
    return fixed->dwSignature == 0xFEEF04BD && fixed->dwFileVersionMS == MAKELONG(10, 3)
        && fixed->dwFileVersionLS == 0;
}

struct ActorRow {
    unsigned index;
    ZActor* actor;
    ZEntityType** entity;
    bool pacified;
    wchar_t label[256];
};
}

class LegacyMenu final : public IPluginInterface {
public:
    ~LegacyMenu() override;
    void Init() override;
    void OnEngineInitialized() override;

private:
    DEFINE_PLUGIN_DETOUR(LegacyMenu, LRESULT, GameWindow,
        ZApplicationEngineWin32*, HWND, UINT, WPARAM, LPARAM)
    DEFINE_PLUGIN_DETOUR(LegacyMenu, bool, AppOption, const ZString&, bool)
    DEFINE_PLUGIN_DETOUR(LegacyMenu, void, SceneLoad, ZEntitySceneContext*, ZSceneData&)

    static LRESULT CALLBACK PanelProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK ControlProc(HWND control, UINT message, WPARAM wParam, LPARAM lParam,
        UINT_PTR subclass, DWORD_PTR context);
    void Toggle(HWND owner);
    void RefreshList();
    void WakeSelection();
    void OnFrame(const SGameUpdateEvent& event);

    HWND panel_ = nullptr;
    HWND list_ = nullptr;
    HWND status_ = nullptr;
    HINSTANCE module_ = nullptr;
    bool mounted_ = false;
    bool frameRegistered_ = false;
    std::atomic<bool> loggedWindow_{false};
    std::atomic<bool> loggedFrame_{false};
    std::atomic<bool> noPause_{false};
    std::atomic<bool> scanRequested_{false};
    std::mutex actorsMutex_;
    std::vector<ActorRow> actors_;
    std::vector<ActorRow> displayed_;
    std::optional<ActorRow> wake_;
    unsigned revision_ = 0;
    unsigned displayedRevision_ = 0;
};

void LegacyMenu::Init() {
    WriteLog("LegacyModMenu Init", ERROR_SUCCESS, true);
    if (!IsLaunchBuild()) {
        WriteLog("Version check failed. Expected executable file version 3.10.0.0");
        return;
    }

    WriteLog("Executable version accepted");
    mounted_ = true;
    Hooks::ZApplicationEngineWin32_MainWindowProc->AddDetour(this, &LegacyMenu::GameWindow);
    Hooks::GetApplicationOptionBool->AddDetour(this, &LegacyMenu::AppOption);
    Hooks::ZEntitySceneContext_LoadScene->AddDetour(this, &LegacyMenu::SceneLoad);
    WriteLog("Detours registered with the SDK");
}

void LegacyMenu::OnEngineInitialized() {
    WriteLog("SDK called OnEngineInitialized");
    if (!mounted_ || frameRegistered_)
        return;
    if (!Globals::GameLoopManager) {
        WriteLog("GameLoopManager unavailable");
        return;
    }

    const ZMemberDelegate<LegacyMenu, void(const SGameUpdateEvent&)> delegate(this, &LegacyMenu::OnFrame);
    Hooks::ZGameLoopManager_RegisterFrameUpdate->Call(
        Globals::GameLoopManager, delegate, 0, EUpdateMode::eUpdatePlayMode);
    frameRegistered_ = true;
    WriteLog("Requested gameplay frame callback");
}

LegacyMenu::~LegacyMenu() {
    if (!mounted_)
        return;

    if (frameRegistered_ && Globals::GameLoopManager) {
        const ZMemberDelegate<LegacyMenu, void(const SGameUpdateEvent&)> delegate(this, &LegacyMenu::OnFrame);
        Hooks::ZGameLoopManager_UnregisterFrameUpdate->Call(
            Globals::GameLoopManager, delegate, 0, EUpdateMode::eUpdatePlayMode);
    }

    Hooks::ZApplicationEngineWin32_MainWindowProc->RemoveDetoursWithContext(this);
    Hooks::GetApplicationOptionBool->RemoveDetoursWithContext(this);
    Hooks::ZEntitySceneContext_LoadScene->RemoveDetoursWithContext(this);

    if (panel_ && GetWindowThreadProcessId(panel_, nullptr) == GetCurrentThreadId())
        DestroyWindow(panel_);
    if (module_)
        UnregisterClassW(WindowClass, module_);
}

DECLARE_PLUGIN_DETOUR(LegacyMenu, LRESULT, GameWindow,
    ZApplicationEngineWin32*, HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (!loggedWindow_.exchange(true, std::memory_order_relaxed))
        WriteLog("Game window hook received its first message");
    if (message == WM_KEYUP && wParam == VK_F7) {
        WriteLog("Game window received F7");
        Toggle(window);
        return HookResult<LRESULT>(HookAction::Return(), 0);
    }
    if (message == WM_ACTIVATEAPP && noPause_.load())
        return HookResult<LRESULT>(HookAction::Return(), DefWindowProcW(window, message, wParam, lParam));
    return HookResult<LRESULT>(HookAction::Continue());
}

DECLARE_PLUGIN_DETOUR(LegacyMenu, bool, AppOption, const ZString& name, bool) {
    if (noPause_.load() && name.c_str()) {
        const std::string_view option(name.c_str());
        if (option == "PauseOnFocusLoss")
            return HookResult<bool>(HookAction::Return(), false);
        if (option == "NO_MINIMIZE_FOCUSLOSS")
            return HookResult<bool>(HookAction::Return(), true);
    }
    return HookResult<bool>(HookAction::Continue());
}

DECLARE_PLUGIN_DETOUR(LegacyMenu, void, SceneLoad, ZEntitySceneContext*, ZSceneData&) {
    {
        std::lock_guard lock(actorsMutex_);
        actors_.clear();
        wake_.reset();
        ++revision_;
    }
    scanRequested_ = true;
    return HookResult<void>(HookAction::Continue());
}

void LegacyMenu::OnFrame(const SGameUpdateEvent&) {
    if (!loggedFrame_.exchange(true, std::memory_order_relaxed))
        WriteLog("First gameplay frame callback received");
    const bool scan = scanRequested_.exchange(false);
    std::optional<ActorRow> request;
    {
        std::lock_guard lock(actorsMutex_);
        request.swap(wake_);
    }
    if ((!scan && !request) || !Globals::ActorManager || !Globals::NextActorId)
        return;

    auto& active = Globals::ActorManager->m_aActiveActors;
    const unsigned count = (std::min)(static_cast<unsigned>(*Globals::NextActorId),
        static_cast<unsigned>(sizeof(active) / sizeof(active[0])));
    if (request && request->index < count) {
        auto& current = active[request->index];
        auto* actor = current.m_pInterfaceRef;
        if (actor && actor == request->actor && current.m_ref.m_pEntity == request->entity
            && actor->IsPacified() && !actor->IsDead() && !actor->m_bBodyHidden
            && !actor->m_bIsBeingDragged && !actor->m_bIsBeingDumped) {
            Functions::ZActor_ReviveActor->Call(actor);
        }
    }

    std::vector<ActorRow> rows;
    rows.reserve(count);
    for (unsigned index = 0; index < count; ++index) {
        auto& entry = active[index];
        auto* actor = entry.m_pInterfaceRef;
        if (!actor || !entry.m_ref.m_pEntity)
            continue;

        ActorRow row{index, actor, entry.m_ref.m_pEntity, actor->IsPacified() && !actor->IsDead(), {}};
        wchar_t name[96]{};
        if (const char* utf8 = actor->m_sActorName.c_str()) {
            MultiByteToWideChar(CP_UTF8, 0, utf8, -1, name, static_cast<int>(std::size(name)));
        }
        const wchar_t* state = actor->IsDead() ? L"Dead" : row.pacified ? L"KO" : L"Active";
        swprintf_s(row.label, L"%u  %ls  |  %ls  |  Model %d / %d", index, name[0] ? name : L"NPC",
            state, actor->m_nOutfitCharset, actor->m_nOutfitVariation);
        rows.push_back(row);
    }
    {
        std::lock_guard lock(actorsMutex_);
        actors_ = std::move(rows);
        ++revision_;
    }
}

void LegacyMenu::Toggle(HWND owner) {
    if (!panel_) {
        if (!module_) {
            if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
                | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR>(&LegacyMenu::PanelProc), &module_)) {
                WriteLog("GetModuleHandleExW failed", GetLastError());
                return;
            }

            WNDCLASSW cls{};
            cls.lpfnWndProc = &LegacyMenu::PanelProc;
            cls.hInstance = module_;
            cls.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
            cls.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
            cls.lpszClassName = WindowClass;
            if (!RegisterClassW(&cls)) {
                WriteLog("RegisterClassW failed", GetLastError());
                module_ = nullptr;
                return;
            }
        }

        RECT ownerRect{};
        GetWindowRect(owner, &ownerRect);
        panel_ = CreateWindowExW(WS_EX_TOOLWINDOW, WindowClass, L"HITMAN 3 Legacy Mod Menu",
            WS_POPUP | WS_CAPTION | WS_SYSMENU, ownerRect.left + 48, ownerRect.top + 60,
            548, 408, owner, nullptr, module_, this);
        if (!panel_) {
            WriteLog("CreateWindowExW failed", GetLastError());
            return;
        }
        WriteLog("Panel window created");
    }

    if (IsWindowVisible(panel_)) {
        ShowWindow(panel_, SW_HIDE);
        SetForegroundWindow(owner);
    } else {
        scanRequested_ = true;
        ShowWindow(panel_, SW_SHOWNOACTIVATE);
        if (!SetWindowPos(panel_, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE))
            WriteLog("SetWindowPos failed", GetLastError());
        WriteLog(IsWindowVisible(panel_) ? "Panel window is visible" : "Panel window is hidden");
    }
}

void LegacyMenu::RefreshList() {
    const LRESULT selection = SendMessageW(list_, LB_GETCURSEL, 0, 0);
    ZActor* selected = selection != LB_ERR && static_cast<size_t>(selection) < displayed_.size()
        ? displayed_[static_cast<size_t>(selection)].actor : nullptr;
    {
        std::lock_guard lock(actorsMutex_);
        if (displayedRevision_ == revision_)
            return;
        displayedRevision_ = revision_;
        displayed_ = actors_;
    }

    SendMessageW(list_, WM_SETREDRAW, FALSE, 0);
    SendMessageW(list_, LB_RESETCONTENT, 0, 0);
    for (const ActorRow& row : displayed_) {
        const LRESULT index = SendMessageW(list_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(row.label));
        if (row.actor == selected && index >= 0)
            SendMessageW(list_, LB_SETCURSEL, static_cast<WPARAM>(index), 0);
    }
    SendMessageW(list_, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(list_, nullptr, TRUE);

    wchar_t message[96]{};
    swprintf_s(message, L"NPCs in latest snapshot: %zu", displayed_.size());
    SetWindowTextW(status_, message);
}

void LegacyMenu::WakeSelection() {
    const LRESULT selection = SendMessageW(list_, LB_GETCURSEL, 0, 0);
    if (selection == LB_ERR || static_cast<size_t>(selection) >= displayed_.size()
        || !displayed_[static_cast<size_t>(selection)].pacified) {
        SetWindowTextW(status_, L"Select an unconscious NPC first.");
        return;
    }

    std::lock_guard lock(actorsMutex_);
    if (revision_ != displayedRevision_) {
        SetWindowTextW(status_, L"NPC list changed. Select the NPC again.");
        return;
    }
    wake_ = displayed_[static_cast<size_t>(selection)];
    SetWindowTextW(status_, L"Queued for the next gameplay frame.");
}

LRESULT CALLBACK LegacyMenu::ControlProc(HWND control, UINT message, WPARAM wParam, LPARAM lParam,
        UINT_PTR subclass, DWORD_PTR) {
    if (message == WM_KEYUP && (wParam == VK_F7 || wParam == VK_ESCAPE))
        return SendMessageW(GetParent(control), message, wParam, lParam);
    if (message == WM_NCDESTROY)
        RemoveWindowSubclass(control, &LegacyMenu::ControlProc, subclass);
    return DefSubclassProc(control, message, wParam, lParam);
}

LRESULT CALLBACK LegacyMenu::PanelProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        const auto* data = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(data->lpCreateParams));
    }

    auto* menu = reinterpret_cast<LegacyMenu*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!menu)
        return DefWindowProcW(window, message, wParam, lParam);

    switch (message) {
    case WM_CREATE: {
        const auto control = [&](const wchar_t* type, const wchar_t* label, DWORD style,
                                 int x, int y, int width, int height, int id) {
            HWND child = CreateWindowExW(0, type, label, WS_CHILD | WS_VISIBLE | style, x, y, width, height,
                window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), menu->module_, nullptr);
            if (id != 0 && child)
                SetWindowSubclass(child, &LegacyMenu::ControlProc, 1, 0);
            SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
            return child;
        };
        control(L"STATIC", L"Mission NPCs", 0, 14, 14, 490, 20, 0);
        menu->list_ = control(L"LISTBOX", L"", WS_BORDER | WS_VSCROLL | LBS_NOINTEGRALHEIGHT,
            14, 39, 505, 228, ActorListId);
        control(L"BUTTON", L"Refresh NPCs", BS_PUSHBUTTON, 14, 280, 114, 28, RefreshId);
        control(L"BUTTON", L"Wake selected NPC", BS_PUSHBUTTON, 138, 280, 152, 28, WakeId);
        control(L"BUTTON", L"Keep game running on focus loss", BS_AUTOCHECKBOX, 14, 320, 300, 22, NoPauseId);
        menu->status_ = control(L"STATIC", L"Enter a mission to list its NPCs.", 0, 14, 350, 505, 22, 0);
        SetTimer(window, RefreshTimer, 200, nullptr);
        return 0;
    }
    case WM_COMMAND:
        if (HIWORD(wParam) == BN_CLICKED) {
            switch (LOWORD(wParam)) {
            case RefreshId:
                menu->scanRequested_ = true;
                SetWindowTextW(menu->status_, L"Waiting for a gameplay frame...");
                return 0;
            case WakeId:
                menu->WakeSelection();
                return 0;
            case NoPauseId:
                menu->noPause_ = IsDlgButtonChecked(window, NoPauseId) == BST_CHECKED;
                return 0;
            }
        }
        break;
    case WM_TIMER:
        if (wParam == RefreshTimer && IsWindowVisible(window))
            menu->RefreshList();
        return 0;
    case WM_KEYUP:
        if (wParam == VK_F7 || wParam == VK_ESCAPE) {
            menu->Toggle(GetWindow(window, GW_OWNER));
            return 0;
        }
        break;
    case WM_CLOSE:
        menu->Toggle(GetWindow(window, GW_OWNER));
        return 0;
    case WM_DESTROY:
        KillTimer(window, RefreshTimer);
        menu->panel_ = nullptr;
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

DEFINE_ZHM_PLUGIN(LegacyMenu)
DECLARE_ZHM_PLUGIN(LegacyMenu)
