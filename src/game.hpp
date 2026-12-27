// Работаем, только пока запущен процесс игры.
#pragma once
#include <tlhelp32.h>
#include <string>

namespace game {

inline bool running(const std::wstring& exe) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return true;
    PROCESSENTRY32W e = {};
    e.dwSize = sizeof(e);
    bool found = false;
    for (BOOL ok = Process32FirstW(snap, &e); ok && !found; ok = Process32NextW(snap, &e))
        found = lstrcmpiW(e.szExeFile, exe.c_str()) == 0;
    CloseHandle(snap);
    return found;
}

}  // namespace game
