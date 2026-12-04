// SPDX-License-Identifier: GPL-3.0-only
#include "Spooner.h"

#include <Windows.h>
#include <imgui.h>
#include <ImGuizmo.h>
#include "hitman-outfit-bindings.hpp"
#include "Globals.h"
#include "ZActor.h"

#include <array>
#include <initializer_list>
#include <iterator>

namespace Spooner {
namespace {
using LegacyOutfits::Read;
using CameraLookup = Ref* (*)(void*, Ref*);
using WorldRead = Matrix* (*)(void*, Matrix*);
using WorldWrite = void (*)(void*, const Matrix*);
using CreateCamera = void (*)(void*);
using Query = void* (*)(void* const*, const void*);
using SourceGetter = void** (*)(void*);
using SourceSetter = void (*)(void*, void**);
using Projection = const void* (*)(void*);
using RayCast = bool (*)(void*, const void*, void*);
using EngineCleanup = void (*)(void*);
using RayFilter = unsigned (*)(void*, int);

constexpr std::uintptr_t Application = 0x210a1d8;
constexpr std::uintptr_t ApplicationVtable = 0x17b2aa0;
constexpr std::uintptr_t CameraManager = 0x36d61e0;
constexpr std::uintptr_t CameraManagerVtable = 0x1a097a8;
constexpr std::uintptr_t ActiveDestination = 0xedede0;
constexpr std::uintptr_t CurrentCamera = 0x2a3850;
constexpr std::uintptr_t DestinationVtable = 0x1a09a28;
constexpr std::uintptr_t DestinationType = 0x210a410;
constexpr std::uintptr_t CreateFreeCamera = 0x9aa50;
constexpr std::uintptr_t GetWorld = 0xbf6810;
constexpr std::uintptr_t SetWorld = 0xc0c6d0;
constexpr std::uintptr_t EditorTransformThunk = 0xc0c7d0;
constexpr std::uintptr_t EntityQuery = 0xc052d0;
constexpr std::uintptr_t SpatialType = 0x210a368;
constexpr std::uintptr_t CollisionManager = 0x2af3930;
constexpr std::uintptr_t CollisionVtable = 0x19c7878;
constexpr std::uintptr_t ClosestHit = 0xd92490;
constexpr std::uintptr_t RayOutputInit = 0xeb860;
constexpr std::uintptr_t FreeBoneArray = 0x9a690;
constexpr std::uintptr_t FreeResource = 0xfb1680;
constexpr std::uintptr_t ReleasePhysicsRef = 0xd0ab90;
constexpr std::size_t SpatialSetWorldSlot = 31;
constexpr std::size_t ApplicationCommonOffset = 0xb8;
constexpr std::size_t FreeCameraOffset = 0x58;
constexpr std::size_t CameraInterfaceOffset = 0xd0;

template<class Fn>
Fn Function(std::uint8_t* image, std::uintptr_t rva) {
    return reinterpret_cast<Fn>(image + rva);
}

bool Readable(const void* ptr, std::size_t bytes) {
    MEMORY_BASIC_INFORMATION memory{};
    if (!ptr || !VirtualQuery(ptr, &memory, sizeof(memory)) || memory.State != MEM_COMMIT
        || (memory.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
        return false;
    const auto offset = reinterpret_cast<std::uintptr_t>(ptr) - reinterpret_cast<std::uintptr_t>(memory.BaseAddress);
    return bytes <= memory.RegionSize - offset;
}

bool HasVtable(const void* ptr, const void* expected) {
    return Readable(ptr, sizeof(void*)) && Read<const void*>(ptr, 0) == expected;
}

bool Editable(void* spatial, const std::uint8_t* image) {
    if (!Readable(spatial, 0xa0))
        return false;
    const auto table = Read<const void*>(spatial, 0);
    return Readable(table, (SpatialSetWorldSlot + 1) * sizeof(void*))
        && Read<const void*>(table, SpatialSetWorldSlot * sizeof(void*)) == image + EditorTransformThunk;
}

bool ValidProjection(const Matrix& projection) {
    return std::isfinite(projection.row[0][0]) && std::isfinite(projection.row[1][1])
        && std::abs(projection.row[0][0]) > 0.001f && std::abs(projection.row[1][1]) > 0.001f;
}

struct alignas(16) RayInput {
    float from[4];
    float to[4];
    unsigned filter;
    std::uint32_t collidables;
    std::uint32_t detail;
    std::uint8_t reserved[0x34];
};
static_assert(sizeof(RayInput) == 0x60);

float Key(ImGuiKey positive, ImGuiKey negative) {
    return static_cast<float>(ImGui::IsKeyDown(positive)) - static_cast<float>(ImGui::IsKeyDown(negative));
}

void DrawSelectionFrame(const Matrix& camera, const Matrix& projection, Vec3 point,
                        bool npc, const ImGuiViewport& viewport) {
    const auto screen = [&](Vec3 world) -> std::optional<ImVec2> {
        const auto normalized = Project(camera, projection, world);
        if (!normalized)
            return std::nullopt;
        return ImVec2{viewport.Pos.x + (normalized->x + 1.f) * viewport.Size.x * 0.5f,
            viewport.Pos.y + (1.f - normalized->y) * viewport.Size.y * 0.5f};
    };
    const auto center = screen(point);
    if (!center)
        return;

    ImVec2 low{center->x - 11.f, center->y - 11.f};
    ImVec2 high{center->x + 11.f, center->y + 11.f};
    const auto right = camera.Axis(0) * (npc ? 0.36f : 0.48f);
    const auto top = point + Vec3{0.f, 0.f, npc ? 1.8f : 0.48f};
    for (const auto edge : {point + right, point + right * -1.f, top + right, top + right * -1.f}) {
        if (const auto pixel = screen(edge)) {
            low.x = (std::min)(low.x, pixel->x);
            low.y = (std::min)(low.y, pixel->y);
            high.x = (std::max)(high.x, pixel->x);
            high.y = (std::max)(high.y, pixel->y);
        }
    }

    auto* draw = ImGui::GetForegroundDrawList();
    const auto color = npc ? IM_COL32(105, 240, 158, 255) : IM_COL32(108, 198, 255, 255);
    draw->AddRect(low, high, IM_COL32(0, 0, 0, 220), 2.f, 0, 4.f);
    draw->AddRect(low, high, color, 2.f, 0, 2.f);
}

}

bool Editor::Bind(std::uint8_t* image, std::size_t size) {
    if (!image || size <= CameraManager + 0xb0)
        return false;
    const auto matches = [image](std::size_t rva, std::initializer_list<std::uint8_t> bytes) {
        return std::memcmp(image + rva, bytes.begin(), bytes.size()) == 0;
    };
    if (!matches(CreateFreeCamera, {0x48, 0x89, 0x5c, 0x24, 0x20, 0x55, 0x56, 0x57, 0x48, 0x8d, 0x6c, 0x24, 0xb9})
        || !matches(ActiveDestination, {0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57})
        || !matches(CurrentCamera, {0x40, 0x53, 0x48, 0x83, 0xec, 0x30, 0x48, 0x8b, 0xda})
        || !matches(GetWorld, {0x48, 0x89, 0x5c, 0x24, 0x08, 0x57, 0x48, 0x83, 0xec, 0x20, 0xf7, 0x41, 0x6c})
        || !matches(EditorTransformThunk, {0xe9, 0xfb, 0xfe, 0xff, 0xff})
        || !matches(ClosestHit, {0x40, 0x55, 0x56, 0x57, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8d, 0xac, 0x24}))
        return false;
    image_ = image;
    return true;
}

bool Editor::StartCamera() {
    auto* app = Read<std::uint8_t*>(image_ + Application, 0);
    if (!HasVtable(app, image_ + ApplicationVtable)
        || !HasVtable(image_ + CameraManager, image_ + CameraManagerVtable))
        return false;
    auto* common = app + ApplicationCommonOffset;
    Ref destination{};
    Function<CameraLookup>(image_, ActiveDestination)(image_ + CameraManager, &destination);
    if (!HasVtable(destination.spatial, image_ + DestinationVtable))
        return false;

    Ref current{};
    Function<CameraLookup>(image_, CurrentCamera)(image_ + CameraManager, &current);
    if (!Editable(current.spatial, image_))
        return false;
    Function<WorldRead>(image_, GetWorld)(current.spatial, &camera_);
    if (!camera_.Valid())
        return false;
    auto freeCamera = Read<Ref>(common, FreeCameraOffset);
    if (!freeCamera.spatial) {
        Function<CreateCamera>(image_, CreateFreeCamera)(common);
        freeCamera = Read<Ref>(common, FreeCameraOffset);
    }
    if (!freeCamera.entity || !Editable(freeCamera.spatial, image_))
        return false;
    auto* cameraInterface = static_cast<std::uint8_t*>(freeCamera.spatial) + CameraInterfaceOffset;
    if (!Readable(cameraInterface, sizeof(void*)))
        return false;
    const auto cameraTable = Read<const void*>(cameraInterface, 0);
    if (!Readable(cameraTable, 0xa0) || Read<const void*>(cameraTable, 0x98) != image_ + 0xf74d30)
        return false;
    const auto table = Read<const void*>(destination.spatial, 0);
    const auto getSource = Read<SourceGetter>(table, 0x28);
    const auto setSource = Read<SourceSetter>(table, 0x48);
    auto* original = *getSource(destination.spatial);
    if (!original || original == freeCamera.entity)
        return false;

    Function<WorldWrite>(image_, SetWorld)(freeCamera.spatial, &camera_);
    auto* source = freeCamera.entity;
    setSource(destination.spatial, &source);
    if (*getSource(destination.spatial) != freeCamera.entity)
        return false;

    destination_ = destination;
    freeCamera_ = freeCamera.spatial;
    originalSource_ = original;
    cameraSource_ = freeCamera.entity;
    return true;
}

void Editor::StopCamera() {
    if (freeCamera_ && Readable(destination_.entity, sizeof(void*))) {
        auto* destination = Function<Query>(image_, EntityQuery)(&destination_.entity, image_ + DestinationType);
        if (destination == destination_.spatial && HasVtable(destination, image_ + DestinationVtable)) {
            const auto table = Read<const void*>(destination, 0);
            if (*Read<SourceGetter>(table, 0x28)(destination) == cameraSource_
                && Readable(originalSource_, sizeof(void*))) {
                auto* source = originalSource_;
                Read<SourceSetter>(table, 0x48)(destination, &source);
            }
        }
    }
    destination_ = {};
    selection_ = {};
    selectedNpc_.reset();
    freeCamera_ = nullptr;
    cameraSource_ = nullptr;
    originalSource_ = nullptr;
    undoAvailable_ = false;
}

void Editor::Reset() {
    std::lock_guard lock(mutex_);
    StopCamera();
    input_ = {};
    snapshot_ = {};
}

bool Editor::CapturesMovement() {
    std::lock_guard lock(mutex_);
    return freeCamera_ && input_.enabled;
}

void* Editor::ResolveSelection() const {
    if (!Readable(selection_.entity, sizeof(void*)))
        return nullptr;
    if (selectedNpc_) {
        if (!Globals::ActorManager || !Globals::NextActorId)
            return nullptr;
        const auto& actors = Globals::ActorManager->m_aActiveActors;
        if (selectedNpc_->index >= (std::min)(static_cast<unsigned>(*Globals::NextActorId),
                static_cast<unsigned>(std::size(actors))))
            return nullptr;
        const auto& current = actors[selectedNpc_->index];
        if (current.m_ref.m_pEntity != selectedNpc_->entity || current.m_pInterfaceRef != selectedNpc_->actor)
            return nullptr;
    }
    auto* spatial = Function<Query>(image_, EntityQuery)(&selection_.entity, image_ + SpatialType);
    if (spatial != selection_.spatial)
        return nullptr;
    return selectedNpc_ ? (Readable(spatial, 0xa0) ? spatial : nullptr)
        : (Editable(spatial, image_) ? spatial : nullptr);
}

bool Editor::SetSelection(Ref selection, std::optional<NpcSelection> npc) {
    if (!Readable(selection.spatial, 0xa0) || (!npc && !Editable(selection.spatial, image_)))
        return false;
    Matrix original{};
    Function<WorldRead>(image_, GetWorld)(selection.spatial, &original);
    if (!original.Valid())
        return false;
    selection_ = selection;
    selectedNpc_ = npc;
    originalObject_ = original;
    undoAvailable_ = Editable(selection.spatial, image_);
    input_.pick.reset();
    input_.transform.reset();
    input_.undo = false;
    input_.deselect = false;
    input_.enabled = true;
    snapshot_.status = Status::Selected;
    return true;
}

bool Editor::SelectNpc(void* entity, void* actor, unsigned index) {
    std::lock_guard lock(mutex_);
    if (!image_ || !Readable(entity, sizeof(void*))
        || !HasVtable(actor, image_ + LegacyOutfits::ActorVtableRva))
        return false;
    const auto* name = static_cast<ZActor*>(actor)->m_sActorName.c_str();
    NpcSelection npc{entity, actor, index};
    if (name)
        strncpy_s(npc.name, name, _TRUNCATE);
    auto* spatial = Function<Query>(image_, EntityQuery)(&entity, image_ + SpatialType);
    return SetSelection({entity, spatial}, npc);
}

bool Editor::Pick(const Vec3& normalized) {
    auto* collision = Read<void*>(image_ + CollisionManager, 0);
    if (!HasVtable(collision, image_ + CollisionVtable) || !ValidProjection(snapshot_.projection))
        return false;
    const auto direction = CursorRay(camera_, snapshot_.projection, normalized.x, normalized.y);
    const auto start = camera_.Axis(3);
    const auto finish = start + direction * 250.f;
    RayInput ray{{start.x, start.y, start.z, 1.f}, {finish.x, finish.y, finish.z, 1.f}};
    ray.filter = Function<RayFilter>(image_, 0x9d4e00)(image_ + 0x2aa9e20, 9);
    alignas(16) std::array<std::uint8_t, 0xa0> output{};
    Function<EngineCleanup>(image_, RayOutputInit)(output.data());
    const bool hit = Function<RayCast>(image_, ClosestHit)(collision, &ray, output.data());
    const auto candidate = Read<Ref>(output.data(), 0x40);
    const auto fraction = Read<float>(output.data(), 0x20);
    Function<EngineCleanup>(image_, FreeBoneArray)(output.data() + 0x80);
    Function<EngineCleanup>(image_, FreeResource)(output.data() + 0x50);
    Function<EngineCleanup>(image_, ReleasePhysicsRef)(output.data() + 0x38);
    Function<EngineCleanup>(image_, FreeResource)(output.data() + 0x24);
    const auto query = Function<Query>(image_, EntityQuery);
    if (Globals::ActorManager && Globals::NextActorId) {
        const auto& actors = Globals::ActorManager->m_aActiveActors;
        const auto count = (std::min)(static_cast<unsigned>(*Globals::NextActorId),
            static_cast<unsigned>(std::size(actors)));
        std::optional<NpcSelection> chosen;
        void* chosenSpatial = nullptr;
        float nearest = hit && std::isfinite(fraction) && fraction >= 0.f && fraction <= 1.f
            ? fraction * 250.f + 0.055f : 250.f;
        for (unsigned index = 0; index < count; ++index) {
            const auto& ref = actors[index];
            auto* actor = ref.m_pInterfaceRef;
            void* entity = ref.m_ref.m_pEntity;
            if (!actor || !Readable(entity, sizeof(void*)) || actor->m_bBodyHidden)
                continue;
            auto* spatial = query(&entity, image_ + SpatialType);
            if (!Readable(spatial, 0xa0))
                continue;
            Matrix transform{};
            Function<WorldRead>(image_, GetWorld)(spatial, &transform);
            if (!transform.Valid())
                continue;
            const auto nameActor = [&] {
                NpcSelection npc{entity, actor, index};
                if (const char* name = actor->m_sActorName.c_str())
                    strncpy_s(npc.name, name, _TRUNCATE);
                return npc;
            };
            if (hit && (candidate.entity == entity || candidate.spatial == spatial))
                return SetSelection({entity, spatial}, nameActor());

            const auto feet = transform.Axis(3);
            const bool prone = actor->IsDead() || actor->IsPacified();
            const auto distance = RayNpc(start, direction, feet, prone);
            if (distance && *distance < nearest) {
                nearest = *distance;
                chosen = nameActor();
                chosenSpatial = spatial;
            }
        }
        if (chosen)
            return SetSelection({chosen->entity, chosenSpatial}, chosen);
    }
    return hit && Readable(candidate.entity, sizeof(void*))
        && SetSelection({candidate.entity, query(&candidate.entity, image_ + SpatialType)}, std::nullopt);
}

void Editor::Update(float delta, bool missionReady, bool menuVisible) {
    std::lock_guard lock(mutex_);
    if (!image_ || !missionReady || !menuVisible) {
        StopCamera();
        input_ = {};
        snapshot_ = {};
        return;
    }
    if (!input_.enabled) {
        if (freeCamera_) {
            StopCamera();
            input_ = {};
            snapshot_ = {};
        }
        return;
    }
    if (!freeCamera_ && !StartCamera()) {
        snapshot_.status = Status::CameraUnavailable;
        input_.enabled = false;
        return;
    }
    Ref current{};
    Function<CameraLookup>(image_, CurrentCamera)(image_ + CameraManager, &current);
    if (current.entity != cameraSource_ || current.spatial != freeCamera_) {
        StopCamera();
        input_ = {};
        snapshot_ = {};
        return;
    }

    if (input_.yaw != 0 || input_.pitch != 0 || Dot(input_.movement, input_.movement) != 0) {
        const float dt = std::isfinite(delta) ? std::clamp(delta, 0.f, 0.05f) : 0.f;
        Fly(camera_, input_.yaw, input_.pitch, input_.movement, dt * (input_.fast ? 20.f : 5.f));
        if (camera_.Valid())
            Function<WorldWrite>(image_, SetWorld)(freeCamera_, &camera_);
    }
    input_.yaw = 0;
    input_.pitch = 0;

    snapshot_.active = true;
    snapshot_.camera = camera_;
    auto* cameraInterface = static_cast<std::uint8_t*>(freeCamera_) + CameraInterfaceOffset;
    const auto table = Read<const void*>(cameraInterface, 0);
    const auto getProjection = Read<Projection>(table, 0x98);
    if (reinterpret_cast<const void*>(getProjection) != image_ + 0xf74d30) {
        snapshot_.status = Status::CameraUnavailable;
        input_.enabled = false;
        return;
    }
    std::memcpy(&snapshot_.projection, getProjection(cameraInterface), sizeof(Matrix));

    if (input_.deselect) {
        selection_ = {};
        undoAvailable_ = false;
        selectedNpc_.reset();
        input_.deselect = false;
        snapshot_.status = Status::Ready;
    }
    if (input_.pick) {
        snapshot_.status = Pick(*input_.pick) ? Status::Selected : Status::NoObject;
        input_.pick.reset();
    }
    if (auto* object = ResolveSelection()) {
        snapshot_.npc = selectedNpc_;
        const auto matrix = input_.undo && undoAvailable_ ? std::optional{originalObject_} : input_.transform;
        if (matrix && matrix->Valid() && Editable(object, image_))
            Function<WorldWrite>(image_, SetWorld)(object, &*matrix);
        Function<WorldRead>(image_, GetWorld)(object, &snapshot_.object);
        snapshot_.selected = snapshot_.object.Valid();
        snapshot_.canUndo = undoAvailable_;
    } else {
        snapshot_.selected = false;
        snapshot_.canUndo = false;
        snapshot_.npc.reset();
        selection_ = {};
        selectedNpc_.reset();
    }
    input_.transform.reset();
    input_.undo = false;
}

std::optional<NpcSelection> Editor::Draw() {
    std::lock_guard lock(mutex_);
    ImGui::BeginDisabled(!image_);
    ImGui::Checkbox("Freecam", &input_.enabled);
    ImGui::EndDisabled();
    if (snapshot_.status == Status::CameraUnavailable)
        ImGui::TextDisabled("Freecam non disponibile in questa scena.");
    if (!snapshot_.active)
        return std::nullopt;
    ImGui::TextWrapped("Tieni premuto il tasto destro per guardarti attorno. WASD per muoverti, Spazio e Ctrl per salire e scendere.");
    if (ImGui::Button("Seleziona al centro"))
        input_.pick = Vec3{};
    ImGui::SameLine();
    if (ImGui::Button("Deseleziona"))
        input_.deselect = true;
    ImGui::SameLine();
    ImGui::BeginDisabled(!snapshot_.canUndo);
    if (ImGui::Button("Ripristina trasformazione"))
        input_.undo = true;
    ImGui::EndDisabled();
    if (snapshot_.status == Status::NoObject)
        ImGui::TextDisabled("Nessun oggetto modificabile nel punto scelto.");
    if (snapshot_.selected && !snapshot_.canUndo)
        ImGui::TextDisabled("Trasformazione non modificabile per questo NPC.");
    if (ImGui::RadioButton("Sposta", operation_ == Operation::Move))
        operation_ = Operation::Move;
    ImGui::SameLine();
    if (ImGui::RadioButton("Ruota", operation_ == Operation::Rotate))
        operation_ = Operation::Rotate;
    ImGui::SameLine();
    ImGui::Checkbox("Assi locali", &localAxes_);

    const ImGuiIO& io = ImGui::GetIO();
    const auto* viewport = ImGui::GetMainViewport();
    const bool outsidePanel = !ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow);
    const bool flying = outsidePanel && ImGui::IsMouseDown(ImGuiMouseButton_Right);
    input_.movement = flying ? Vec3{Key(ImGuiKey_D, ImGuiKey_A), Key(ImGuiKey_W, ImGuiKey_S),
        Key(ImGuiKey_Space, ImGuiKey_LeftCtrl)} : Vec3{};
    input_.fast = flying && io.KeyShift;
    if (flying) {
        input_.yaw -= io.MouseDelta.x * 0.0025f;
        input_.pitch -= io.MouseDelta.y * 0.0025f;
    }
    if (!ValidProjection(snapshot_.projection) || viewport->Size.x <= 0 || viewport->Size.y <= 0)
        return snapshot_.selected ? snapshot_.npc : std::nullopt;
    if (snapshot_.selected)
        DrawSelectionFrame(snapshot_.camera, snapshot_.projection, snapshot_.object.Axis(3),
            snapshot_.npc.has_value(), *viewport);
    bool overGizmo = false;
    if (snapshot_.selected && snapshot_.canUndo && !flying) {
        ImGuizmo::SetDrawlist(ImGui::GetForegroundDrawList());
        ImGuizmo::SetRect(viewport->Pos.x, viewport->Pos.y, viewport->Size.x, viewport->Size.y);
        ImGuizmo::SetID(0x5a17);
        const auto view = View(snapshot_.camera);
        auto transform = input_.transform.value_or(snapshot_.object);
        if (ImGuizmo::Manipulate(&view.row[0][0], &snapshot_.projection.row[0][0],
                operation_ == Operation::Move ? ImGuizmo::TRANSLATE : ImGuizmo::ROTATE,
                localAxes_ ? ImGuizmo::LOCAL : ImGuizmo::WORLD, &transform.row[0][0]))
            input_.transform = transform;
        overGizmo = ImGuizmo::IsOver() || ImGuizmo::IsUsing();
    }
    if (!flying && !overGizmo && outsidePanel && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        input_.pick = Vec3{2.f * (io.MousePos.x - viewport->Pos.x) / viewport->Size.x - 1.f,
            1.f - 2.f * (io.MousePos.y - viewport->Pos.y) / viewport->Size.y, 0.f};
    }
    return snapshot_.selected ? snapshot_.npc : std::nullopt;
}
}
