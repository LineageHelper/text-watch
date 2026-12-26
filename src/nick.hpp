// Ник того, кого рейдят: плашка с длинной полоской слева от значка декодера.
#pragma once
#include <string>
#include "core.hpp"

namespace nick {

struct Box { int x, y, w, h; };

// Где стоит ник относительно центра значка; k = ширина найденного значка / 24.
inline Box area(int fx, int fy, double k) {
    return {fx - int(440 * k), fy - int(26 * k), int(260 * k), int(24 * k)};
}

// Белые буквы -> чёрные на белом, с увеличением: так ник читается на любом фоне.
inline core::Gray prepare(const uint8_t* bgra, int w, int h) {
    const int s = 4;
    auto big = core::upscale(bgra, w, h, s);
    core::Gray out(w * s, h * s);
    for (size_t n = 0; n < out.px.size(); ++n) {
        int light = (299 * big[n * 4 + 2] + 587 * big[n * 4 + 1] + 114 * big[n * 4]) / 1000;
        out.px[n] = light > 185 ? 0 : 255;
    }
    return core::pad(out);
}

// Своя плашка стоит в левом нижнем углу экрана. Берём только диапазон её ника (чужие плашки выше
// в него не попадают), цвет и длина полоски значения не имеют. k = ширина значка атаки / 34.
inline Box own(int screenH, double k) {
    return {int(54 * k), screenH - int(118 * k), int(220 * k), int(50 * k)};
}

// Из прочитанного берём самое длинное «слово»: корона и значки дают короткий мусор.
inline std::wstring clean(const std::wstring& text) {
    std::wstring best, cur;
    for (size_t i = 0; i <= text.size(); ++i) {
        wchar_t c = i < text.size() ? text[i] : L' ';
        bool ok = (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
                  (c >= 0x400 && c <= 0x45F) || c == L'_' || c == L'-';
        if (ok) cur += c;
        else {
            if (cur.size() > best.size()) best = cur;
            cur.clear();
        }
    }
    return best.size() >= 3 ? best : L"";
}

}  // namespace nick
