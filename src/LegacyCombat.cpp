// SPDX-License-Identifier: GPL-3.0-only
#include "LegacyCombat.h"

#include <chrono>
#include <initializer_list>
#include <mutex>
#include <MinHook.h>

namespace LegacyCombat {
namespace {
using LegacyOutfits::Read;
using String = LegacyInventory::EmptyString;
using Guid = LegacyInventory::Guid;
using Spooner::Matrix;

constexpr std::uintptr_t EntityQuery = 0xc052d0;
constexpr std::uintptr_t ActorType = 0x22ca878;
constexpr std::uintptr_t SpatialType = 0x210a368;
constexpr std::uintptr_t ResourceManager = 0x3e601c0;
constexpr std::uintptr_t ResourceManagerVtable = 0x1a2eb58;
constexpr std::uintptr_t ResourceFactoryVtable = 0x1995640;
constexpr std::uintptr_t SceneEntityRegistry = 0x3e60ba0;
constexpr std::uintptr_t InventoryVtable = 0x17cc4b0;
constexpr std::uintptr_t ActorInterfaceVtable = 0x17e0c78;
constexpr std::size_t ActorInterfaceOffset = 0x2d8;
constexpr std::size_t ActorSlot = 0x1174;
constexpr int NoActorSlot = 0xff;
constexpr std::size_t ActorInventory = 0x518;
constexpr std::size_t ActorActiveFlags = 0x1150;
constexpr std::size_t ActorKit = 0xfe8;
constexpr std::size_t OutfitId = 0x420;
constexpr std::size_t OutfitCharset = 0x430;
constexpr std::size_t OutfitVariation = 0x434;
constexpr unsigned LeaveUnpurged = 2;
constexpr unsigned Killer = 8;
constexpr unsigned InSight = 66;
constexpr std::uintptr_t ReceiveDamageRva = 0x211880;
constexpr std::size_t DamageReceiverPlayer = 0x218;
constexpr std::size_t DamageSource = 0x10;
constexpr std::size_t DamageProjectileFlags = 0x160;

using GetId = void** (*)(void*, void**);
using GetKnowledge = void* (*)(void*);
using Query = void* (*)(void* const*, const void*);
using FindRelation = void** (*)(void*, void**, void* const*);
using ReadGoalTarget = void** (*)(void**, void* const*);
using AddGoal = void (*)(void*, int, void* const*, const String*);
using ChangeRelation = bool (*)(void*, int, float, const String*, bool);
using ReceiveDamage = bool (*)(void*, const void*);
using Clock = std::chrono::steady_clock;

struct Shot {
    void* player = nullptr;
    void* source = nullptr;
    Clock::time_point time{};
};

std::mutex shotMutex;
Shot lastShot;
ReceiveDamage originalDamage = nullptr;
std::uint8_t* damageHook = nullptr;

bool RecordIncomingDamage(void* receiver, const void* damage) {
    if (receiver && damage && (Read<std::uint8_t>(damage, DamageProjectileFlags) & 1)) {
        auto* player = Read<void*>(receiver, DamageReceiverPlayer);
        auto* shooter = Read<void*>(damage, DamageSource);
        if (player && shooter) {
            std::lock_guard lock(shotMutex);
            lastShot = {player, shooter, Clock::now()};
        }
    }
    return originalDamage(receiver, damage);
}

template<class T>
T Address(std::uint8_t* image, std::uintptr_t rva) {
    return reinterpret_cast<T>(image + rva);
}

bool Matches(const std::uint8_t* image, std::size_t rva, std::initializer_list<std::uint8_t> bytes) {
    return std::memcmp(image + rva, bytes.begin(), bytes.size()) == 0;
}

struct ArrayView {
    const std::uint8_t* data;
    std::size_t count;
};

ArrayView View(const void* array, std::size_t stride) {
    const auto flags = Read<std::uint64_t>(array, 0x10);
    if (flags & LegacyOutfits::InlineArray) {
        const auto count = static_cast<std::size_t>(flags & 0xff);
        return count <= 16 / stride ? ArrayView{static_cast<const std::uint8_t*>(array), count} : ArrayView{};
    }
    const auto begin = Read<std::uintptr_t>(array, 0);
    const auto end = Read<std::uintptr_t>(array, 8);
    if (!begin || end < begin || (end - begin) % stride || (end - begin) / stride > 1000)
        return {};
    return {reinterpret_cast<const std::uint8_t*>(begin), (end - begin) / stride};
}
}

bool Control::Bind(std::uint8_t* image, std::size_t size) {
    if (!image || size <= SceneEntityRegistry + 0xa1
        || !Matches(image, 0x253080, {0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57})
        || !Matches(image, 0x24f500, {0x40, 0x53, 0x56, 0x57, 0x48, 0x83, 0xec, 0x60})
        || !Matches(image, 0x25bb20, {0x48, 0x8b, 0x81, 0x18, 0x02, 0x00, 0x00, 0xc3})
        || !Matches(image, 0x26cde0, {0x40, 0x55, 0x56, 0x57, 0x48, 0x83, 0xec, 0x20})
        || !Matches(image, 0x26cbb0, {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda}))
        return false;
    image_ = image;
    if (Matches(image, ReceiveDamageRva, {0x40, 0x55, 0x56, 0x41, 0x56, 0x48, 0x8b, 0xec,
            0x48, 0x81, 0xec, 0x80, 0x00, 0x00, 0x00})) {
        auto* target = image + ReceiveDamageRva;
        if (MH_CreateHook(target, reinterpret_cast<void*>(&RecordIncomingDamage),
                reinterpret_cast<void**>(&originalDamage)) == MH_OK) {
            if (MH_EnableHook(target) == MH_OK)
                damageHook = target;
            else
                MH_RemoveHook(target);
        }
    }
    spawnAvailable_ = Matches(image, 0xfdf990, {0x4c, 0x8b, 0xdc, 0x49, 0x89, 0x5b, 0x10})
        && Matches(image, 0xfbd480, {0x48, 0x89, 0x5c, 0x24, 0x10, 0x55, 0x56, 0x41, 0x56})
        && Matches(image, 0xfbc540, {0x8b, 0x01, 0x85, 0xc0, 0x78})
        && Matches(image, 0x23cb20, {0x48, 0x89, 0x5c, 0x24, 0x10, 0x48, 0x89, 0x6c, 0x24, 0x18})
        && Matches(image, 0x19e8a0, {0x48, 0x89, 0x5c, 0x24, 0x10, 0x55, 0x56, 0x57});
    return true;
}

void Control::Stop() {
    if (damageHook)
        MH_DisableHook(damageHook);
    damageHook = nullptr;
}

bool Control::CanTrackShots() const {
    return damageHook != nullptr;
}

void* Control::RecentShooter(void* player) const {
    if (!player || !damageHook)
        return nullptr;
    std::lock_guard lock(shotMutex);
    return lastShot.player == player && Clock::now() - lastShot.time < std::chrono::seconds(6)
        ? lastShot.source : nullptr;
}

void Control::Reset() {
    {
        std::lock_guard lock(shotMutex);
        lastShot = {};
    }
    if (image_ && actorTemplate_.index >= 0)
        Address<void (*)(Resource*)>(image_, 0xfb1680)(&actorTemplate_);
    actorTemplate_ = {};
}

bool Control::IsActor(void* actor) const {
    return image_ && actor && Read<const void*>(actor, 0) == image_ + LegacyOutfits::ActorVtableRva;
}

void* Control::Knowledge(void* actor) const {
    if (!IsActor(actor) || Read<int>(actor, ActorSlot) == NoActorSlot
        || (Read<std::uint8_t>(actor, ActorActiveFlags) & 3) != 3)
        return nullptr;
    auto* actorInterface = static_cast<std::uint8_t*>(actor) + ActorInterfaceOffset;
    const auto* table = Read<const void*>(actorInterface, 0);
    if (table != image_ + ActorInterfaceVtable)
        return nullptr;
    const auto getKnowledge = Read<GetKnowledge>(table, 0xa0);
    return getKnowledge == Address<GetKnowledge>(image_, 0x25bb20) ? getKnowledge(actorInterface) : nullptr;
}

void* Control::PlayerEntity(void* player) const {
    if (!image_ || !player || Read<const void*>(player, 0) != image_ + LegacyOutfits::PlayerVtableRva)
        return nullptr;
    void* entity = nullptr;
    Read<GetId>(image_ + LegacyOutfits::PlayerVtableRva, 0x28)(player, &entity);
    return entity;
}

void* Control::Inventory(void* actor) const {
    if (!IsActor(actor))
        return nullptr;
    auto* inventory = Read<void*>(actor, ActorInventory);
    return inventory && Read<const void*>(inventory, 0) == image_ + InventoryVtable ? inventory : nullptr;
}

bool Control::HasWeapon(void* actor) const {
    const auto* inventory = Inventory(actor);
    return inventory && Read<EntityRef>(inventory, 0xa0).entity;
}

bool Control::Arm(void* actor) const {
    auto* inventory = Inventory(actor);
    if (!inventory || !Matches(image_, 0x19e8a0, {0x48, 0x89, 0x5c, 0x24, 0x10, 0x55, 0x56, 0x57}))
        return false;
    // Bartoli 75R from the launch-build NPC item catalogue.
    constexpr Guid pistol{0x55ed7196, 0x2303, 0x4af6, {0x9f, 0xa3, 0x45, 0xb6, 0x91, 0x13, 0x45, 0x61}};
    return Address<bool (*)(void*, const Guid*)>(image_, 0x19e8a0)(inventory, &pistol);
}

bool Control::Assign(void* actor, void* target, Goal goal, bool discovered) const {
    auto* knowledge = Knowledge(actor);
    if (!knowledge || !target)
        return false;
    void* relation = nullptr;
    Address<FindRelation>(image_, 0x24f500)(knowledge, &relation, &target);
    if (!relation)
        return false;

    const String reason{};
    // This is the same relationship and goal layout used by the stock AI goal entity.
    Address<void (*)(void*)>(image_, 0x230f90)(relation);
    if (goal == Goal::Entourage)
        Address<ChangeRelation>(image_, 0x26cbb0)(relation, LeaveUnpurged, 0.0f, &reason, false);
    if (discovered) {
        Address<ChangeRelation>(image_, 0x26cbb0)(relation, InSight, 2.0f, &reason, false);
        Address<ChangeRelation>(image_, 0x26cbb0)(relation, Killer, 30.0f, &reason, false);
    }
    Address<AddGoal>(image_, 0x26cde0)(knowledge, static_cast<int>(goal), &relation, &reason);
    Address<void (*)(void*)>(image_, 0x26a930)(relation);
    return true;
}

bool Control::Attack(void* actor, void* target, bool discovered) const {
    return Assign(actor, target, Goal::Kill, discovered);
}

bool Control::ResetActor(void* actor, void* player) const {
    auto* knowledge = Knowledge(actor);
    if (!knowledge)
        return false;
    auto* actorInterface = static_cast<std::uint8_t*>(actor) + ActorInterfaceOffset;
    const auto cancelAction = Read<void (*)(void*)>(image_ + ActorInterfaceVtable, 0x180);
    if (cancelAction != Address<void (*)(void*)>(image_, 0x275440))
        return false;
    const auto goals = View(static_cast<const std::uint8_t*>(knowledge) + 0x30, 0x60);
    const String reason{};
    for (std::size_t index = 0; index < (std::min)(goals.count, std::size_t{36}); ++index) {
        const auto* goal = goals.data + index * 0x60;
        const auto targets = View(goal, sizeof(void*));
        const auto active = View(goal + 0x30, sizeof(bool));
        for (std::size_t i = 0; i < (std::min)(targets.count, active.count); ++i) {
            const auto target = Read<void*>(targets.data, i * sizeof(void*));
            if (target && active.data[i])
                Address<AddGoal>(image_, 0x24e1d0)(knowledge, static_cast<int>(index), &target, &reason);
        }
    }
    void* relation = nullptr;
    Address<FindRelation>(image_, 0x253080)(knowledge, &relation, &player);
    if (relation) {
        using Expire = void (*)(void*, int, float, const String*);
        Address<Expire>(image_, 0x24e110)(relation, Killer, 0.f, &reason);
        Address<Expire>(image_, 0x24e110)(relation, InSight, 0.f, &reason);
    }
    cancelAction(actorInterface);
    return true;
}

bool Control::IsGuard(void* actor) const {
    if (!IsActor(actor))
        return false;
    const auto* outfit = Read<const void*>(actor, ActorKit + sizeof(void*));
    return outfit && Read<int>(outfit, 0x108) == 1;
}

bool Control::CopyGuardOutfit(void* actor, void* guard) const {
    if (!IsActor(actor) || !IsGuard(guard)
        || !Matches(image_, 0x23cb20, {0x48, 0x89, 0x5c, 0x24, 0x10, 0x48, 0x89, 0x6c, 0x24, 0x18}))
        return false;
    const auto kit = Read<EntityRef>(guard, ActorKit);
    const auto charset = Read<int>(guard, OutfitCharset);
    const auto variation = Read<int>(guard, OutfitVariation);
    if (!LegacyOutfits::GetVariation(kit, charset, variation, LegacyOutfits::ActorVariant))
        return false;
    Address<void (*)(void*, const EntityRef*, int, int, bool)>(image_, 0x23cb20)(
        actor, &kit, charset, variation, false);
    return IsGuard(actor);
}

bool Control::Follow(void* guard, void* player) const {
    if (!Knowledge(guard) || !player)
        return false;
    const auto setRole = Address<void (*)(void*, int)>(image_, 0x2771f0);
    const int previousRole = Read<int>(guard, 0x1164);
    setRole(guard, 1);
    if (Assign(guard, player, Goal::Entourage))
        return true;
    setRole(guard, previousRole);
    return false;
}

void Control::StopAttack(void* guard, void* target) const {
    Remove(guard, target, Goal::Kill);
}

int Control::Role(void* actor) const {
    return IsActor(actor) ? Read<int>(actor, 0x1164) : 0;
}

void Control::StopFollow(void* guard, void* player, int previousRole) const {
    if (!Knowledge(guard))
        return;
    Remove(guard, player, Goal::Entourage);
    Address<void (*)(void*, int)>(image_, 0x2771f0)(guard, previousRole);
}

void Control::Remove(void* actor, void* target, Goal goal) const {
    auto* knowledge = Knowledge(actor);
    if (!knowledge || !target)
        return;
    void* subject = nullptr;
    Address<ReadGoalTarget>(image_, 0x24f760)(&subject, &target);
    if (!subject)
        return;
    const String reason{};
    Address<AddGoal>(image_, 0x24e2d0)(knowledge, static_cast<int>(goal), &subject, &reason);
    Address<void (*)(void**)>(image_, 0x19cfa0)(&subject);
}

SpawnResult Control::Spawn(void* source, void* player, unsigned position) {
    using State = SpawnResult::State;
    if (!spawnAvailable_ || !IsActor(source) || !PlayerEntity(player))
        return {State::Failed};
    const auto kit = Read<EntityRef>(source, ActorKit);
    const auto charset = Read<int>(source, OutfitCharset);
    const auto variation = Read<int>(source, OutfitVariation);
    if (!LegacyOutfits::GetVariation(kit, charset, variation, LegacyOutfits::ActorVariant))
        return {State::Failed};

    if (actorTemplate_.index < 0) {
        auto* manager = image_ + ResourceManager;
        if (Read<const void*>(manager, 0) != image_ + ResourceManagerVtable)
            return {State::Failed};
        // Hash for [assembly:/templates/gameplay/ai2/actors.template?/npcactor.entitytemplate].pc_entitytype.
        constexpr std::uint32_t resourceId[]{0x00ddcc74, 0xad917caa};
        Address<Resource* (*)(void*, Resource*, const std::uint32_t*, int)>(image_, 0xfbd480)(
            manager, &actorTemplate_, resourceId, 0);
        if (actorTemplate_.index < 0)
            return {State::Failed};
    }
    const auto* factory = Address<void* (*)(const Resource*)>(image_, 0xfbc540)(&actorTemplate_);
    if (!factory)
        return {State::Loading};
    if (Read<const void*>(factory, 0) != image_ + ResourceFactoryVtable)
        return {State::Failed};

    Matrix destination{};
    Address<Matrix* (*)(void*, Matrix*)>(image_, 0x2f8350)(player, &destination);
    if (!destination.Valid())
        return {State::Failed};
    const float side = position % 2 == 0 ? 0.75f : -0.75f;
    const auto point = destination.Axis(3) + destination.Axis(1) * (-1.7f - static_cast<float>(position / 2))
        + destination.Axis(0) * side;
    destination.SetAxis(3, point);

    void* entity = nullptr;
    const String name{};
    Address<void** (*)(void*, void**, const String*, const Resource*, std::uint64_t)>(image_, 0xfdf990)(
        image_ + SceneEntityRegistry, &entity, &name, &actorTemplate_, UINT64_MAX);
    if (!entity)
        return {State::Failed};

    auto query = Address<Query>(image_, EntityQuery);
    auto* guard = query(&entity, image_ + ActorType);
    auto* spatial = query(&entity, image_ + SpatialType);
    if (!IsActor(guard) || !spatial)
        return {State::Failed};

    const auto outfitId = Read<Guid>(source, OutfitId);
    auto* bytes = static_cast<std::uint8_t*>(guard);
    std::memcpy(bytes + OutfitId, &outfitId, sizeof(outfitId));
    std::memcpy(bytes + OutfitCharset, &charset, sizeof(charset));
    std::memcpy(bytes + OutfitVariation, &variation, sizeof(variation));
    bytes[0x400] = 1;

    Address<void (*)(void*, const Matrix*)>(image_, 0xc0c6d0)(spatial, &destination);
    Address<void (*)(void*, int)>(image_, 0x22f410)(guard, 0);
    // Update the actual actor kit after initialization, as the stock outfit action does.
    Address<void (*)(void*, const EntityRef*, int, int, bool)>(image_, 0x23cb20)(
        guard, &kit, charset, variation, false);
    return {State::Ready, {entity, guard}};
}
}
