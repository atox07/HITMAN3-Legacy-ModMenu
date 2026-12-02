// SPDX-License-Identifier: GPL-3.0-only
#include <Windows.h>
#include <imgui.h>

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
#include "Overlay.h"
#include "Player.h"
#include "SGameUpdateEvent.h"
#include "ZActor.h"

namespace {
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

    void Draw();
    void DrawActors();
    void OnFrame(const SGameUpdateEvent& event);

    bool mounted_ = false;
    bool overlay_ = false;
    bool player_ = false;
    bool frameRegistered_ = false;
    std::atomic<bool> loggedFrame_{false};
    std::atomic<bool> noPause_{false};
    std::atomic<bool> scanRequested_{true};
    std::mutex actorsMutex_;
    std::vector<ActorRow> actors_;
    std::optional<ActorRow> wake_;
    unsigned revision_ = 0;
    unsigned displayedRevision_ = 0;
    int selected_ = -1;
};

void LegacyMenu::Init() {
    WriteLog("LegacyModMenu Init", ERROR_SUCCESS, true);
    if (!IsLaunchBuild()) {
        WriteLog("Version check failed. Expected executable file version 3.10.0.0");
        return;
    }

    mounted_ = true;
    overlay_ = Overlay::Start([](void* context) {
        static_cast<LegacyMenu*>(context)->Draw();
    }, this);
    player_ = overlay_ && Player::Start();
    WriteLog(overlay_ ? "DXGI factory hooks installed" : "DXGI factory hooks unavailable");
    WriteLog(player_ ? "Native player hooks installed" : "Native player hooks unavailable");

    Hooks::ZApplicationEngineWin32_MainWindowProc->AddDetour(this, &LegacyMenu::GameWindow);
    Hooks::GetApplicationOptionBool->AddDetour(this, &LegacyMenu::AppOption);
    Hooks::ZEntitySceneContext_LoadScene->AddDetour(this, &LegacyMenu::SceneLoad);
}

void LegacyMenu::OnEngineInitialized() {
    WriteLog("SDK called OnEngineInitialized");
    if (!mounted_ || frameRegistered_ || !Globals::GameLoopManager)
        return;

    const ZMemberDelegate<LegacyMenu, void(const SGameUpdateEvent&)> delegate(this, &LegacyMenu::OnFrame);
    Hooks::ZGameLoopManager_RegisterFrameUpdate->Call(
        Globals::GameLoopManager, delegate, 0, EUpdateMode::eUpdatePlayMode);
    frameRegistered_ = true;
}

LegacyMenu::~LegacyMenu() {
    if (!mounted_)
        return;

    if (overlay_) Overlay::Stop();
    if (player_) Player::Stop();
    if (frameRegistered_ && Globals::GameLoopManager) {
        const ZMemberDelegate<LegacyMenu, void(const SGameUpdateEvent&)> delegate(this, &LegacyMenu::OnFrame);
        Hooks::ZGameLoopManager_UnregisterFrameUpdate->Call(
            Globals::GameLoopManager, delegate, 0, EUpdateMode::eUpdatePlayMode);
    }

    Hooks::ZApplicationEngineWin32_MainWindowProc->RemoveDetoursWithContext(this);
    Hooks::GetApplicationOptionBool->RemoveDetoursWithContext(this);
    Hooks::ZEntitySceneContext_LoadScene->RemoveDetoursWithContext(this);
}

DECLARE_PLUGIN_DETOUR(LegacyMenu, LRESULT, GameWindow,
    ZApplicationEngineWin32*, HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (overlay_ && Overlay::Input(window, message, wParam, lParam))
        return HookResult<LRESULT>(HookAction::Return(), 0);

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
    Player::RequestNoclip(false);
    {
        std::lock_guard lock(actorsMutex_);
        actors_.clear();
        wake_.reset();
        ++revision_;
    }
    scanRequested_ = true;
    return HookResult<void>(HookAction::Continue());
}

void LegacyMenu::OnFrame(const SGameUpdateEvent& event) {
    if (!loggedFrame_.exchange(true, std::memory_order_relaxed))
        WriteLog("First gameplay frame callback received");
    Player::Update(static_cast<float>(event.m_GameTimeDelta.ToSeconds()), Overlay::GameInputAvailable());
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

void LegacyMenu::Draw() {
    ImGui::SetNextWindowSize(ImVec2(540, 390), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(30, 30), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("HITMAN 3 Legacy Mod Menu")) {
        ImGui::TextDisabled("F7 / ESC  |  Chiudi");
        ImGui::Separator();
        if (ImGui::BeginTabBar("Sections")) {
            if (ImGui::BeginTabItem("Giocatore")) {
                const int state = Player::InvincibilityState();
                bool invincible = state == 1;
                ImGui::BeginDisabled(state < 0);
                if (ImGui::Checkbox("Invincibilita", &invincible))
                    Player::RequestInvincibility(invincible);
                ImGui::EndDisabled();
                if (state < 0)
                    ImGui::TextDisabled(player_ ? "Disponibile durante la missione." : "Build non riconosciuta dai controlli giocatore.");

                const int ammoState = Player::InfiniteAmmoState();
                bool infiniteAmmo = ammoState == 1;
                ImGui::BeginDisabled(ammoState < 0);
                if (ImGui::Checkbox("Munizioni infinite", &infiniteAmmo))
                    Player::RequestInfiniteAmmo(infiniteAmmo);
                ImGui::EndDisabled();

                const int noclipState = Player::NoclipState();
                bool noclip = noclipState == 1;
                ImGui::BeginDisabled(noclipState < 0);
                if (ImGui::Checkbox("Noclip", &noclip))
                    Player::RequestNoclip(noclip);
                ImGui::EndDisabled();
                if (noclip)
                    ImGui::TextDisabled("Chiudi F7. WASD, Spazio, Ctrl. Shift accelera.");

                bool noPause = noPause_.load();
                if (ImGui::Checkbox("Continua quando il gioco perde il focus", &noPause))
                    noPause_.store(noPause);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("NPC")) {
                DrawActors();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }
    ImGui::End();
}

void LegacyMenu::DrawActors() {
    if (ImGui::Button("Aggiorna elenco"))
        scanRequested_.store(true);

    std::lock_guard lock(actorsMutex_);
    if (displayedRevision_ != revision_) {
        selected_ = -1;
        displayedRevision_ = revision_;
    }

    ImGui::SameLine();
    const bool valid = selected_ >= 0 && static_cast<size_t>(selected_) < actors_.size()
        && actors_[static_cast<size_t>(selected_)].pacified;
    ImGui::BeginDisabled(!valid);
    if (ImGui::Button("Risveglia NPC") && valid)
        wake_ = actors_[static_cast<size_t>(selected_)];
    ImGui::EndDisabled();

    if (ImGui::BeginChild("Actors", ImVec2(0, 0), ImGuiChildFlags_Borders)) {
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(actors_.size()));
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                char label[1024]{};
                WideCharToMultiByte(CP_UTF8, 0, actors_[static_cast<size_t>(i)].label,
                    -1, label, static_cast<int>(std::size(label)), nullptr, nullptr);
                ImGui::PushID(i);
                if (ImGui::Selectable(label, selected_ == i))
                    selected_ = i;
                ImGui::PopID();
            }
        }
    }
    ImGui::EndChild();
}

DEFINE_ZHM_PLUGIN(LegacyMenu)
DECLARE_ZHM_PLUGIN(LegacyMenu)
