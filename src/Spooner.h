// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "SpoonerMath.h"
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>

namespace Spooner {
struct Ref {
    void* entity = nullptr;
    void* spatial = nullptr;
};

struct NpcSelection {
    void* entity = nullptr;
    void* actor = nullptr;
    unsigned index = 0;
    char name[96]{};
};

class Editor {
public:
    bool Bind(std::uint8_t* image, std::size_t size);
    void Update(float delta, bool missionReady, bool menuVisible);
    void Reset();
    bool CapturesMovement();
    std::optional<NpcSelection> Draw();
    bool SelectNpc(void* entity, void* actor, unsigned index);

private:
    enum class Status { Idle, Ready, CameraUnavailable, NoObject, Selected };
    enum class Operation { Move, Rotate };

    struct Input {
        bool enabled = false;
        bool deselect = false;
        bool undo = false;
        float yaw = 0;
        float pitch = 0;
        Vec3 movement{};
        bool fast = false;
        std::optional<Vec3> pick;
        std::optional<Matrix> transform;
    };

    struct Snapshot {
        Matrix camera{};
        Matrix projection{};
        Matrix object{};
        bool active = false;
        bool selected = false;
        bool canUndo = false;
        std::optional<NpcSelection> npc;
        Status status = Status::Idle;
    };

    bool StartCamera();
    void StopCamera();
    bool Pick(const Vec3& normalized);
    bool SetSelection(Ref selection, std::optional<NpcSelection> npc);
    void* ResolveSelection() const;

    std::mutex mutex_;
    Input input_;
    Snapshot snapshot_;
    std::uint8_t* image_ = nullptr;
    Ref destination_;
    Ref selection_;
    std::optional<NpcSelection> selectedNpc_;
    void* freeCamera_ = nullptr;
    void* cameraSource_ = nullptr;
    void* originalSource_ = nullptr;
    Matrix camera_{};
    Matrix originalObject_{};
    Operation operation_ = Operation::Move;
    bool localAxes_ = false;
    bool undoAvailable_ = false;
};
}
