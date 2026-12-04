// SPDX-License-Identifier: GPL-3.0-only
#include <Windows.h>
#include <imgui.h>
#include <ImGuizmo.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <filesystem>
#include <future>
#include <iterator>
#include <mutex>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "Functions.h"
#include "Globals.h"
#include "IPluginInterface.h"
#include "LegacyCombat.h"
#include "LegacyNpcActions.h"
#include "LegacyTargets.h"
#include "Overlay.h"
#include "Player.h"
#include "SGameUpdateEvent.h"
#include "Spooner.h"
#include "ZActor.h"
#include "hitman-catalog.hpp"
#include "hitman-disguise-hooks.hpp"
#include "hitman-guard-visibility.hpp"
#include "hitman-world-items.hpp"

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

enum class NpcAction { Move, DropWeapon, GiveWeapon, AttackArmed, AttackUnarmed, AssignBodyguard, SpawnBodyguard };

using NpcResult = LegacyNpcActions::Result;
using GameClock = std::chrono::steady_clock;
constexpr std::size_t MaxBodyguards = 4;

struct ActorRow {
    unsigned index;
    ZActor* actor;
    ZEntityType** entity;
    bool pacified;
    wchar_t label[256];
};

struct NpcRequest {
    ActorRow actor;
    NpcAction action;
    GameClock::time_point deadline{};
    bool weaponRequested = false;
    bool reset = false;
    bool waking = false;
};

struct Bodyguard {
    LegacyOutfits::EntityRef entity;
    ZActor* actor;
    void* opponent = nullptr;
    GameClock::time_point readyBy;
    bool following = false;
    bool equipOnSpawn = false;
    GameClock::time_point refreshFollowAt{};
    int previousRole = 0;
};

std::vector<LegacyCatalog::Item> LoadInstalledCatalog() {
    wchar_t image[32768]{};
    const auto copied = GetModuleFileNameW(nullptr, image, static_cast<DWORD>(std::size(image)));
    if (!copied || copied >= std::size(image))
        throw std::runtime_error("Percorso di HITMAN 3 non disponibile");
    return LegacyCatalog::Load(std::filesystem::path(image).parent_path().parent_path() / L"Runtime");
}

struct ItemRequest {
    LegacyInventory::Guid id;
    bool placeInWorld;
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
    void DrawNpcActions(const ActorRow* actor, bool showSpawn);
    void DrawInventory();
    void OnFrame(const SGameUpdateEvent& event);
    NpcResult ApplyCombatRequest(NpcRequest& request, void* player);
    void UpdateBodyguards(unsigned actorCount, void* player);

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
    std::optional<ActorRow> model_;
    std::optional<ActorRow> target_;
    std::optional<NpcRequest> npcRequest_;
    std::mutex inventoryMutex_;
    std::vector<ItemRequest> itemRequests_;
    std::future<std::vector<LegacyCatalog::Item>> catalogLoad_;
    std::vector<LegacyCatalog::Item> catalog_;
    std::string catalogError_;
    ImGuiTextFilter itemFilter_;
    int itemSelected_ = -1;
    bool catalogStarted_ = false;
    bool disguiseHooks_ = false;
    bool visibilityAvailable_ = false;
    LegacyInventory::Binding inventory_;
    LegacyTargets::Binding targets_;
    Spooner::Editor spooner_;
    LegacyNpcActions::Binding npcActions_;
    LegacyCombat::Control combat_;
    std::atomic<bool> combatAvailable_{false};
    std::atomic<bool> spawnBodyguardAvailable_{false};
    std::atomic<bool> shotTrackingAvailable_{false};
    std::atomic<unsigned> bodyguardCount_{0};
    std::vector<Bodyguard> bodyguards_;
    GameClock::time_point nextBodyguardUpdate_{};
    std::atomic<bool> spoonerAvailable_{false};
    bool openSpooner_ = false;
    std::atomic<LegacyNpcActions::Result> npcResult_{LegacyNpcActions::Result::Idle};
    std::atomic<bool> spoonerVisible_{false};
    std::atomic<bool> inMission_{false};
    std::atomic<int> inventoryResult_{0};
    std::atomic<int> modelResult_{0};
    std::atomic<LegacyTargets::Result> targetResult_{LegacyTargets::Result::Idle};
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
    if (player_) {
        auto* base = reinterpret_cast<std::uint8_t*>(GetModuleHandleW(nullptr));
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        const auto* image = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
        const auto size = image->OptionalHeader.SizeOfImage;
        disguiseHooks_ = LegacyDisguise::Install(base, size, [](void* actor) {
            auto* npc = static_cast<ZActor*>(actor);
            return npc->IsDead() || npc->IsPacified();
        });
        visibilityAvailable_ = LegacyGuardVisibility::Bind(base, size);
        inventory_ = LegacyInventory::Bind(base, size);
        targets_ = LegacyTargets::Bind(base, size);
        spoonerAvailable_.store(spooner_.Bind(base, size));
        npcActions_ = LegacyNpcActions::Bind(base, size);
        combatAvailable_.store(combat_.Bind(base, size));
        spawnBodyguardAvailable_.store(combat_.CanSpawn());
        shotTrackingAvailable_.store(combat_.CanTrackShots());
        WriteLog(combat_.CanTrackShots() ? "Native incoming-shot receiver hooked" : "Incoming-shot hook unavailable");
        WriteLog(combatAvailable_.load() ? "Native NPC combat goals available" : "NPC combat signatures did not match");
        WriteLog(spawnBodyguardAvailable_.load() ? "NPC spawn bindings available" : "NPC spawn signatures did not match");
        WriteLog(spoonerAvailable_.load() ? "Spooner bindings available" : "Spooner signatures did not match");
        WriteLog(npcActions_.drop ? "Native NPC weapon drop available" : "NPC weapon drop signatures did not match");
        LegacyWorldItems::binding = LegacyWorldItems::Bind(base, size);
        WriteLog(disguiseHooks_ ? "Native model and disguise hooks installed" : "Model and disguise signatures did not match");
        WriteLog(visibilityAvailable_ ? "Native AI visibility toggle available" : "AI visibility signatures did not match");
        WriteLog(inventory_.request ? "Native inventory request available" : "Inventory signatures did not match");
        WriteLog(targets_.manager ? "Native target objective available" : "Target objective signatures did not match");
        WriteLog(LegacyWorldItems::binding.request ? "Native world item request available" : "World item signatures did not match");
    }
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
    if (disguiseHooks_) LegacyDisguise::Stop();
    LegacyGuardVisibility::Update(false);
    combat_.Stop();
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
    spooner_.Reset();
    combat_.Reset();
    bodyguards_.clear();
    bodyguardCount_.store(0);
    nextBodyguardUpdate_ = {};
    Player::RequestNoclip(false);
    inMission_.store(false);
    LegacyGuardVisibility::requested.store(false);
    LegacyGuardVisibility::Update(false);
    LegacyWorldItems::SceneChanged();
    inventoryResult_.store(0);
    modelResult_.store(0);
    targetResult_.store(LegacyTargets::Result::Idle);
    npcResult_.store(LegacyNpcActions::Result::Idle);
    {
        std::lock_guard lock(inventoryMutex_);
        itemRequests_.clear();
    }
    {
        std::lock_guard lock(actorsMutex_);
        actors_.clear();
        wake_.reset();
        model_.reset();
        target_.reset();
        npcRequest_.reset();
        ++revision_;
    }
    scanRequested_ = true;
    return HookResult<void>(HookAction::Continue());
}

void LegacyMenu::OnFrame(const SGameUpdateEvent& event) {
    if (!loggedFrame_.exchange(true, std::memory_order_relaxed))
        WriteLog("First gameplay frame callback received");
    const auto delta = static_cast<float>(event.m_GameTimeDelta.ToSeconds());
    std::vector<ItemRequest> itemRequests;
    {
        std::lock_guard lock(inventoryMutex_);
        itemRequests.swap(itemRequests_);
    }
    struct ItemFrame {
        LegacyMenu& menu;
        const std::vector<ItemRequest>& requests;
        void* player = nullptr;
    } frame{*this, itemRequests};
    const bool ready = Player::WithCurrent([](void* player, void* context) {
        auto& frame = *static_cast<ItemFrame*>(context);
        frame.player = player;
        for (const auto& request : frame.requests) {
            if (request.placeInWorld) {
                if (!LegacyWorldItems::Queue(player, request.id))
                    LegacyWorldItems::lastSpawn.store(-1);
            } else {
                frame.menu.inventoryResult_.store(LegacyInventory::Queue(frame.menu.inventory_, player, request.id) ? 1 : -1);
            }
        }
    }, &frame);
    inMission_.store(ready);
    LegacyGuardVisibility::Update(ready);
    const bool menuOpen = Overlay::IsOpen();
    const bool editingScene = menuOpen && spoonerVisible_.load();
    spooner_.Update(delta, ready, editingScene);
    Player::Update(delta, Overlay::GameInputAvailable(), spooner_.CapturesMovement());
    const bool scan = scanRequested_.exchange(false);
    std::optional<ActorRow> request;
    std::optional<ActorRow> model;
    std::optional<ActorRow> target;
    std::optional<NpcRequest> npcRequest;
    {
        std::lock_guard lock(actorsMutex_);
        request.swap(wake_);
        model.swap(model_);
        target.swap(target_);
        if (npcRequest_ && (npcRequest_->action != NpcAction::Move || editingScene || !menuOpen || !ready))
            npcRequest.swap(npcRequest_);
    }
    if (!Globals::ActorManager || !Globals::NextActorId) {
        if (target)
            targetResult_.store(LegacyTargets::Result::ActorUnavailable);
        if (npcRequest)
            npcResult_.store(LegacyNpcActions::Result::Unavailable);
        return;
    }
    auto& active = Globals::ActorManager->m_aActiveActors;
    const unsigned count = (std::min)(static_cast<unsigned>(*Globals::NextActorId),
        static_cast<unsigned>(sizeof(active) / sizeof(active[0])));
    UpdateBodyguards(count, frame.player);
    if (!scan && !request && !model && !target && !npcRequest)
        return;

    if (npcRequest) {
        using Result = LegacyNpcActions::Result;
        const auto& row = npcRequest->actor;
        auto result = Result::Unavailable;
        if (ready && row.index < count) {
            const auto& current = active[row.index];
            if (current.m_pInterfaceRef == row.actor && current.m_ref.m_pEntity == row.entity
                && !row.actor->IsDead() && !row.actor->m_bBodyHidden
                && !row.actor->m_bIsBeingDragged && !row.actor->m_bIsBeingDumped) {
                switch (npcRequest->action) {
                case NpcAction::Move:
                    if (editingScene && spooner_.SelectNpc(row.entity, row.actor, row.index))
                        result = Result::Selected;
                    break;
                case NpcAction::DropWeapon:
                    if (!row.actor->IsPacified())
                        result = LegacyNpcActions::DropWeapon(npcActions_, row.actor);
                    break;
                case NpcAction::GiveWeapon:
                case NpcAction::AssignBodyguard:
                case NpcAction::AttackArmed:
                case NpcAction::AttackUnarmed:
                case NpcAction::SpawnBodyguard:
                    result = ApplyCombatRequest(*npcRequest, frame.player);
                    break;
                }
            }
        }
        if (result == Result::Pending) {
            std::lock_guard lock(actorsMutex_);
            npcRequest_ = *npcRequest;
        }
        npcResult_.store(result);
    }
    if (target) {
        auto result = LegacyTargets::Result::ActorUnavailable;
        if (!ready) {
            result = LegacyTargets::Result::ContractUnavailable;
        } else if (target->index < count) {
            const auto& current = active[target->index];
            if (current.m_pInterfaceRef == target->actor && current.m_ref.m_pEntity == target->entity
                && !target->actor->IsDead())
                result = LegacyTargets::Add(targets_, {current.m_ref.m_pEntity, target->actor});
        }
        targetResult_.store(result);
        if (result == LegacyTargets::Result::Added)
            WriteLog("Actor registered as native contract target");
        if (result == LegacyTargets::Result::ObjectiveRejected)
            WriteLog("Native objective was not confirmed in the target list");
    }
    if (!scan && !request && !model)
        return;
    if (model) {
        modelResult_.store(-1);
        if (model->index < count) {
            const auto& current = active[model->index];
            if (current.m_pInterfaceRef == model->actor && current.m_ref.m_pEntity == model->entity) {
                struct ModelFrame {
                    LegacyMenu& menu;
                    ZActor* actor;
                } frame{*this, model->actor};
                Player::WithCurrent([](void* player, void* context) {
                    const auto& frame = *static_cast<ModelFrame*>(context);
                    frame.menu.modelResult_.store(LegacyDisguise::ChangePlayerModel(player, frame.actor) ? 1 : -1);
                }, &frame);
            }
        }
    }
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
    bool spoonerVisible = false;
    ImGuizmo::BeginFrame();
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

                ImGui::BeginDisabled(!visibilityAvailable_ || !inMission_.load());
                bool invisible = LegacyGuardVisibility::requested.load();
                if (ImGui::Checkbox("L'IA ignora 47", &invisible))
                    LegacyGuardVisibility::requested.store(invisible);
                ImGui::EndDisabled();

                ImGui::BeginDisabled(!disguiseHooks_);
                bool exactDisguise = LegacyDisguise::enabled.load();
                if (ImGui::Checkbox("Travestiti con l'aspetto esatto dell'NPC", &exactDisguise))
                    LegacyDisguise::enabled.store(exactDisguise);
                ImGui::EndDisabled();

                bool noPause = noPause_.load();
                if (ImGui::Checkbox("Continua quando il gioco perde il focus", &noPause))
                    noPause_.store(noPause);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("NPC")) {
                DrawActors();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Inventario")) {
                DrawInventory();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Spooner", nullptr,
                    openSpooner_ ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None)) {
                openSpooner_ = false;
                spoonerVisible = true;
                if (!spoonerAvailable_.load())
                    ImGui::TextDisabled("Editor non disponibile per questa build del gioco.");
                if (const auto npc = spooner_.Draw()) {
                    ImGui::Separator();
                    ImGui::TextUnformatted(npc->name[0] ? npc->name : "NPC selezionato");
                    std::lock_guard lock(actorsMutex_);
                    const ActorRow actor{npc->index, static_cast<ZActor*>(npc->actor),
                        static_cast<ZEntityType**>(npc->entity), false, {}};
                    DrawNpcActions(&actor, false);
                }
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }
    ImGui::End();
    spoonerVisible_.store(spoonerVisible);
}

NpcResult LegacyMenu::ApplyCombatRequest(NpcRequest& request, void* player) {
    const auto now = GameClock::now();
    if (now >= request.deadline)
        return NpcResult::TimedOut;

    auto* actor = request.actor.actor;
    const auto target = combat_.PlayerEntity(player);
    if (!target)
        return NpcResult::Unavailable;

    const auto enlisted = std::find_if(bodyguards_.begin(), bodyguards_.end(), [&](const Bodyguard& guard) {
        return guard.actor == actor && guard.entity.entity == request.actor.entity;
    });
    const bool switchingRole = request.action == NpcAction::AssignBodyguard
        || request.action == NpcAction::AttackArmed || request.action == NpcAction::AttackUnarmed;
    if (actor->IsPacified()) {
        if (!switchingRole)
            return NpcResult::Unavailable;
        if (!request.waking) {
            Functions::ZActor_ReviveActor->Call(actor);
            request.waking = true;
        }
        return NpcResult::Pending;
    }
    if (request.action == NpcAction::GiveWeapon) {
        if (combat_.HasWeapon(actor))
            return NpcResult::AlreadyArmed;
        return combat_.Arm(actor) ? NpcResult::WeaponRequested : NpcResult::Rejected;
    }
    if (request.action == NpcAction::AssignBodyguard) {
        if (enlisted != bodyguards_.end())
            return NpcResult::AlreadyBodyguard;
        const int previousRole = combat_.Role(actor);
        if (!request.reset) {
            if (!combat_.ResetActor(actor, target))
                return NpcResult::Rejected;
            if (combat_.HasWeapon(actor)) {
                const auto result = LegacyNpcActions::DropWeapon(npcActions_, actor);
                if (result != NpcResult::WeaponDropped)
                    return result;
            }
            request.reset = true;
            return NpcResult::Pending;
        }
        if (!combat_.Follow(actor, target))
            return NpcResult::Rejected;
        bodyguards_.push_back({{request.actor.entity, actor}, actor, nullptr, now, true,
            false, now + std::chrono::seconds(2), previousRole});
        bodyguardCount_.store(static_cast<unsigned>(bodyguards_.size()));
        WriteLog("Existing actor assigned the native escort goal");
        return NpcResult::BodyguardAssigned;
    }

    if (request.action == NpcAction::SpawnBodyguard) {
        if (std::count_if(bodyguards_.begin(), bodyguards_.end(),
                [](const Bodyguard& guard) { return guard.equipOnSpawn; }) >= MaxBodyguards)
            return NpcResult::BodyguardLimit;
        const auto spawn = combat_.Spawn(actor, player, static_cast<unsigned>(bodyguards_.size()));
        switch (spawn.state) {
        case LegacyCombat::SpawnResult::State::Loading:
            return NpcResult::Pending;
        case LegacyCombat::SpawnResult::State::Failed:
            return NpcResult::Rejected;
        case LegacyCombat::SpawnResult::State::Ready:
            bodyguards_.push_back({spawn.guard, static_cast<ZActor*>(spawn.guard.component),
                nullptr, now + std::chrono::seconds(3), false, true});
            bodyguardCount_.store(static_cast<unsigned>(bodyguards_.size()));
            scanRequested_.store(true);
            WriteLog("NPC spawned for bodyguard role");
            return NpcResult::BodyguardSpawned;
        }
    }

    if (LegacyGuardVisibility::requested.load())
        return NpcResult::Rejected;
    if (!request.reset) {
        if (!combat_.IsGuard(actor)) {
            const auto& active = Globals::ActorManager->m_aActiveActors;
            const auto count = (std::min)(static_cast<unsigned>(*Globals::NextActorId),
                static_cast<unsigned>(std::size(active)));
            const auto* guard = std::find_if(active, active + count, [this](const auto& entry) {
                return entry.m_pInterfaceRef && !entry.m_pInterfaceRef->IsDead()
                    && combat_.IsGuard(entry.m_pInterfaceRef);
            });
            if (guard == active + count || !combat_.CopyGuardOutfit(actor, guard->m_pInterfaceRef))
                return NpcResult::GuardUnavailable;
        }
        if (!combat_.ResetActor(actor, target))
            return NpcResult::Rejected;
        if (enlisted != bodyguards_.end()) {
            combat_.StopFollow(actor, target, enlisted->previousRole);
            bodyguards_.erase(enlisted);
            bodyguardCount_.store(static_cast<unsigned>(bodyguards_.size()));
        }
        if (combat_.HasWeapon(actor)) {
            const auto result = LegacyNpcActions::DropWeapon(npcActions_, actor);
            if (result != NpcResult::WeaponDropped)
                return result;
        }
        request.reset = true;
        return NpcResult::Pending;
    }
    if (request.action == NpcAction::AttackArmed) {
        if (!combat_.HasWeapon(actor)) {
            if (!request.weaponRequested)
                request.weaponRequested = combat_.Arm(actor);
            return request.weaponRequested ? NpcResult::Pending : NpcResult::NoWeapon;
        }
    } else if (combat_.HasWeapon(actor)) {
        const auto result = LegacyNpcActions::DropWeapon(npcActions_, actor);
        if (result != NpcResult::WeaponDropped)
            return result;
    }

    if (!combat_.Attack(actor, target, true))
        return NpcResult::Rejected;
    WriteLog("Native kill goal issued against Agent 47");
    return NpcResult::CombatOrdered;
}

void LegacyMenu::UpdateBodyguards(unsigned actorCount, void* player) {
    const auto now = GameClock::now();
    if (bodyguards_.empty() || now < nextBodyguardUpdate_)
        return;
    nextBodyguardUpdate_ = now + std::chrono::milliseconds(125);
    const auto playerEntity = combat_.PlayerEntity(player);
    if (!playerEntity)
        return;

    const auto& active = Globals::ActorManager->m_aActiveActors;
    const auto* begin = &active[0];
    const auto* end = begin + actorCount;
    const auto isBodyguard = [this](const ZActor* actor) {
        return std::any_of(bodyguards_.begin(), bodyguards_.end(), [actor](const Bodyguard& guard) { return guard.actor == actor; });
    };
    void* threat = nullptr;
    if (const auto shooter = combat_.RecentShooter(player)) {
        const auto* entry = std::find_if(begin, end, [shooter](const auto& actor) {
            return actor.m_ref.m_pEntity == shooter && actor.m_pInterfaceRef;
        });
        if (entry != end && !isBodyguard(entry->m_pInterfaceRef)
            && !entry->m_pInterfaceRef->IsDead() && !entry->m_pInterfaceRef->IsPacified())
            threat = shooter;
    }

    std::erase_if(bodyguards_, [&](Bodyguard& guard) {
        const auto* entry = std::find_if(begin, end, [&](const auto& actor) {
            return actor.m_pInterfaceRef == guard.actor && actor.m_ref.m_pEntity == guard.entity.entity;
        });
        if (entry == end)
            return now >= guard.readyBy;
        if (guard.actor->IsDead())
            return true;
        if (guard.actor->IsPacified())
            return false;
        if (!guard.following) {
            if (guard.equipOnSpawn)
                guard.previousRole = combat_.Role(guard.actor);
            guard.following = combat_.Follow(guard.actor, playerEntity);
            if (guard.following) {
                if (guard.equipOnSpawn && !combat_.HasWeapon(guard.actor))
                    combat_.Arm(guard.actor);
                guard.refreshFollowAt = now + std::chrono::seconds(2);
                WriteLog("Native escort goal issued to bodyguard");
            }
        }
        auto* assignedThreat = combat_.HasWeapon(guard.actor) ? threat : nullptr;
        if (guard.opponent == assignedThreat || !guard.following) {
            if (guard.following && !assignedThreat && now >= guard.refreshFollowAt) {
                guard.following = combat_.Follow(guard.actor, playerEntity);
                guard.refreshFollowAt = now + std::chrono::seconds(2);
            }
            return false;
        }
        if (guard.opponent && std::any_of(begin, end, [&](const auto& actor) {
                return actor.m_ref.m_pEntity == guard.opponent && actor.m_pInterfaceRef;
            }))
            combat_.StopAttack(guard.actor, guard.opponent);
        guard.opponent = nullptr;
        if (assignedThreat && combat_.Attack(guard.actor, assignedThreat))
            guard.opponent = assignedThreat;
        else
            guard.following = combat_.Follow(guard.actor, playerEntity);
        return false;
    });
    bodyguardCount_.store(static_cast<unsigned>(bodyguards_.size()));
}

void LegacyMenu::DrawNpcActions(const ActorRow* actor, bool showSpawn) {
    const bool canEdit = actor && inMission_.load() && npcResult_.load() != NpcResult::Pending;
    const auto requestAction = [this, actor](NpcAction action) {
        if (!actor)
            return;
        npcRequest_ = NpcRequest{*actor, action, GameClock::now() + std::chrono::seconds(8)};
        npcResult_.store(NpcResult::Pending);
    };
    ImGui::BeginDisabled(!canEdit || !combatAvailable_.load());
    if (ImGui::Button("Dai pistola (Bartoli 75R)"))
        requestAction(NpcAction::GiveWeapon);
    ImGui::SameLine();
    if (ImGui::Button("Rendi bodyguard"))
        requestAction(NpcAction::AssignBodyguard);
    ImGui::EndDisabled();
    ImGui::BeginDisabled(!canEdit || !npcActions_.drop);
    if (ImGui::Button("Fai cadere arma principale"))
        requestAction(NpcAction::DropWeapon);
    ImGui::EndDisabled();
    ImGui::BeginDisabled(!canEdit || !combatAvailable_.load() || LegacyGuardVisibility::requested.load());
    if (ImGui::Button("Attacca 47 (armato)"))
        requestAction(NpcAction::AttackArmed);
    ImGui::SameLine();
    if (ImGui::Button("Attacca 47 (disarmato)"))
        requestAction(NpcAction::AttackUnarmed);
    ImGui::EndDisabled();
    if (LegacyGuardVisibility::requested.load())
        ImGui::TextDisabled("Disattiva 'L'IA ignora 47' per usare i comandi di combattimento.");

    if (showSpawn) {
        ImGui::BeginDisabled(!canEdit || !spawnBodyguardAvailable_.load());
        if (ImGui::Button("Genera bodyguard"))
            requestAction(NpcAction::SpawnBodyguard);
        ImGui::EndDisabled();
    }
    ImGui::Text("Bodyguard attivi: %u", bodyguardCount_.load());
    if (combatAvailable_.load() && !shotTrackingAvailable_.load())
        ImGui::TextDisabled("Rilevamento dei colpi a 47 non disponibile.");

    switch (npcResult_.load()) {
    case NpcResult::Idle:
    case NpcResult::Selected: break;
    case NpcResult::Pending: ImGui::TextDisabled("Azione in corso."); break;
    case NpcResult::Unavailable: ImGui::TextDisabled("NPC non disponibile per questa azione."); break;
    case NpcResult::WeaponDropped: ImGui::TextUnformatted("Arma principale lasciata a terra."); break;
    case NpcResult::NoWeapon: ImGui::TextDisabled("Questo NPC non ha un'arma principale."); break;
    case NpcResult::Rejected: ImGui::TextDisabled("Il gioco ha rifiutato l'azione."); break;
    case NpcResult::CombatOrdered: ImGui::TextUnformatted("Ordine di attacco inviato."); break;
    case NpcResult::BodyguardSpawned: ImGui::TextUnformatted("Bodyguard generato."); break;
    case NpcResult::BodyguardLimit: ImGui::TextDisabled("Numero massimo di bodyguard raggiunto."); break;
    case NpcResult::WeaponRequested: ImGui::TextUnformatted("Pistola richiesta al gioco."); break;
    case NpcResult::AlreadyArmed: ImGui::TextDisabled("L'NPC ha gia un'arma principale."); break;
    case NpcResult::BodyguardAssigned: ImGui::TextUnformatted("NPC aggiunto alla scorta."); break;
    case NpcResult::AlreadyBodyguard: ImGui::TextDisabled("L'NPC e gia nella scorta."); break;
    case NpcResult::GuardUnavailable: ImGui::TextDisabled("Nessuna divisa di guardia disponibile in missione."); break;
    case NpcResult::TimedOut: ImGui::TextDisabled("L’NPC o la sua arma non erano pronti in tempo."); break;
    }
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

    ImGui::SameLine();
    const bool canChange = disguiseHooks_ && inMission_.load() && selected_ >= 0
        && static_cast<size_t>(selected_) < actors_.size();
    ImGui::BeginDisabled(!canChange);
    if (ImGui::Button("Usa modello NPC") && canChange)
        model_ = actors_[static_cast<size_t>(selected_)];
    ImGui::EndDisabled();
    if (modelResult_.load() < 0)
        ImGui::TextDisabled("Modello non disponibile per questo NPC.");

    const bool canEdit = inMission_.load() && selected_ >= 0
        && static_cast<std::size_t>(selected_) < actors_.size() && npcResult_.load() != NpcResult::Pending;
    ImGui::BeginDisabled(!canEdit || !spoonerAvailable_.load());
    if (ImGui::Button("Apri NPC in Spooner")) {
        npcRequest_ = NpcRequest{actors_[static_cast<std::size_t>(selected_)], NpcAction::Move};
        npcResult_.store(NpcResult::Pending);
        openSpooner_ = true;
    }
    ImGui::EndDisabled();
    const auto* actor = selected_ >= 0 && static_cast<std::size_t>(selected_) < actors_.size()
        ? &actors_[static_cast<std::size_t>(selected_)] : nullptr;
    DrawNpcActions(actor, true);

    const auto targetStatus = targetResult_.load();
    const bool canMark = targets_.manager && inMission_.load() && selected_ >= 0
        && static_cast<std::size_t>(selected_) < actors_.size()
        && targetStatus != LegacyTargets::Result::Pending;
    ImGui::BeginDisabled(!canMark);
    if (ImGui::Button("Rendi bersaglio") && canMark) {
        target_ = actors_[static_cast<std::size_t>(selected_)];
        targetResult_.store(LegacyTargets::Result::Pending);
    }
    ImGui::EndDisabled();
    using TargetResult = LegacyTargets::Result;
    switch (targetResult_.load()) {
    case TargetResult::Idle: break;
    case TargetResult::Pending: ImGui::TextDisabled("Registrazione in corso."); break;
    case TargetResult::Added: ImGui::TextUnformatted("Bersaglio aggiunto agli obiettivi."); break;
    case TargetResult::AlreadyTarget: ImGui::TextDisabled("NPC gia presente tra i bersagli."); break;
    case TargetResult::ActorUnavailable: ImGui::TextDisabled("NPC morto o non disponibile."); break;
    case TargetResult::NoRepositoryId: ImGui::TextDisabled("L'NPC non ha un ID per gli obiettivi."); break;
    case TargetResult::ContractUnavailable: ImGui::TextDisabled("Contratto in corso non disponibile."); break;
    case TargetResult::ObjectiveRejected: ImGui::TextDisabled("Il gioco non ha confermato il bersaglio."); break;
    }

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

void LegacyMenu::DrawInventory() {
    if (!catalogStarted_) {
        catalogStarted_ = true;
        try {
            catalogLoad_ = std::async(std::launch::async, &LoadInstalledCatalog);
        } catch (const std::exception& error) {
            catalogError_ = error.what();
        }
    }
    if (catalogLoad_.valid()) {
        if (catalogLoad_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            ImGui::TextUnformatted("Caricamento del catalogo oggetti...");
            return;
        }
        try {
            catalog_ = catalogLoad_.get();
        } catch (const std::exception& error) {
            catalogError_ = error.what();
        }
    }
    if (!catalogError_.empty()) {
        ImGui::TextWrapped("%s", catalogError_.c_str());
        return;
    }

    itemFilter_.Draw("Cerca nome, tipo o ID", 265.f);
    const bool selected = itemSelected_ >= 0 && static_cast<std::size_t>(itemSelected_) < catalog_.size();
    const auto request = [&](bool placeInWorld) {
        std::lock_guard lock(inventoryMutex_);
        if (itemRequests_.size() < 16)
            itemRequests_.push_back({catalog_[itemSelected_].guid, placeInWorld});
    };
    ImGui::BeginDisabled(!selected || !inMission_.load() || !inventory_.request);
    if (ImGui::Button("Aggiungi all'inventario"))
        request(false);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!selected || !inMission_.load() || !LegacyWorldItems::binding.request);
    if (ImGui::Button("Genera a terra"))
        request(true);
    ImGui::EndDisabled();
    const int inventoryResult = inventoryResult_.load();
    if (inventoryResult != 0)
        ImGui::TextDisabled(inventoryResult == 1 ? "Richiesta inventario accettata." : "Richiesta inventario rifiutata.");
    const int spawnResult = LegacyWorldItems::lastSpawn.load();
    if (spawnResult != 0)
        ImGui::TextDisabled(spawnResult < 0 ? "Oggetto a terra non disponibile."
            : spawnResult == 1 ? "Creazione oggetto in corso." : "Oggetto posizionato.");

    if (ImGui::BeginChild("Items", ImVec2(0, 0), ImGuiChildFlags_Borders)) {
        for (int i = 0; i < static_cast<int>(catalog_.size()); ++i) {
            const auto& item = catalog_[i];
            if (itemFilter_.IsActive()) {
                const auto searchable = item.title + ' ' + item.type + ' ' + item.id;
                if (!itemFilter_.PassFilter(searchable.c_str()))
                    continue;
            }
            ImGui::PushID(i);
            if (ImGui::Selectable(item.title.c_str(), itemSelected_ == i))
                itemSelected_ = i;
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s\n%s", item.type.c_str(), item.id.c_str());
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
}

DEFINE_ZHM_PLUGIN(LegacyMenu)
DECLARE_ZHM_PLUGIN(LegacyMenu)
