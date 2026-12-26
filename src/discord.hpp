// Отправка находки в Discord через вебхук: фразы + снимок области (PNG).
#pragma once
#include <windows.h>
#include <winhttp.h>
#include <objidl.h>
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>
namespace Gdiplus {
using std::max;
using std::min;
}
#include <gdiplus.h>

namespace discord {

inline std::string png(std::vector<uint8_t>& bgra, int w, int h) {
    static const CLSID encoder = {0x557cf406, 0x1a04, 0x11d3, {0x9a, 0x73, 0x00, 0x00, 0xf8, 0x1e, 0xf3, 0x2e}};
    std::string out;
    IStream* stream = nullptr;
    if (CreateStreamOnHGlobal(nullptr, TRUE, &stream) != S_OK) return out;
    {
        Gdiplus::Bitmap bmp(w, h, w * 4, PixelFormat32bppRGB, bgra.data());
        if (bmp.Save(stream, &encoder, nullptr) == Gdiplus::Ok) {
            STATSTG st = {};
            stream->Stat(&st, STATFLAG_NONAME);
            out.resize(size_t(st.cbSize.QuadPart));
            LARGE_INTEGER zero = {};
            stream->Seek(zero, STREAM_SEEK_SET, nullptr);
            ULONG got = 0;
            stream->Read(out.data(), ULONG(out.size()), &got);
            out.resize(got);
        }
    }
    stream->Release();
    return out;
}

inline std::string escape(const std::string& s) {
    std::string out;
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') out += '\\', out += char(c);
        else if (c < 0x20) {
            char buf[8];
            snprintf(buf, sizeof(buf), "\\u%04x", c);
            out += buf;
        } else out += char(c);
    }
    return out;
}

// url: https://discord.com/api/webhooks/...   content: UTF-8
inline bool send(const std::wstring& url, const std::string& content, const std::string& image) {
    const std::wstring prefix = L"https://discord.com/api/webhooks/";
    if (url.rfind(prefix, 0) != 0) return false;
    std::wstring path = url.substr(wcslen(L"https://discord.com"));

    const std::string mark = "----textwatch7f3a9c";
    std::string body = "--" + mark +
                       "\r\nContent-Disposition: form-data; name=\"payload_json\"\r\n"
                       "Content-Type: application/json\r\n\r\n{\"content\":\"" +
                       escape(content) + "\",\"allowed_mentions\":{\"parse\":[]}}\r\n";
    if (!image.empty())
        body += "--" + mark +
                "\r\nContent-Disposition: form-data; name=\"files[0]\"; filename=\"shot.png\"\r\n"
                "Content-Type: image/png\r\n\r\n" + image + "\r\n";
    body += "--" + mark + "--\r\n";
    std::wstring header = L"Content-Type: multipart/form-data; boundary=" + std::wstring(mark.begin(), mark.end());

    bool ok = false;
    HINTERNET s = WinHttpOpen(L"text-watch", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, nullptr, nullptr, 0);
    if (!s) return false;
    WinHttpSetTimeouts(s, 4000, 4000, 5000, 5000);
    HINTERNET c = WinHttpConnect(s, L"discord.com", INTERNET_DEFAULT_HTTPS_PORT, 0);
    HINTERNET r = c ? WinHttpOpenRequest(c, L"POST", path.c_str(), nullptr, nullptr, nullptr,
                                         WINHTTP_FLAG_SECURE) : nullptr;
    if (r && WinHttpSendRequest(r, header.c_str(), DWORD(-1), body.data(), DWORD(body.size()),
                                DWORD(body.size()), 0) &&
        WinHttpReceiveResponse(r, nullptr)) {
        DWORD status = 0, len = sizeof(status);
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr,
                            &status, &len, nullptr);
        ok = status >= 200 && status < 300;
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    WinHttpCloseHandle(s);
    return ok;
}

}  // namespace discord
