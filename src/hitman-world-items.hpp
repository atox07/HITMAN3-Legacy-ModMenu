// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <atomic>
#include <cmath>
#include <mutex>
#include <unordered_map>
#include "hitman-inventory-bindings.hpp"

namespace LegacyWorldItems {
using LegacyOutfits::EntityRef;
using LegacyOutfits::Read;

struct alignas(16) Matrix {
    float axis[4][4];
};

struct Delegate {
    void (*invoke)(void*, std::uint32_t, EntityRef&);
    std::uint64_t adjustment = 0;
    std::uint64_t reserved = 0;
    void* receiver;
};
static_assert(sizeof(Delegate) == 32 && sizeof(Matrix) == 64);

using GetTransform = Matrix* (*)(void*, Matrix*);
using GetEntity = void** (*)(void*, void**);
using GetResourceContext = std::uint64_t (*)(void*, void**, int, bool);
using QueryInterface = void* (*)(void* const*, const void*);
using RequestItem = std::uint32_t (*)(void*, const LegacyInventory::Guid&, const Delegate&,
    std::uint64_t, bool, void*&, void*&);
using SetTransform = void (*)(void*, const Matrix&);

struct Binding {
    GetTransform getPlayerTransform = nullptr;
    GetResourceContext getResourceContext = nullptr;
    QueryInterface queryInterface = nullptr;
    RequestItem request = nullptr;
    SetTransform setWorldTransform = nullptr;
    void* entityManager = nullptr;
    void* world = nullptr;
    const void* itemType = nullptr;
    const void* playerVtable = nullptr;
    const std::uint32_t* invalidTicket = nullptr;
};

inline Binding binding;
inline std::atomic<int> lastSpawn{0};

inline Binding Bind(std::uint8_t* image, std::size_t size) {
    constexpr std::size_t world = 0x2ab1a80;
    constexpr std::size_t manager = 0x2ae2760;
    constexpr std::size_t request = 0xadd360;
    constexpr std::size_t transform = 0xc0c6d0;
    constexpr unsigned char requestPrefix[] = {0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x6c, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18};
    constexpr unsigned char transformPrefix[] = {0x48, 0x89, 0x5c, 0x24, 0x08, 0x57, 0x48, 0x81, 0xec, 0xb0, 0, 0, 0};
    if (!image || size <= manager + sizeof(void*)
        || std::memcmp(image + request, requestPrefix, sizeof(requestPrefix))
        || std::memcmp(image + transform, transformPrefix, sizeof(transformPrefix)))
        return {};
    return {reinterpret_cast<GetTransform>(image + 0x2f8350),
        reinterpret_cast<GetResourceContext>(image + 0xbf47b0),
        reinterpret_cast<QueryInterface>(image + 0xc052d0), reinterpret_cast<RequestItem>(image + request),
        reinterpret_cast<SetTransform>(image + transform), image + manager, image + world,
        image + 0x22c9c10, image + LegacyOutfits::PlayerVtableRva,
        reinterpret_cast<const std::uint32_t*>(image + 0x2ab1a6c)};
}

inline std::mutex pendingMutex;
inline std::unordered_map<std::uintptr_t, Matrix> pendingSpawns;
inline std::uintptr_t nextSpawnId = 1;

inline void SceneChanged() {
    std::lock_guard lock(pendingMutex);
    pendingSpawns.clear();
    lastSpawn.store(0);
}

inline void OnLoaded(void* receiver, std::uint32_t, EntityRef& handle) {
    Matrix transform{};
    {
        std::lock_guard lock(pendingMutex);
        const auto key = reinterpret_cast<std::uintptr_t>(receiver);
        const auto request = pendingSpawns.find(key);
        if (request == pendingSpawns.end())
            return;
        transform = request->second;
        pendingSpawns.erase(request);
    }
    auto* item = handle.entity ? binding.queryInterface(&handle.entity, binding.itemType) : nullptr;
    if (!item) {
        lastSpawn.store(-1);
        return;
    }
    using GetSpatial = EntityRef* (*)(void*, EntityRef*);
    using SetPhysics = void (*)(void*, bool);
    const auto* vtable = Read<const std::uint8_t*>(item, 0);
    const auto getSpatial = Read<GetSpatial>(vtable, 0x278);
    const auto setPhysics = Read<SetPhysics>(vtable, 0x1a8);
    EntityRef spatialResult{};
    const auto* spatial = getSpatial(item, &spatialResult);
    if (!spatial || !spatial->component) {
        lastSpawn.store(-1);
        return;
    }
    // Same editor transform and physics operations used by the stock spawner.
    setPhysics(item, false);
    binding.setWorldTransform(spatial->component, transform);
    setPhysics(item, true);
    handle.entity = nullptr;
    lastSpawn.store(2);
}

inline bool Queue(void* player, const LegacyInventory::Guid& item) {
    if (!binding.request || !player || Read<const void*>(player, 0) != binding.playerVtable)
        return false;
    Matrix transform{};
    binding.getPlayerTransform(player, &transform);
    auto& matrix = transform.axis;
    if (!std::isfinite(matrix[3][0]) || !std::isfinite(matrix[3][1]) || !std::isfinite(matrix[3][2])
        || matrix[3][3] != 1.0f)
        return false;
    for (int coordinate = 0; coordinate < 3; ++coordinate)
        matrix[3][coordinate] -= 0.6f * matrix[1][coordinate];
    matrix[3][2] += 0.25f;

    const auto getEntity = Read<GetEntity>(binding.playerVtable, 0x28);
    void* owner = nullptr;
    void* extra = nullptr;
    getEntity(player, &owner);
    if (!owner)
        return false;
    auto* contextOwner = owner;
    const auto context = binding.getResourceContext(binding.entityManager, &contextOwner, 2, false);
    std::uintptr_t spawnId;
    {
        std::lock_guard lock(pendingMutex);
        if (pendingSpawns.size() >= 32)
            return false;
        spawnId = nextSpawnId++;
        pendingSpawns.emplace(spawnId, transform);
        lastSpawn.store(1);
    }
    const Delegate callback{&OnLoaded, 0, 0, reinterpret_cast<void*>(spawnId)};
    const auto ticket = binding.request(binding.world, item, callback, context, false, owner, extra);
    if (ticket == *binding.invalidTicket) {
        std::lock_guard lock(pendingMutex);
        pendingSpawns.erase(spawnId);
        return false;
    }
    return true;
}
}
