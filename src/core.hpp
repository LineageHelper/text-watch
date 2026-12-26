// Обработка картинки и нечёткий поиск фраз (не зависит от Windows).
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace core {

struct Gray {
    int w = 0, h = 0;
    std::vector<uint8_t> px;
    Gray(int w_, int h_) : w(w_), h(h_), px(size_t(w_) * h_, 255) {}
};

inline float lanczos(float x) {
    x = std::fabs(x);
    if (x < 1e-5f) return 1;
    if (x >= 3) return 0;
    const float p = 3.14159265f * x;
    return 3 * std::sin(p) * std::sin(p / 3) / (p * p);
}

// Увеличение BGRA-картинки (фильтр Ланцоша, по строкам и по столбцам).
inline std::vector<uint8_t> upscale(const uint8_t* src, int w, int h, int k) {
    const int W = w * k, H = h * k;
    auto pass = [k](const uint8_t* in, uint8_t* out, int len, int lines, size_t inStep, size_t inLine,
                    size_t outStep, size_t outLine) {
        for (int x = 0; x < len * k; ++x) {
            float center = (x + 0.5f) / k - 0.5f, weight[6], total = 0;
            int first = int(std::floor(center)) - 2;
            for (int i = 0; i < 6; ++i) total += weight[i] = lanczos(center - (first + i));
            for (int y = 0; y < lines; ++y)
                for (int c = 0; c < 3; ++c) {
                    float sum = 0;
                    for (int i = 0; i < 6; ++i)
                        sum += weight[i] * in[y * inLine + std::clamp(first + i, 0, len - 1) * inStep + c];
                    out[y * outLine + x * outStep + c] = uint8_t(std::clamp(sum / total + 0.5f, 0.f, 255.f));
                }
        }
    };
    std::vector<uint8_t> wide(size_t(W) * h * 4), out(size_t(W) * H * 4);
    pass(src, wide.data(), w, h, 4, size_t(w) * 4, 4, size_t(W) * 4);      // по ширине
    pass(wide.data(), out.data(), h, W, size_t(W) * 4, 4, size_t(W) * 4, 4);  // по высоте
    return out;
}

inline Gray pad(const Gray& g, int b = 20) {
    Gray out(g.w + 2 * b, g.h + 2 * b);
    for (int y = 0; y < g.h; ++y)
        std::copy_n(&g.px[size_t(y) * g.w], g.w, &out.px[size_t(y + b) * out.w + b]);
    return out;
}

inline Gray blur(const Gray& g) {
    Gray out = g;
    for (int y = 1; y < g.h - 1; ++y)
        for (int x = 1; x < g.w - 1; ++x) {
            int s = 0;
            for (int j = -1; j <= 1; ++j)
                for (int i = -1; i <= 1; ++i)
                    s += g.px[size_t(y + j) * g.w + x + i] * (2 - std::abs(i)) * (2 - std::abs(j));
            out.px[size_t(y) * g.w + x] = uint8_t(s / 16);
        }
    return out;
}

// Три варианта: два для жёлто-зелёного текста и один для любого.
inline std::vector<Gray> prepare(const uint8_t* bgra, int w, int h) {
    const int k = 4;
    auto big = upscale(bgra, w, h, k);
    Gray soft(w * k, h * k), strict(w * k, h * k), gray(w * k, h * k);
    for (size_t n = 0; n < soft.px.size(); ++n) {
        int b = big[n * 4], g = big[n * 4 + 1], r = big[n * 4 + 2];
        int mx = std::max({r, g, b}), mn = std::min({r, g, b}), d = mx - mn;
        float hue = 0;  // в градусах
        if (d) {
            if (mx == r) hue = 60.f * (g - b) / d;
            else if (mx == g) hue = 60.f * (b - r) / d + 120;
            else hue = 60.f * (r - g) / d + 240;
            if (hue < 0) hue += 360;
        }
        // цветность (насыщенность * яркость) равна разнице каналов
        int color = (hue > 25 && hue < 127) ? d : 0;
        soft.px[n] = uint8_t(255 - std::clamp((color - 50) * 4, 0, 255));
        strict.px[n] = uint8_t(255 - std::clamp((color - 80) * 4, 0, 255));
        gray.px[n] = uint8_t(255 - (299 * r + 587 * g + 114 * b) / 1000);
    }
    return {pad(soft), pad(blur(strict)), pad(gray)};
}

// Нижний регистр, только буквы и цифры, похожая латиница заменяется на кириллицу.
inline std::wstring normalize(const std::wstring& s) {
    const std::wstring lat = L"aeopcxykmtbh", cyr = L"аеорсхукмтвн";
    std::wstring out;
    for (wchar_t c : s) {
        if (c >= L'A' && c <= L'Z') c += 32;
        else if (c >= 0x410 && c <= 0x42F) c += 32;
        else if (c >= 0x400 && c <= 0x40F) c += 80;
        if (c == L'ё') c = L'е';
        if (auto p = lat.find(c); p != std::wstring::npos) c = cyr[p];
        bool word = (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'z') || (c >= 0x430 && c <= 0x45F) ||
                    c == L'і' || c == L'ї' || c == L'є' || c == L'ґ';
        if (word) out += c;
        else if (!out.empty() && out.back() != L' ') out += L' ';
    }
    if (!out.empty() && out.back() == L' ') out.pop_back();
    return out;
}

inline double similarity(const std::wstring& a, const std::wstring& b) {
    std::vector<int> row(b.size() + 1, 0);
    for (wchar_t ca : a) {
        int diag = 0;
        for (size_t j = 1; j <= b.size(); ++j) {
            int up = row[j];
            row[j] = ca == b[j - 1] ? diag + 1 : std::max(row[j], row[j - 1]);
            diag = up;
        }
    }
    return 2.0 * row[b.size()] / double(a.size() + b.size());
}

inline bool contains(const std::wstring& text, const std::wstring& phrase) {
    std::wstring t = normalize(text), p = normalize(phrase);
    if (p.empty()) return false;
    if (t.find(p) != std::wstring::npos) return true;
    size_t n = p.size();
    if (n < 5) return false;
    for (size_t size = n - 1; size <= n + 1; ++size)
        for (size_t i = 0; i == 0 || i + size <= t.size(); ++i)
            if (similarity(p, t.substr(i, size)) >= 0.75) return true;
    return false;
}

}  // namespace core
