// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "hitman-outfit-bindings.hpp"
#include "SpoonerMath.h"
#include "hitman-inventory-bindings.hpp"

namespace LegacyCombat {
using LegacyOutfits::EntityRef;

struct SpawnResult {
    enum class State { Loading, Ready, Failed };
    State state;
    EntityRef guard{};
};

class Control {
public:
    bool Bind(std::uint8_t* image, std::size_t size);
    bool CanSpawn() const { return spawnAvailable_; }
    void Reset();

    void* PlayerEntity(void* player) const;
    bool HasWeapon(void* actor) const;
    bool Arm(void* actor) const;
    bool Attack(void* actor, void* target) const;
    bool TargetsForCombat(void* actor, void* target) const;
    bool Follow(void* guard, void* player) const;
    void StopAttack(void* guard, void* target) const;
    int Role(void* actor) const;
    void StopFollow(void* guard, void* player, int previousRole) const;
    SpawnResult Spawn(void* source, void* player, unsigned position);

private:
    enum class Goal : int { Kill = 0, Entourage = 29 };
    bool Assign(void* actor, void* target, Goal goal) const;
    void Remove(void* actor, void* target, Goal goal) const;
    bool IsActor(void* actor) const;
    void* Inventory(void* actor) const;
    void* Knowledge(void* actor) const;

    std::uint8_t* image_ = nullptr;
    bool spawnAvailable_ = false;
    struct Resource { int index = -1; int padding = 0; };
    Resource actorTemplate_;
};
}
