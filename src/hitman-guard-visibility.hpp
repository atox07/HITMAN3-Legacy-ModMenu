// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <atomic>
#include "hitman-outfit-bindings.hpp"

namespace LegacyGuardVisibility {
using SetHeroHidden = void (*)(void*, bool);

inline std::atomic<bool> requested{false};
inline SetHeroHidden setHeroHidden = nullptr;
inline std::uint8_t* manager = nullptr;
inline bool applied = false;
inline bool previous = false;

inline bool Bind(std::uint8_t* image, std::size_t size) {
    constexpr std::size_t managerRva = 0x22cbf80;
    constexpr std::size_t setterRva = 0x249230;
    constexpr std::size_t visibilityOffset = 0xed08;
    constexpr unsigned char setter[] = {0x88, 0x91, 0x08, 0xed, 0, 0, 0xc3};
    constexpr unsigned char update[] = {0x80, 0xbb, 0x08, 0xed, 0, 0, 0};
    if (!image || size <= managerRva + visibilityOffset
        || std::memcmp(image + setterRva, setter, sizeof(setter))
        || std::memcmp(image + 0x280ab0, update, sizeof(update)))
        return false;
    manager = image + managerRva;
    setHeroHidden = reinterpret_cast<SetHeroHidden>(image + setterRva);
    return true;
}

inline void Update(bool playerReady) {
    if (!setHeroHidden)
        return;
    const bool enable = requested.load(std::memory_order_relaxed) && playerReady;
    if (enable == applied)
        return;
    if (enable)
        previous = LegacyOutfits::Read<bool>(manager, 0xed08);
    setHeroHidden(manager, enable || previous);
    applied = enable;
}
}
