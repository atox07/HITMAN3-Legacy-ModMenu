// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "hitman-outfit-bindings.hpp"
#include <array>

namespace LegacyInventory {
struct Guid {
    std::uint32_t data1;
    std::uint16_t data2;
    std::uint16_t data3;
    std::array<std::uint8_t, 8> data4;
};

struct EmptyString {
    std::uint32_t flags = 0x40000000;
    const char* text = "";
};

struct EmptyModifiers {
    void* begin = nullptr;
    void* end = nullptr;
    std::uint64_t capacity = LegacyOutfits::InlineArray;
};

static_assert(sizeof(Guid) == 16 && sizeof(EmptyString) == 16 && sizeof(EmptyModifiers) == 24);

struct Binding {
    using RequestItem = void* (*)(void*, const Guid&, const EmptyString&, const EmptyModifiers&, int);
    RequestItem request = nullptr;
    const void* playerVtable = nullptr;
    const void* characterVtable = nullptr;
    const void* inventoryVtable = nullptr;
};

inline Binding Bind(const std::uint8_t* image, std::size_t imageSize) {
    constexpr std::uintptr_t requestRva = 0x520470;
    constexpr std::uintptr_t characterVtable = 0x183b598;
    constexpr std::uintptr_t inventoryVtable = 0x18369a8;
    constexpr unsigned char requestPrologue[] = {
        0x48, 0x89, 0x5c, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18,
        0x55, 0x57, 0x41, 0x54, 0x41, 0x56, 0x41, 0x57,
        0x48, 0x8d, 0x6c, 0x24, 0xd1
    };
    if (!image || imageSize < characterVtable + sizeof(void*)
        || std::memcmp(image + requestRva, requestPrologue, sizeof(requestPrologue)))
        return {};
    return {reinterpret_cast<Binding::RequestItem>(image + requestRva),
        image + LegacyOutfits::PlayerVtableRva, image + characterVtable, image + inventoryVtable};
}

// Invoke on the gameplay thread with a current-scene player. A true result
// means the engine accepted the asynchronous request, before delivery.
inline bool Queue(const Binding& binding, void* player, const Guid& repositoryId) {
    using LegacyOutfits::Read;
    if (!binding.request || !player || Read<const void*>(player, 0) != binding.playerVtable)
        return false;
    const auto character = Read<LegacyOutfits::EntityRef>(player, 0xd90);
    if (!character.component || Read<const void*>(character.component, 0) != binding.characterVtable)
        return false;
    const auto container = Read<LegacyOutfits::EntityRef>(character.component, 0x28);
    for (int index = 0; index < 64; ++index) {
        const auto controller = LegacyOutfits::ReadArrayEntry(container.component, 0x1c8, index);
        if (controller.component && Read<const void*>(controller.component, 0) == binding.inventoryVtable) {
            constexpr int contractItem = 2;
            return binding.request(controller.component, repositoryId, EmptyString{}, EmptyModifiers{},
                contractItem) != nullptr;
        }
    }
    return false;
}
}
