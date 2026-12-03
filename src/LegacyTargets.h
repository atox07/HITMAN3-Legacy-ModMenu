// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "hitman-outfit-bindings.hpp"

#include <array>
#include <initializer_list>

namespace LegacyTargets {
using LegacyOutfits::Read;
using ActorRef = LegacyOutfits::EntityRef;
using RepositoryId = std::array<std::uint8_t, 16>;

enum class Result {
    Idle,
    Pending,
    Added,
    AlreadyTarget,
    ActorUnavailable,
    NoRepositoryId,
    ContractUnavailable,
    ObjectiveRejected
};

struct Binding {
    using QueryActorIdentity = const void* (*)(const ActorRef*, const void*);
    using GenerateId = RepositoryId* (*)(RepositoryId*);
    using CreateObjective = void* (*)(const RepositoryId*, ActorRef*);
    using RegisterObjective = void (*)(void*, void*);

    void* manager = nullptr;
    const void* managerVtable = nullptr;
    const void* identityType = nullptr;
    QueryActorIdentity queryIdentity = nullptr;
    GenerateId generateId = nullptr;
    CreateObjective createObjective = nullptr;
    RegisterObjective registerObjective = nullptr;
};

inline Binding Bind(std::uint8_t* image, std::size_t size) {
    constexpr std::size_t manager = 0x2a9e040;
    constexpr std::size_t managerVtable = 0x18e3c08;
    constexpr std::size_t actorIdentityType = 0x2a7a408;
    constexpr std::size_t queryIdentity = 0xc052d0;
    constexpr std::size_t generateId = 0x0cc970;
    constexpr std::size_t createObjective = 0x659940;
    constexpr std::size_t registerObjective = 0x77f7c0;
    if (!image || size <= manager + 0x800)
        return {};

    const auto matches = [image](std::size_t rva, std::initializer_list<std::uint8_t> bytes) {
        return std::memcmp(image + rva, bytes.begin(), bytes.size()) == 0;
    };
    if (!matches(queryIdentity, {0x48, 0x8b, 0x09, 0x48, 0x85, 0xc9, 0x75, 0x03, 0x33, 0xc0, 0xc3})
        || !matches(generateId, {0x48, 0x89, 0x5c, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18,
            0x48, 0x89, 0x7c, 0x24, 0x20, 0x41, 0x56})
        || !matches(createObjective, {0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x18,
            0x55, 0x57, 0x41, 0x56})
        || !matches(registerObjective, {0x48, 0x89, 0x54, 0x24, 0x10, 0x53, 0x48, 0x83, 0xec, 0x20,
            0x48, 0x8b, 0xd9})
        || !matches(0x66a81a, {0xe8, 0x21, 0xf1, 0xfe, 0xff, 0x48, 0x8b, 0xd0, 0x48, 0x8d,
            0x0d, 0x17, 0x38, 0x43, 0x02, 0xe8, 0x92, 0x4f, 0x11, 0x00}))
        return {};

    return {image + manager, image + managerVtable, image + actorIdentityType,
        reinterpret_cast<Binding::QueryActorIdentity>(image + queryIdentity),
        reinterpret_cast<Binding::GenerateId>(image + generateId),
        reinterpret_cast<Binding::CreateObjective>(image + createObjective),
        reinterpret_cast<Binding::RegisterObjective>(image + registerObjective)};
}

inline bool IsTarget(const Binding& binding, const RepositoryId& id) {
    // The native registration routine rebuilds this array of target IDs from
    // the active objectives. Each entry is a 16-byte ID plus 8 bytes of flags and padding.
    constexpr std::size_t targetCache = 0x620;
    constexpr std::size_t stride = 0x18;
    const auto* entries = static_cast<const std::uint8_t*>(binding.manager) + targetCache;
    const auto capacity = Read<std::uint64_t>(entries, 16);
    if (capacity & LegacyOutfits::InlineArray)
        return (capacity & 0xff) == 1 && Read<RepositoryId>(entries, 0) == id;
    const auto first = Read<std::uintptr_t>(entries, 0);
    const auto last = Read<std::uintptr_t>(entries, 8);
    if (!first || last < first || (last - first) % stride || (last - first) / stride > 65536)
        return false;
    for (auto entry = first; entry < last; entry += stride) {
        if (Read<RepositoryId>(reinterpret_cast<const void*>(entry), 0) == id)
            return true;
    }
    return false;
}

inline Result Add(const Binding& binding, ActorRef actor) {
    if (!binding.manager || Read<const void*>(binding.manager, 0) != binding.managerVtable)
        return Result::ContractUnavailable;
    if (!actor.entity || !actor.component)
        return Result::ActorUnavailable;
    const auto* identity = binding.queryIdentity(&actor, binding.identityType);
    if (!identity)
        return Result::NoRepositoryId;
    const auto id = Read<RepositoryId>(identity, 0x18);
    if (id == RepositoryId{})
        return Result::NoRepositoryId;
    if (IsTarget(binding, id))
        return Result::AlreadyTarget;

    RepositoryId objectiveId{};
    binding.generateId(&objectiveId);
    // The engine creates an objective keyed to the actor's Kill event. It owns
    // the objective once it has been added to the active contract.
    auto* objective = binding.createObjective(&objectiveId, &actor);
    if (!objective)
        return Result::ObjectiveRejected;
    binding.registerObjective(binding.manager, objective);
    return IsTarget(binding, id) ? Result::Added : Result::ObjectiveRejected;
}
}
