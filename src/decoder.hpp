// Поиск значка «красный декодер» на снимке экрана (не зависит от Windows).
// Сравнивается форма красного пятна, поэтому размер значка (разрешение, масштаб) может быть другим.
#pragma once
#include <cstdint>
#include <vector>

namespace decoder {

static const int TW = 24, TH = 13;
static const char* const SHAPE[TH] = {
    ".................#......",
    "...##.........#####.....",
    "..#..##....#########....",
    "..#...#####....######...",
    "..#..###........######..",
    ".#...##.#......########.",
    "##...####..############.",
    "##...##.################",
    "#.....##################",
    "#......####.##########..",
    ".......####.#######.....",
    "........#########.......",
    ".........#####..........",
};

inline bool red(const uint8_t* p) {  // BGRA
    return p[2] > 150 && p[2] - p[1] > 70 && p[2] - p[0] > 70;
}

// доля точек a, рядом с которыми (не дальше 1) есть точка b
inline double cover(const bool (&a)[TH][TW], const bool (&b)[TH][TW]) {
    int all = 0, hit = 0;
    for (int y = 0; y < TH; ++y)
        for (int x = 0; x < TW; ++x) {
            if (!a[y][x]) continue;
            ++all;
            bool found = false;
            for (int j = y - 1; j <= y + 1; ++j)
                for (int i = x - 1; i <= x + 1; ++i)
                    if (i >= 0 && i < TW && j >= 0 && j < TH && b[j][i]) found = true;
            hit += found;
        }
    return all ? double(hit) / all : 0;
}

// true — значок есть; fx, fy — его центр на снимке
inline bool find(const uint8_t* bgra, int w, int h, int& fx, int& fy, int& width) {
    std::vector<uint8_t> mask(size_t(w) * h);
    for (size_t n = 0; n < mask.size(); ++n) mask[n] = red(bgra + n * 4);
    bool shape[TH][TW];
    for (int y = 0; y < TH; ++y)
        for (int x = 0; x < TW; ++x) shape[y][x] = SHAPE[y][x] == '#';
    std::vector<int> stack, blob;
    for (int start = 0; start < w * h; ++start) {
        if (mask[start] != 1) continue;
        stack.assign(1, start);
        blob.clear();
        mask[start] = 2;
        int x0 = w, x1 = 0, y0 = h, y1 = 0;
        while (!stack.empty()) {
            int n = stack.back(), x = n % w, y = n / w;
            stack.pop_back();
            blob.push_back(n);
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
        if (bw < 16 || bw > 90) continue;
        double aspect = double(bw) / bh, fill = double(blob.size()) / (bw * bh);
        if (aspect < 1.5 || aspect > 2.3 || fill < 0.33 || fill > 0.65) continue;
        // приводим пятно к размеру образца
        std::vector<uint8_t> own(size_t(bw) * bh);
        for (int n : blob) own[size_t(n / w - y0) * bw + (n % w - x0)] = 1;
        bool got[TH][TW];
        for (int y = 0; y < TH; ++y)
            for (int x = 0; x < TW; ++x)
                got[y][x] = own[size_t((2 * y + 1) * bh / (2 * TH)) * bw + (2 * x + 1) * bw / (2 * TW)] != 0;
        if (cover(shape, got) >= 0.88 && cover(got, shape) >= 0.88) {
            fx = (x0 + x1) / 2;
            fy = (y0 + y1) / 2;
            width = bw;
            return true;
        }
    }
    return false;
}

}  // namespace decoder
