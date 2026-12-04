// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <Windows.h>

namespace Overlay {
using Draw = void (*)(void*);
bool Start(Draw draw, void* context);
void Stop();
bool GameInputAvailable();
bool IsOpen();
bool Input(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
}
