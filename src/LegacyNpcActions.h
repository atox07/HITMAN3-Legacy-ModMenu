// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "hitman-outfit-bindings.hpp"

namespace LegacyNpcActions {
enum class Result { Idle, Pending, Unavailable, Selected, WeaponDropped, NoWeapon, Rejected,
    CombatOrdered, BodyguardSpawned, BodyguardLimit, TimedOut,
    WeaponRequested, AlreadyArmed, BodyguardAssigned, AlreadyBodyguard, GuardUnavailable };

struct Binding {
    using Drop = bool (*)(void*, const LegacyOutfits::EntityRef*, bool);
    using Query = void* (*)(void* const*, const void*);
    Drop drop = nullptr;
    Query query = nullptr;
    const void* itemType = nullptr;
    const void* actorVtable = nullptr;
    const void* inventoryVtable = nullptr;
};

inline Binding Bind(const std::uint8_t* image, std::size_t size) {
    constexpr std::size_t dropRva = 0x15fca0;
    constexpr std::size_t inventoryVtableRva = 0x17cc4b0;
    constexpr std::size_t queryRva = 0xc052d0;
    constexpr std::size_t itemTypeRva = 0x22c9c10;
    constexpr std::uint8_t queryCode[] = {0x48, 0x8b, 0x09, 0x48, 0x85, 0xc9, 0x75, 0x03};
    constexpr std::uint8_t dropCode[] = {
        0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x6c, 0x24, 0x10,
        0x48, 0x89, 0x74, 0x24, 0x18, 0x57, 0x48, 0x83, 0xec, 0x40
    };
    if (!image || size <= itemTypeRva + sizeof(void*)
        || std::memcmp(image + dropRva, dropCode, sizeof(dropCode)) != 0
        || std::memcmp(image + queryRva, queryCode, sizeof(queryCode)) != 0)
        return {};
    return {reinterpret_cast<Binding::Drop>(image + dropRva),
        reinterpret_cast<Binding::Query>(image + queryRva), image + itemTypeRva,
        image + LegacyOutfits::ActorVtableRva, image + inventoryVtableRva};
}

inline Result DropWeapon(const Binding& binding, void* actor) {
    using LegacyOutfits::Read;
    if (!binding.drop || !actor || Read<const void*>(actor, 0) != binding.actorVtable)
        return Result::Unavailable;
    auto* inventory = Read<void*>(actor, 0x518);
    if (!inventory || Read<const void*>(inventory, 0) != binding.inventoryVtable)
        return Result::Unavailable;
    // The engine clears the main-weapon slot while taking the item out.
    auto weapon = Read<LegacyOutfits::EntityRef>(inventory, 0xa0);
    if (!weapon.entity)
        return Result::NoWeapon;
    weapon.component = binding.query(&weapon.entity, binding.itemType);
    if (!weapon.component)
        return Result::Rejected;
    return binding.drop(inventory, &weapon, true) ? Result::WeaponDropped : Result::Rejected;
}
}
