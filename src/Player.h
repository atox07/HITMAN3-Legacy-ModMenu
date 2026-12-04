// SPDX-License-Identifier: GPL-3.0-only
#pragma once

namespace Player {
bool Start();
void Stop();
void Update(float delta, bool controls, bool freecam);
bool WithCurrent(void (*action)(void*, void*), void* context);
int InvincibilityState();
void RequestInvincibility(bool enabled);
int InfiniteAmmoState();
void RequestInfiniteAmmo(bool enabled);
int NoclipState();
void RequestNoclip(bool enabled);
}
