// SPDX-License-Identifier: GPL-3.0-only
#pragma once

namespace Player {
bool Start();
void Stop();
void Update();
int InvincibilityState();
void RequestInvincibility(bool enabled);
int InfiniteAmmoState();
void RequestInfiniteAmmo(bool enabled);
}
