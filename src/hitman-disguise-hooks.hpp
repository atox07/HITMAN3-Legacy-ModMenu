// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <MinHook.h>
#include <intrin.h>

#include <atomic>
#include <iterator>
#include "hitman-outfit-bindings.hpp"

namespace LegacyDisguise {
using LegacyOutfits::EntityRef;
using LegacyOutfits::Read;
using EquipOutfit = LegacyOutfits::Binding::EquipOutfit;
using GetAppearance = std::uint64_t* (*)(void*, std::uint64_t*, int, int, int);
using CheckActor = bool (*)(void*);

inline std::atomic<bool> enabled{false};
inline EquipOutfit equipOriginal = nullptr;
inline GetAppearance appearanceOriginal = nullptr;
inline CheckActor canTakeOriginal = nullptr;
inline CheckActor isIncapacitated = nullptr;
inline LegacyOutfits::Binding playerBinding;
inline const std::uint8_t* image = nullptr;

constexpr std::uintptr_t AppearanceRva = 0x3a9910;
constexpr std::uintptr_t CanTakeRva = 0x25a260;
constexpr std::uintptr_t EquipAppearanceReturn = 0x32d19f;
constexpr std::uintptr_t TakeClothesReturn = 0x56a429;

struct AppearanceOverride {
    std::uint64_t resource;
    void* kit;
    int charset;
    int variation;
};
inline thread_local const AppearanceOverride* pendingAppearance = nullptr;

inline bool ResolveActorAppearance(EntityRef kit, int charset, int variation, std::uint64_t& appearance) {
    if (!appearanceOriginal || !kit.component || charset < 0 || variation < 0
        || !LegacyOutfits::GetVariation(kit, charset, variation, LegacyOutfits::ActorVariant))
        return false;
    appearanceOriginal(kit.component, &appearance, LegacyOutfits::ActorVariant, charset, variation);
    return appearance != UINT64_MAX && appearance != UINT32_MAX && appearance != 0x000000ff00000000ull
        && appearance != 0;
}

inline std::uint64_t* AppearanceHook(void* kit, std::uint64_t* result, int type, int charset, int variation) {
    const auto* pending = pendingAppearance;
    if (pending && _ReturnAddress() == image + EquipAppearanceReturn && type == LegacyOutfits::HeroVariant
        && kit == pending->kit && charset == pending->charset && variation == pending->variation) {
        *result = pending->resource;
        return result;
    }
    return appearanceOriginal(kit, result, type, charset, variation);
}

inline void EquipAppearance(void* player, EntityRef kit, int charset, int variation, bool firstOption,
    bool secondOption, std::uint64_t appearance) {
    const AppearanceOverride override{appearance, kit.component, charset, variation};
    const auto* previous = pendingAppearance;
    pendingAppearance = &override;
    equipOriginal(player, kit, charset, variation, firstOption, secondOption);
    pendingAppearance = previous;
}

inline void EquipHook(void* player, EntityRef kit, int charset, int variation, bool firstOption, bool secondOption) {
    std::uint64_t appearance{};
    if (enabled.load(std::memory_order_relaxed) && _ReturnAddress() == image + TakeClothesReturn
        && ResolveActorAppearance(kit, charset, variation, appearance)) {
        EquipAppearance(player, kit, charset, variation, firstOption, secondOption, appearance);
        return;
    }
    equipOriginal(player, kit, charset, variation, firstOption, secondOption);
}

inline bool CanTakeHook(void* actor) {
    if (canTakeOriginal(actor))
        return true;
    if (!enabled.load(std::memory_order_relaxed) || !actor
        || Read<const void*>(actor, 0) != playerBinding.actorVtable
        || (Read<std::uint8_t>(actor, 0x1152) & 0x10) != 0 || !isIncapacitated(actor))
        return false;
    std::uint64_t appearance{};
    return ResolveActorAppearance(Read<EntityRef>(actor, 0xfe8), Read<int>(actor, 0x430),
        Read<int>(actor, 0x434), appearance);
}

inline bool ChangePlayerModel(void* player, void* actor) {
    if (!equipOriginal || !player || !actor || Read<const void*>(player, 0) != playerBinding.playerVtable
        || Read<const void*>(actor, 0) != playerBinding.actorVtable)
        return false;
    std::uint64_t appearance{};
    const auto playerKit = Read<EntityRef>(player, 0xe20);
    if (!playerKit.component || !ResolveActorAppearance(Read<EntityRef>(actor, 0xfe8),
            Read<int>(actor, 0x430), Read<int>(actor, 0x434), appearance))
        return false;
    EquipAppearance(player, playerKit, Read<int>(player, 0xe30), Read<int>(player, 0xe34),
        Read<bool>(player, 0xe60), Read<bool>(player, 0x86c), appearance);
    return true;
}

struct Hook {
    void* target;
    void* detour;
    void** original;
};

inline bool Install(std::uint8_t* module, std::size_t moduleSize, CheckActor incapacitated) {
    constexpr unsigned char appearancePrefix[] = {0x48, 0x89, 0x5c, 0x24, 0x10, 0x48, 0x81, 0xc1, 0x90, 0, 0, 0};
    constexpr unsigned char eligibilityPrefix[] = {0x41, 0x56, 0x48, 0x83, 0xec, 0x50, 0x80, 0xb9, 0x18, 0x04, 0, 0, 0};
    const auto calls = [module](std::uintptr_t returnAddress, std::uintptr_t target) {
        return module[returnAddress - 5] == 0xe8
            && static_cast<std::int64_t>(returnAddress) + Read<std::int32_t>(module, returnAddress - 4)
                == static_cast<std::int64_t>(target);
    };
    playerBinding = LegacyOutfits::Bind(module, moduleSize);
    if (!playerBinding.equip || !incapacitated
        || std::memcmp(module + AppearanceRva, appearancePrefix, sizeof(appearancePrefix))
        || std::memcmp(module + CanTakeRva, eligibilityPrefix, sizeof(eligibilityPrefix))
        || !calls(EquipAppearanceReturn, AppearanceRva) || !calls(TakeClothesReturn, LegacyOutfits::EquipRva))
        return false;
    image = module;
    isIncapacitated = incapacitated;
    const Hook hooks[] = {
        {module + AppearanceRva, reinterpret_cast<void*>(&AppearanceHook), reinterpret_cast<void**>(&appearanceOriginal)},
        {module + CanTakeRva, reinterpret_cast<void*>(&CanTakeHook), reinterpret_cast<void**>(&canTakeOriginal)},
        {module + LegacyOutfits::EquipRva, reinterpret_cast<void*>(&EquipHook), reinterpret_cast<void**>(&equipOriginal)}
    };
    std::size_t created = 0;
    std::size_t queued = 0;
    for (const auto& hook : hooks) {
        if (MH_CreateHook(hook.target, hook.detour, hook.original) != MH_OK)
            break;
        ++created;
        if (MH_QueueEnableHook(hook.target) != MH_OK)
            break;
        ++queued;
    }
    if (queued == std::size(hooks) && MH_ApplyQueued() == MH_OK)
        return true;
    for (std::size_t index = 0; index < created; ++index)
        MH_RemoveHook(hooks[index].target);
    equipOriginal = nullptr;
    return false;
}

inline void Stop() {
    if (!image || !equipOriginal)
        return;
    enabled.store(false, std::memory_order_relaxed);
    for (auto rva : {LegacyOutfits::EquipRva, CanTakeRva, AppearanceRva})
        MH_RemoveHook(const_cast<std::uint8_t*>(image) + rva);
    equipOriginal = nullptr;
}
}
