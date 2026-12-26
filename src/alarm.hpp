// Поиск значка «базу атакуют» (красный квадрат, чёрный щит с домиком). Не зависит от Windows.
// Значок сравнивается с образцом после приведения к одному размеру, поэтому масштаб может быть другим.
#pragma once
#include <cstdint>
#include <vector>
#include "decoder.hpp"

namespace alarm {

static const int TW = 34, TH = 32;
// '#' красный, 'o' тёмный, '.' переходный край
static const char* const SHAPE[TH] = {
    "..##############################..",
    ".################################.",
    "##################################",
    "###############.oo.###############",
    "#############oooooooo#############",
    "##########.oooooooooooo.##########",
    "########.oooooooooooooooo.########",
    "######.oooooooooooooooooooo.######",
    "######oooooooooooooooooooooo######",
    "######oooooooooooooooooooooo######",
    "######ooooooooo####ooooooooo######",
    "######ooooooo########ooooooo######",
    "######ooooo############ooooo######",
    "######ooo.###############ooo######",
    "######oooo.############.oooo######",
    "######ooooo############ooooo######",
    "######ooooo############ooooo######",
    "######ooooo####oooo####ooooo######",
    "######.oooo####oooo####oooo.######",
    "#######oooo####oooo####oooo#######",
    "#######oooo####oooo####oooo#######",
    "########ooo####oooo####ooo########",
    "########.oooooooooooooooo.########",
    "#########oooooooooooooooo#########",
    "##########oooooooooooooo##########",
    "###########oooooooooooo###########",
    "############oooooooooo############",
    "#############.oooooo.#############",
    "###############.oo.###############",
    "##################################",
    ".################################.",
    "..##############################..",
};

inline bool dark(const uint8_t* p) { return p[0] < 110 && p[1] < 110 && p[2] < 110; }  // BGRA

// пятно x0..x0+bw, y0..y0+bh совпадает с образцом: и красное, и чёрный щит
inline bool matches(const uint8_t* bgra, int w, int x0, int y0, int bw, int bh) {
    int same = 0, darkAll = 0, darkHit = 0, total = 0;
    for (int y = 0; y < TH; ++y)
        for (int x = 0; x < TW; ++x) {
            char t = SHAPE[y][x];
            if (t == '.') continue;
            int sx = x0 + (2 * x + 1) * bw / (2 * TW), sy = y0 + (2 * y + 1) * bh / (2 * TH);
            const uint8_t* p = bgra + (size_t(sy) * w + sx) * 4;
            ++total;
            same += decoder::red(p) == (t == '#');
            if (t == 'o') {
                ++darkAll;
                darkHit += dark(p);
            }
        }
    return same >= total * 0.88 && darkHit >= darkAll * 0.80;
}

// width — ширина найденного значка (по ней считается масштаб интерфейса)
inline bool find(const uint8_t* bgra, int w, int h, int& width) {
    std::vector<uint8_t> mask(size_t(w) * h);
    for (size_t n = 0; n < mask.size(); ++n) mask[n] = decoder::red(bgra + n * 4);
    std::vector<int> stack;
    for (int start = 0; start < w * h; ++start) {
        if (mask[start] != 1) continue;
        stack.assign(1, start);
        mask[start] = 2;
        int x0 = w, x1 = 0, y0 = h, y1 = 0, size = 0;
        while (!stack.empty()) {
            int n = stack.back(), x = n % w, y = n / w;
            stack.pop_back();
            ++size;
            if (x < x0) x0 = x;
            if (x > x1) x1 = x;
            if (y < y0) y0 = y;
            if (y > y1) y1 = y;
            for (int j = y - 1; j <= y + 1; ++j)
                for (int i = x - 1; i <= x + 1; ++i)
                    if (i >= 0 && i < w && j >= 0 && j < h && mask[j * w + i] == 1) {
                        mask[j * w + i] = 2;
                        stack.push_back(j * w + i);
                    }
        }
        int bw = x1 - x0 + 1, bh = y1 - y0 + 1;
        if (bw < 20 || bw > 140) continue;
        double aspect = double(bw) / bh, fill = double(size) / (bw * bh);
        if (aspect < 0.9 || aspect > 1.25 || fill < 0.4 || fill > 0.8) continue;
        if (matches(bgra, w, x0, y0, bw, bh)) {
            width = bw;
            return true;
        }
    }
    return false;
}

}  // namespace alarm
