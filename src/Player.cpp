// SPDX-License-Identifier: GPL-3.0-only
#include "Player.h"

#include <Windows.h>
#include <MinHook.h>

#include <algorithm>
#include <atomic>
#include <cmath>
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
constexpr std::uintptr_t LimitedAmmoFlagMappingRva = 0x3d4c77;
constexpr std::uintptr_t MovementFlagMappingRva = 0x3d4c22;
constexpr std::uintptr_t ReadWorldMatrixRva = 0xbf6810;
constexpr std::uintptr_t PlayerTransformAccessorRva = 0x2f8350;
constexpr std::uintptr_t WriteWorldMatrixRva = 0xc0c7d0;
constexpr std::uintptr_t CameraVtableRva = 0x1812508;
constexpr std::size_t PlayerSpatialOffset = 0xb8;
constexpr std::size_t CameraInterfaceOffset = 0x10e0;
constexpr unsigned SetWorldMatrixSlot = 31;
constexpr std::size_t MovementFlagsOffset = 0xf68;
constexpr std::size_t LocomotionFlagsOffset = 0xf70;
constexpr std::size_t CustomFlagsOffset = 0xf78;
constexpr std::uint64_t LimitedAmmoFlag = 1ull << 25;
constexpr std::uint64_t MovementAllowedFlag = 1ull << 16;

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
    0x80, 0x79, 0x6d, 0x00, 0x74, 0x0b, 0x48, 0x81, 0x89, 0x80, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x02
};
constexpr unsigned char MovementFlagMappingCode[] = {
    0x80, 0x79, 0x58, 0x00, 0x74, 0x0b, 0x48, 0x81, 0x89, 0x80, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x01, 0x00
};
constexpr unsigned char PlayerTransformAccessorCode[] = {
    0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8b, 0x89, 0x98, 0x00, 0x00,
    0x00, 0x48, 0x8b, 0xda, 0xe8, 0xab, 0xe4, 0x8f, 0x00
};
constexpr unsigned char ReadWorldMatrixCode[] = {
    0x48, 0x89, 0x5c, 0x24, 0x08, 0x57, 0x48, 0x83, 0xec, 0x20, 0xf7, 0x41,
    0x6c, 0x00, 0x00, 0x10, 0x00
};
constexpr unsigned char WriteWorldMatrixCode[] = {0xe9, 0xfb, 0xfe, 0xff, 0xff};

struct alignas(16) Matrix {
    float row[4][4];
};

using ReadWorldMatrix = Matrix* (*)(void*, Matrix*);
using WriteWorldMatrix = void (*)(void*, const Matrix*);
ReadWorldMatrix getWorldMatrix = nullptr;
WriteWorldMatrix setWorldMatrix = nullptr;
const void* expectedCameraVtable = nullptr;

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
bool ammoAvailable = false;
std::atomic<int> noclipState{-1};
std::atomic<int> pendingNoclip{-1};

struct FlagOverride {
    bool active = false;
    std::uint64_t original = 0;

    std::uint64_t Apply(std::uint64_t flags, std::uint64_t mask, int request) {
        if (request == 1 && !active) {
            original = flags & mask;
            active = true;
        } else if (request == 0 && active) {
            active = false;
            return (flags & ~mask) | original;
        }
        return active ? flags & ~mask : flags;
    }
};

FlagOverride ammoOverride;
FlagOverride movementOverride;
bool noclipActive = false;
void* controlledSpatial = nullptr;
Matrix controlledPosition{};

template<typename T>
T ReadField(const std::uint8_t* entity, std::size_t offset) {
    T value{};
    std::memcpy(&value, entity + offset, sizeof(value));
    return value;
}

void ResetPlayerState() {
    state.store(-1);
    pending.store(-1);
    ammoState.store(-1);
    pendingAmmo.store(-1);
    ammoOverride = {};
    movementOverride = {};
    noclipActive = false;
    noclipState.store(-1);
    pendingNoclip.store(-1);
    controlledSpatial = nullptr;
}

bool ValidTranslation(const Matrix& matrix) {
    return std::isfinite(matrix.row[3][0]) && std::isfinite(matrix.row[3][1])
        && std::isfinite(matrix.row[3][2]) && matrix.row[3][3] == 1.0f;
}

float InputAxis(int positive, int negative) {
    const bool high = (GetAsyncKeyState(positive) & 0x8000) != 0;
    const bool low = (GetAsyncKeyState(negative) & 0x8000) != 0;
    return static_cast<float>(static_cast<int>(high) - static_cast<int>(low));
}

void MoveThroughScene(void* spatial, void* camera, float delta, bool controls) {
    if (controls && std::isfinite(delta) && delta > 0) {
        Matrix view{};
        getWorldMatrix(camera, &view);
        const float side = InputAxis('D', 'A');
        const float forward = InputAxis('W', 'S');
        const float vertical = InputAxis(VK_SPACE, VK_CONTROL);
        const float speed = (GetAsyncKeyState(VK_SHIFT) & 0x8000) ? 18.0f : 5.0f;
        const float step = speed * (std::min)(delta, 0.05f);
        Matrix next = controlledPosition;
        for (int i = 0; i < 3; ++i)
            next.row[3][i] += (view.row[0][i] * side - view.row[1][i] * forward) * step;
        next.row[3][2] += vertical * step;
        if (ValidTranslation(next))
            controlledPosition = next;
    }
    setWorldMatrix(spatial, &controlledPosition);
}

void UpdateControls(std::uint8_t* player, float delta, bool controls, bool freecam) {
    if (!setFlags)
        return;

    const auto flags = ReadField<std::uint64_t>(player, CustomFlagsOffset);
    std::uint64_t nextFlags = flags;
    if (ammoAvailable) {
        const bool previous = ammoOverride.active;
        nextFlags = ammoOverride.Apply(nextFlags, LimitedAmmoFlag, pendingAmmo.exchange(-1));
        ammoState.store(ammoOverride.active ? 1 : 0);
        if (previous != ammoOverride.active)
            TraceLoader(ammoOverride.active ? "Infinite ammo enabled" : "Infinite ammo disabled");
    }

    void* spatial = nullptr;
    void* camera = nullptr;
    if (setWorldMatrix) {
        spatial = ReadField<void*>(player, PlayerSpatialOffset);
        camera = ReadField<void*>(player, CameraInterfaceOffset);
        void** vtable = spatial ? *static_cast<void***>(spatial) : nullptr;
        const bool ready = vtable && camera && *static_cast<void**>(camera) == expectedCameraVtable
            && vtable[SetWorldMatrixSlot] == reinterpret_cast<void*>(setWorldMatrix);
        int request = pendingNoclip.exchange(-1);
        if (!ready || (noclipActive && spatial != controlledSpatial)) {
            request = 0;
        } else if (request == 1 && !noclipActive) {
            getWorldMatrix(spatial, &controlledPosition);
            if (ValidTranslation(controlledPosition)) {
                controlledSpatial = spatial;
            } else {
                request = 0;
                TraceLoader("Noclip could not read player coordinates");
            }
        }

        const bool previous = noclipActive;
        if (request >= 0)
            noclipActive = request != 0;
        noclipState.store(ready ? (noclipActive ? 1 : 0) : -1);
        if (previous != noclipActive)
            TraceLoader(noclipActive ? "Noclip enabled" : "Noclip disabled");
    }
    // Both tools share the engine movement flag and its saved original value.
    nextFlags = movementOverride.Apply(nextFlags, MovementAllowedFlag, noclipActive || freecam ? 1 : 0);

    if (nextFlags != flags) {
        setFlags(player, ReadField<std::uint64_t>(player, MovementFlagsOffset),
            ReadField<std::uint32_t>(player, LocomotionFlagsOffset), nextFlags);
    }
    if (noclipActive)
        MoveThroughScene(spatial, camera, delta, controls && !freecam);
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

    if (!std::memcmp(base + SetFlagsRva, SetFlagsCode, sizeof(SetFlagsCode))) {
        setFlags = reinterpret_cast<SetFlags>(base + SetFlagsRva);
        ammoAvailable = !std::memcmp(base + LimitedAmmoFlagMappingRva, LimitedAmmoFlagMappingCode,
            sizeof(LimitedAmmoFlagMappingCode));
        if (!std::memcmp(base + MovementFlagMappingRva, MovementFlagMappingCode, sizeof(MovementFlagMappingCode))
            && !std::memcmp(base + PlayerTransformAccessorRva, PlayerTransformAccessorCode, sizeof(PlayerTransformAccessorCode))
            && !std::memcmp(base + ReadWorldMatrixRva, ReadWorldMatrixCode, sizeof(ReadWorldMatrixCode))
            && !std::memcmp(base + WriteWorldMatrixRva, WriteWorldMatrixCode, sizeof(WriteWorldMatrixCode))) {
            getWorldMatrix = reinterpret_cast<ReadWorldMatrix>(base + ReadWorldMatrixRva);
            setWorldMatrix = reinterpret_cast<WriteWorldMatrix>(base + WriteWorldMatrixRva);
            expectedCameraVtable = base + CameraVtableRva;
        }
    }
    TraceLoader(ammoAvailable ? "Native limited-ammo flag available" : "Infinite ammo signatures did not match");
    TraceLoader(setWorldMatrix ? "Native noclip bindings available" : "Noclip signatures did not match");
    return true;
}

void Player::Stop() {
    if (ctorTarget) MH_DisableHook(ctorTarget);
    if (dtorTarget) MH_DisableHook(dtorTarget);
}

void Player::Update(float delta, bool controls, bool freecam) {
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
    UpdateControls(static_cast<std::uint8_t*>(activePlayer), delta, controls, freecam);
}

bool Player::WithCurrent(void (*action)(void*, void*), void* context) {
    std::lock_guard lock(playerMutex);
    if (!activePlayer || *static_cast<void**>(activePlayer) != expectedVtable)
        return false;
    action(activePlayer, context);
    return true;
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

int Player::NoclipState() {
    return noclipState.load();
}

void Player::RequestNoclip(bool enabled) {
    pendingNoclip.store(enabled ? 1 : 0);
}
