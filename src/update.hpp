// Автообновление из GitHub Releases.
#pragma once
#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <cstdio>
#include <string>
#include <vector>

#ifndef APP_VERSION
#define APP_VERSION "0.0.0"
#endif
#ifndef APP_REPO
#define APP_REPO ""
#endif

namespace update {

inline std::wstring exePath() {
    wchar_t buf[32768];
    GetModuleFileNameW(nullptr, buf, 32768);
    return buf;
}

inline bool download(const std::wstring& path, std::string& out) {
    bool ok = false;
    HINTERNET s = WinHttpOpen(L"scanner-updater", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, nullptr, nullptr, 0);
    if (!s) return false;
    WinHttpSetTimeouts(s, 4000, 4000, 5000, 15000);
    HINTERNET c = WinHttpConnect(s, L"github.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", path.c_str(), nullptr, nullptr, nullptr,
                                         WINHTTP_FLAG_SECURE) : nullptr;
    if (r && WinHttpSendRequest(r, nullptr, 0, nullptr, 0, 0, 0) && WinHttpReceiveResponse(r, nullptr)) {
        DWORD status = 0, len = sizeof(status), got = 0;
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr,
                            &status, &len, nullptr);
        if (status == 200) {
            std::vector<char> buf(65536);
            out.clear();
            while ((ok = WinHttpReadData(r, buf.data(), DWORD(buf.size()), &got)) && got)
                out.append(buf.data(), got);
        }
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    WinHttpCloseHandle(s);
    return ok;
}

inline std::string sha256(const std::string& data) {
    unsigned char hash[32] = {};
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return "";
    auto status = BCryptHash(alg, nullptr, 0, (PUCHAR)data.data(), ULONG(data.size()), hash, 32);
    BCryptCloseAlgorithmProvider(alg, 0);
    if (status != 0) return "";
    char hex[65] = {};
    for (int i = 0; i < 32; ++i) snprintf(hex + i * 2, 3, "%02x", hash[i]);
    return hex;
}

inline bool newer(const std::string& remote, const std::string& local) {
    int a[3] = {}, b[3] = {};
    if (sscanf(remote.c_str(), "%d.%d.%d", &a[0], &a[1], &a[2]) != 3) return false;
    sscanf(local.c_str(), "%d.%d.%d", &b[0], &b[1], &b[2]);
    for (int i = 0; i < 3; ++i)
        if (a[i] != b[i]) return a[i] > b[i];
    return false;
}

// Запуск обновлённого exe; cmd — командная строка целиком.
inline bool restart(std::wstring cmd) {
    STARTUPINFOW si = {sizeof(si)};
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(exePath().c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
        return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

// Скачивает новую версию и подменяет exe. true — нужно перезапуститься.
inline bool apply() {
    std::wstring self = exePath(), old = self + L".old";
    DeleteFileW(old.c_str());  // остаток прошлого обновления
    std::string repo = APP_REPO;
    if (repo.empty()) return false;
    std::wstring base = L"/" + std::wstring(repo.begin(), repo.end()) + L"/releases/";

    std::string info;
    if (!download(base + L"latest/download/version.txt", info)) return false;
    char ver[32] = {}, hash[65] = {};
    if (sscanf(info.c_str(), "%31s %64s", ver, hash) != 2 || !newer(ver, APP_VERSION)) return false;

    std::string v = ver, exe;
    if (!download(base + L"download/v" + std::wstring(v.begin(), v.end()) + L"/scanner.exe", exe) ||
        sha256(exe) != hash)
        return false;

    std::wstring tmp = self + L".new";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    bool ok = WriteFile(f, exe.data(), DWORD(exe.size()), &written, nullptr) && written == exe.size();
    CloseHandle(f);
    // запущенный exe нельзя перезаписать, но можно переименовать
    if (!ok || !MoveFileW(self.c_str(), old.c_str())) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    if (!MoveFileW(tmp.c_str(), self.c_str())) {
        MoveFileW(old.c_str(), self.c_str());
        return false;
    }
    return true;
}

}  // namespace update
