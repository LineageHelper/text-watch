// Вебхук подставляется при сборке из секрета GitHub и хранится в exe в зашифрованном виде.
// Это защита от случайного взгляда, а не от целенаправленного извлечения.
#pragma once
#include <string>

#ifndef APP_WEBHOOK
#define APP_WEBHOOK ""
#endif

namespace hook {

template <size_t N>
struct Hidden {
    char data[N];
    constexpr Hidden(const char (&s)[N]) : data{} {
        for (size_t i = 0; i < N; ++i) data[i] = char(s[i] ^ char(0x5A + i % 31));
    }
    std::wstring open() const {
        std::wstring out;
        for (size_t i = 0; i + 1 < N; ++i) out += wchar_t(static_cast<unsigned char>(data[i] ^ char(0x5A + i % 31)));
        return out;
    }
};

inline constexpr Hidden url{APP_WEBHOOK};

}  // namespace hook
