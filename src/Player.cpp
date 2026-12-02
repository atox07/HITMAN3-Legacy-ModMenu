// SPDX-License-Identifier: GPL-3.0-only
#include "Player.h"

#include <Windows.h>
#include <MinHook.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>

#include "LoaderTrace.h"

namespace {
constexpr std::uintptr_t ConstructorRva = 0x2cdb40;
constexpr std::uintptr_t DestructorRva = 0x2d0440;
constexpr std::uintptr_t SetterRva = 0x137a30;
constexpr std::uintptr_t PrimaryVtableRva = 0x1800408;
constexpr std::size_t InvincibilityOffset = 0xd38;
constexpr std::uintptr_t SetFlagsRva = 0x32caa0;
constexpr std::uintptr_t LimitedAmmoFlagMappingRva = 0x3d4996;
constexpr std::size_t MovementFlagsOffset = 0xf68;
constexpr std::size_t LocomotionFlagsOffset = 0xf70;
constexpr std::size_t CustomFlagsOffset = 0xf78;
constexpr std::uint64_t LimitedAmmoFlag = 1ull << 25;

// These instructions identify the 3.10.0.0 ZHitman5 constructor and destructor
// that write the primary MSVC vtable, and the engine's bool property setter.
constexpr unsigned char ConstructorCode[] = {
    0x48, 0x89, 0x5c, 0x24, 0x10, 0x48, 0x89, 0x6c, 0x24, 0x18,
    0x48, 0x89, 0x74, 0x24, 0x20, 0x57, 0x41, 0x54, 0x41, 0x55,
    0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xec, 0x30, 0x48, 0x8b, 0xf9
};
constexpr unsigned char DestructorCode[] = {
    0x48, 0x89, 0x5c, 0x24, 0x08, 0x57, 0x48, 0x83, 0xec, 0x20,
    0x48, 0x8d, 0x05, 0xb7, 0xff, 0x52, 0x01, 0x48, 0x8b, 0xd9, 0x48, 0x89, 0x01
};
constexpr unsigned char SetterCode[] = {
    0x0f, 0xb6, 0x02, 0x88, 0x01, 0x48, 0x81, 0xc1, 0xc8, 0xf2,
    0xff, 0xff, 0xe9, 0x4f, 0x33, 0x1e, 0x00
};

// The native flag writer stores these three values on ZHitman5. The
// CrippleBox flag mapping independently identifies bit 25 as limited ammo.
constexpr unsigned char SetFlagsCode[] = {
    0x48, 0x89, 0x91, 0x68, 0x0f, 0x00, 0x00, 0x44, 0x89, 0x81, 0x70,
    0x0f, 0x00, 0x00, 0x4c, 0x89, 0x89, 0x78, 0x0f, 0x00, 0x00, 0xc3
};
constexpr unsigned char LimitedAmmoFlagMappingCode[] = {
    0x80, 0x79, 0x3e, 0x00, 0x75, 0x09, 0x48, 0x0f, 0xba, 0xf0, 0x19,
    0x48, 0x89, 0x41, 0x70
};

using Construct = void* (*)(void*, void*);
using Destruct = void (*)(void*);
using SetBool = void (*)(std::uint8_t*, const bool*);
Construct originalConstructor = nullptr;
Destruct originalDestructor = nullptr;
SetBool setInvincibility = nullptr;
using SetFlags = void (*)(void*, std::uint64_t, std::uint32_t, std::uint64_t);
SetFlags setFlags = nullptr;
void* ctorTarget = nullptr;
void* dtorTarget = nullptr;
const void* expectedVtable = nullptr;
std::mutex playerMutex;
void* activePlayer = nullptr;
std::atomic<int> state{-1};
std::atomic<int> pending{-1};
std::atomic<int> ammoState{-1};
std::atomic<int> pendingAmmo{-1};
bool ammoOverride = false;
std::uint64_t originalAmmoFlag = 0;

void ResetPlayerState() {
    state.store(-1);
    pending.store(-1);
    ammoState.store(-1);
    pendingAmmo.store(-1);
    ammoOverride = false;
    originalAmmoFlag = 0;
}

void UpdateAmmo(std::uint8_t* player) {
    if (!setFlags)
        return;

    std::uint64_t flags = 0;
    std::memcpy(&flags, player + CustomFlagsOffset, sizeof(flags));
    const int request = pendingAmmo.exchange(-1);
    std::uint64_t nextFlags = flags;
    if (request == 1 && !ammoOverride) {
        originalAmmoFlag = flags & LimitedAmmoFlag;
        ammoOverride = true;
        TraceLoader("Infinite ammo enabled");
    } else if (request == 0 && ammoOverride) {
        nextFlags = (flags & ~LimitedAmmoFlag) | originalAmmoFlag;
        ammoOverride = false;
        TraceLoader("Infinite ammo disabled");
    }
    if (ammoOverride)
        nextFlags &= ~LimitedAmmoFlag;

    if (nextFlags != flags) {
        std::uint64_t movement = 0;
        std::uint32_t locomotion = 0;
        std::memcpy(&movement, player + MovementFlagsOffset, sizeof(movement));
        std::memcpy(&locomotion, player + LocomotionFlagsOffset, sizeof(locomotion));
        setFlags(player, movement, locomotion, nextFlags);
    }
    ammoState.store(ammoOverride ? 1 : 0);
}

void* ConstructPlayer(void* self, void* info) {
    void* player = originalConstructor(self, info);
    if (!player || *static_cast<void**>(player) != expectedVtable)
        return player;

    std::lock_guard lock(playerMutex);
    activePlayer = player;
    ResetPlayerState();
    TraceLoader("Captured ZHitman5");
    return player;
}

void DestructPlayer(void* self) {
    {
        std::lock_guard lock(playerMutex);
        if (activePlayer == self) {
            activePlayer = nullptr;
            ResetPlayerState();
        }
    }
    originalDestructor(self);
}
}

bool Player::Start() {
    auto* base = reinterpret_cast<std::uint8_t*>(GetModuleHandleW(nullptr));
    if (!base)
        return false;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE)
        return false;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.SizeOfImage <= PrimaryVtableRva + 64
        || std::memcmp(base + ConstructorRva, ConstructorCode, sizeof(ConstructorCode))
        || std::memcmp(base + DestructorRva, DestructorCode, sizeof(DestructorCode))
        || std::memcmp(base + SetterRva, SetterCode, sizeof(SetterCode))) {
        TraceLoader("Player hooks skipped: executable signatures did not match");
        return false;
    }

    auto* ctor = base + ConstructorRva;
    auto* dtor = base + DestructorRva;
    expectedVtable = base + PrimaryVtableRva;
    setInvincibility = reinterpret_cast<SetBool>(base + SetterRva);

    if (MH_CreateHook(ctor, reinterpret_cast<void*>(&ConstructPlayer),
            reinterpret_cast<void**>(&originalConstructor)) != MH_OK)
        return false;
    if (MH_CreateHook(dtor, reinterpret_cast<void*>(&DestructPlayer),
            reinterpret_cast<void**>(&originalDestructor)) != MH_OK) {
        MH_RemoveHook(ctor);
        return false;
    }
    if (MH_EnableHook(dtor) != MH_OK || MH_EnableHook(ctor) != MH_OK) {
        MH_RemoveHook(ctor);
        MH_RemoveHook(dtor);
        return false;
    }
    ctorTarget = ctor;
    dtorTarget = dtor;
    if (!std::memcmp(base + SetFlagsRva, SetFlagsCode, sizeof(SetFlagsCode))
        && !std::memcmp(base + LimitedAmmoFlagMappingRva, LimitedAmmoFlagMappingCode,
            sizeof(LimitedAmmoFlagMappingCode))) {
        setFlags = reinterpret_cast<SetFlags>(base + SetFlagsRva);
    }
    TraceLoader(setFlags ? "Native limited-ammo flag available" : "Infinite ammo signatures did not match");
    return true;
}

void Player::Stop() {
    if (ctorTarget) MH_DisableHook(ctorTarget);
    if (dtorTarget) MH_DisableHook(dtorTarget);
}

void Player::Update() {
    std::lock_guard lock(playerMutex);
    if (!activePlayer || *static_cast<void**>(activePlayer) != expectedVtable)
        return;

    auto* property = static_cast<std::uint8_t*>(activePlayer) + InvincibilityOffset;
    const int value = pending.exchange(-1);
    if (value >= 0) {
        const bool enabled = value != 0;
        setInvincibility(property, &enabled);
        TraceLoader(enabled ? "Invincibility enabled" : "Invincibility disabled");
    }
    state.store(*property != 0 ? 1 : 0);
    UpdateAmmo(static_cast<std::uint8_t*>(activePlayer));
}

int Player::InvincibilityState() {
    return state.load();
}

void Player::RequestInvincibility(bool enabled) {
    pending.store(enabled ? 1 : 0);
}

int Player::InfiniteAmmoState() {
    return ammoState.load();
}

void Player::RequestInfiniteAmmo(bool enabled) {
    pendingAmmo.store(enabled ? 1 : 0);
}
