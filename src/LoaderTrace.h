// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <Windows.h>
#include <cstdio>

inline void TraceLoader(const char* message, const char* detail = "",
    DWORD error = ERROR_SUCCESS, bool reset = false) noexcept {
    constexpr wchar_t name[] = L"HITMAN3-LegacyLoader.log";
    wchar_t path[MAX_PATH]{};
    const DWORD length = GetTempPathW(MAX_PATH, path);
    if (!length || length + sizeof(name) / sizeof(*name) > MAX_PATH)
        return;

    for (size_t i = 0; i < sizeof(name) / sizeof(*name); ++i)
        path[length + i] = name[i];

    HANDLE file = CreateFileW(path, reset ? GENERIC_WRITE : FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, reset ? CREATE_ALWAYS : OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return;

    char line[768]{};
    const int size = std::snprintf(line, sizeof(line), "[PID %lu] %s %s (Win32=%lu)\r\n",
        GetCurrentProcessId(), message, detail, error);
    if (size > 0 && static_cast<size_t>(size) < sizeof(line)) {
        DWORD written = 0;
        WriteFile(file, line, static_cast<DWORD>(size), &written, nullptr);
    }
    CloseHandle(file);
}
