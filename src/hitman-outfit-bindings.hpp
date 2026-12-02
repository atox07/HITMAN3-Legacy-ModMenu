// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace LegacyOutfits {
// Internal staging code for HITMAN 3 3.10.0.0. All calls belong on its
// gameplay thread, with current-scene entities supplied by the caller.
struct EntityRef {
    void* entity;
    void* component;
};

struct Binding {
    using EquipOutfit = void (*)(void*, EntityRef, int, int, bool, bool);
    EquipOutfit equip = nullptr;
    const void* playerVtable = nullptr;
    const void* actorVtable = nullptr;
};

constexpr std::uintptr_t EquipRva = 0x32cff0;
constexpr std::uintptr_t PlayerVtableRva = 0x1800408;
constexpr std::uintptr_t ActorVtableRva = 0x17e0800;
constexpr unsigned ActorVariant = 0;
constexpr unsigned HeroVariant = 2;
constexpr std::uint64_t InlineArray = 1ull << 62;

template<typename T>
T Read(const void* object, std::size_t offset) {
    T value{};
    std::memcpy(&value, static_cast<const std::uint8_t*>(object) + offset, sizeof(value));
    return value;
}

inline Binding Bind(const std::uint8_t* image, std::size_t imageSize) {
    constexpr unsigned char equipPrologue[] = {
        0x4c, 0x8b, 0xdc, 0x49, 0x89, 0x73, 0x20, 0x55, 0x41, 0x54, 0x41,
        0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8b, 0xec
    };
    if (!image || imageSize <= PlayerVtableRva + sizeof(void*)
        || std::memcmp(image + EquipRva, equipPrologue, sizeof(equipPrologue)))
        return {};
    return {reinterpret_cast<Binding::EquipOutfit>(image + EquipRva),
        image + PlayerVtableRva, image + ActorVtableRva};
}

inline EntityRef ReadArrayEntry(const void* object, std::size_t offset, int index) {
    if (!object || index < 0)
        return {};
    const auto* array = static_cast<const std::uint8_t*>(object) + offset;
    const auto capacity = Read<std::uint64_t>(array, 16);
    if (capacity & InlineArray)
        return (capacity & 0xFF) == 1 && index == 0 ? Read<EntityRef>(array, 0) : EntityRef{};
    const auto first = Read<std::uintptr_t>(array, 0);
    const auto last = Read<std::uintptr_t>(array, 8);
    if (!first || last < first || (last - first) % sizeof(EntityRef)
        || (last - first) / sizeof(EntityRef) > 1024
        || static_cast<std::size_t>(index) >= (last - first) / sizeof(EntityRef))
        return {};
    return Read<EntityRef>(reinterpret_cast<const void*>(first), index * sizeof(EntityRef));
}

inline void* GetVariation(EntityRef kit, int charset, int variation, unsigned type) {
    const auto set = ReadArrayEntry(kit.component, 0x90, charset);
    const auto kind = ReadArrayEntry(set.component, 0x18, static_cast<int>(type));
    return ReadArrayEntry(kind.component, 0x18, variation).component;
}

}
