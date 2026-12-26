#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <tesseract/baseapi.h>

#include <atomic>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <thread>

#include "core.hpp"
#include "decoder.hpp"
#include "alarm.hpp"
#include "nick.hpp"
#include "discord.hpp"
#include "hook.hpp"
#include "update.hpp"
#include "faq.hpp"
#include <uxtheme.h>

enum { ID_SELECT = 1, ID_START, ID_EDIT, ID_AUTORUN, ID_OPEN, ID_EXIT, ID_DECODER, ID_FAQ, ID_FAQTEXT, ID_TEST, ID_TEST_PHRASE, ID_TEST_ALARM, ID_TEST_DECODER };
enum { WM_FAIL = WM_APP + 1, WM_TRAY, WM_SHOWME, WM_UPDATED };
enum { TIMER_UPDATE = 1 };
static const UINT UPDATE_EVERY = 60 * 60 * 1000;  // проверка обновлений раз в час

static HWND g_main, g_edit, g_start;
static bool g_faq = false;  // открыта вкладка FAQ
static std::atomic<bool> g_sendFailed{false};  // последняя отправка в Discord не прошла
static RECT g_region = {};
static std::thread g_worker;
static std::atomic<bool> g_stop{false};
static POINT g_from, g_to;
static bool g_drag = false;

// оформление
static const COLORREF BG = RGB(15, 17, 26), PANEL = RGB(26, 29, 43), FIELD = RGB(19, 21, 32),
                      LINE = RGB(45, 49, 70), TEXT = RGB(236, 238, 246), MUTED = RGB(134, 141, 166),
                      ACCENT = RGB(124, 108, 255);
static HWND g_hover;
static int g_dpi = 96;
static HFONT g_font, g_bold, g_title, g_small;
static HBRUSH g_bgBrush, g_panelBrush, g_fieldBrush;
static bool g_autorun = false;
static bool g_decoder = true;  // следить за красным декодером
static HICON g_icon, g_smallIcon;
static UINT g_taskbarCreated;
static std::thread g_updater;
static std::atomic<bool> g_checking{false};
static std::wstring g_restart;  // чем перезапуститься после обновления

// значок в трее
static void tray(DWORD action) {
    NOTIFYICONDATAW n = {};
    n.cbSize = sizeof(n);
    n.hWnd = g_main;
    n.uID = 1;
    n.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    n.uCallbackMessage = WM_TRAY;
    n.hIcon = g_smallIcon;
    lstrcpynW(n.szTip, L"RR Raid Ping", 64);
    Shell_NotifyIconW(action, &n);
}

static void showMain() {
    ShowWindow(g_main, SW_SHOW);
    ShowWindow(g_main, SW_RESTORE);
    SetForegroundWindow(g_main);
}
static int S(int v) { return MulDiv(v, g_dpi, 96); }

static const wchar_t* RUN_KEY = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

static bool autorunEnabled() {
    return RegGetValueW(HKEY_CURRENT_USER, RUN_KEY, L"RRRaidPing", RRF_RT_REG_SZ, nullptr, nullptr, nullptr) ==
           ERROR_SUCCESS;
}

static bool setAutorun(bool on) {
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) return false;
    LONG res;
    if (on) {
        std::wstring cmd = L"\"" + update::exePath() + L"\" --tray";
        res = RegSetValueExW(key, L"RRRaidPing", 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()),
                             DWORD((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        res = RegDeleteValueW(key, L"RRRaidPing");
    }
    RegCloseKey(key);
    return res == ERROR_SUCCESS;
}


static std::wstring dataFile(const wchar_t* name) {
    std::wstring p = update::exePath();
    return p.substr(0, p.find_last_of(L"\\/") + 1) + name;
}

static std::wstring widen(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}

static std::string narrow(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

static std::wstring editText(HWND edit) {
    std::wstring s(GetWindowTextLengthW(edit) + 1, 0);
    s.resize(GetWindowTextW(edit, s.data(), int(s.size())));
    return s;
}

static void save() {
    std::ofstream(dataFile(L"region.txt").c_str())
        << g_region.left << ' ' << g_region.top << ' ' << g_region.right << ' ' << g_region.bottom;
    std::ofstream(dataFile(L"decoder.txt").c_str()) << int(g_decoder);
    std::ofstream(dataFile(L"phrases.txt").c_str(), std::ios::binary) << narrow(editText(g_edit));
}

static void load() {
    std::ifstream r(dataFile(L"region.txt").c_str());
    if (!(r >> g_region.left >> g_region.top >> g_region.right >> g_region.bottom)) g_region = {};
    int on = 1;
    if (std::ifstream(dataFile(L"decoder.txt").c_str()) >> on) g_decoder = on != 0;
    std::ifstream p(dataFile(L"phrases.txt").c_str(), std::ios::binary);
    std::stringstream ss;
    ss << p.rdbuf();
    std::wstring text = widen(ss.str());
    if (text.empty()) text = L"Претензия выиграла\r\nКонфликт начнется";
    SetWindowTextW(g_edit, text.c_str());
}

// Снимок области в BGRA.
static std::vector<uint8_t> grab(const RECT& r) {
    int w = r.right - r.left, h = r.bottom - r.top;
    std::vector<uint8_t> px(size_t(w) * h * 4);
    HDC screen = GetDC(nullptr), mem = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateCompatibleBitmap(screen, w, h);
    HGDIOBJ prev = SelectObject(mem, bmp);
    BOOL ok = BitBlt(mem, 0, 0, w, h, screen, r.left, r.top, SRCCOPY | CAPTUREBLT);
    SelectObject(mem, prev);
    BITMAPINFO bi = {};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB};
    if (!ok || !GetDIBits(mem, bmp, 0, h, px.data(), &bi, DIB_RGB_COLORS)) px.clear();
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    return px;
}

static void post(UINT msg, const std::wstring& s) {
    auto* copy = new std::wstring(s);
    if (!PostMessageW(g_main, msg, 0, LPARAM(copy))) delete copy;
}

// Ник читаем двумя моделями. Кириллицу берём, только если русская модель уверена: латинские ники
// она тоже «читает», но кириллицей и неуверенно.
static std::wstring readNick(tesseract::TessBaseAPI& rus, tesseract::TessBaseAPI* eng, const RECT& screen,
                             const nick::Box& box) {
    RECT r = {std::max(0, box.x), std::max(0, box.y), std::min(int(screen.right), box.x + box.w),
              std::min(int(screen.bottom), box.y + box.h)};
    if (r.right - r.left < 20 || r.bottom - r.top < 8) return L"";
    auto px = grab(r);
    if (px.empty()) return L"";
    auto img = nick::prepare(px.data(), r.right - r.left, r.bottom - r.top);
    std::wstring best;
    for (tesseract::TessBaseAPI* ocr : {eng, &rus}) {
        if (!ocr) continue;
        ocr->SetPageSegMode(tesseract::PSM_SINGLE_LINE);
        ocr->SetImage(img.px.data(), img.w, img.h, 1, img.w);
        ocr->SetSourceResolution(300);
        std::unique_ptr<char[]> out(ocr->GetUTF8Text());
        std::wstring name = nick::clean(out ? widen(out.get()) : L"");
        int conf = ocr->MeanTextConf();
        if (!name.empty() && (best.empty() || (ocr == &rus && conf >= 75))) best = name;
    }
    rus.SetPageSegMode(tesseract::PSM_SINGLE_BLOCK);
    return best;
}

// Очередь отправки: если Discord не принял сообщение, повторяем, а не теряем.
struct Pending {
    std::string message, image;
    int tries;
    ULONGLONG at;
};
static std::vector<Pending> g_queue;  // только поток сканирования

static void queue(const std::string& message, const std::string& image) {
    g_queue.push_back({message, image, 0, 0});
}

static void flush(const std::wstring& hook) {
    if (g_queue.empty() || GetTickCount64() < g_queue.front().at) return;
    Pending& p = g_queue.front();
    bool ok = discord::send(hook, p.message, p.image);
    if (g_sendFailed.exchange(!ok) == ok) InvalidateRect(g_main, nullptr, FALSE);
    if (ok || ++p.tries >= 5) g_queue.erase(g_queue.begin());
    else p.at = GetTickCount64() + 10000;
}

// Значок ищется на всём основном мониторе; в Discord уходит ник и кусок экрана с плашкой.
static void checkDecoder(tesseract::TessBaseAPI& rus, tesseract::TessBaseAPI* eng, const std::wstring& hook,
                         ULONGLONG& seen, ULONGLONG& sent) {
    RECT screen = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    auto px = grab(screen);
    int x = 0, y = 0, width = 0;
    if (px.empty() || !decoder::find(px.data(), screen.right, screen.bottom, x, y, width)) return;
    ULONGLONG now = GetTickCount64();
    bool appeared = !seen || now - seen > 30000;  // как у фраз: пропадал на 30 секунд
    seen = now;
    if (!appeared || (sent && now - sent < 60000) || hook.empty()) return;
    sent = now;
    double k = width / double(decoder::TW);
    std::wstring name = readNick(rus, eng, screen, nick::area(x, y, k));
    RECT around = {std::max(0, x - int(470 * k)), std::max(0, y - int(60 * k)),
                   std::min(int(screen.right), x + int(50 * k)), std::min(int(screen.bottom), y + int(45 * k))};
    auto crop = grab(around);
    std::string image;
    if (!crop.empty()) image = discord::png(crop, around.right - around.left, around.bottom - around.top);
    std::wstring message = name.empty() ? L"декодер (ник не прочитан)" : L"декодер: " + name;
    queue(narrow(message), image);
}

// Чья база: ник с нижней плашки в левом углу основного монитора.
static std::wstring ownNick(tesseract::TessBaseAPI& rus, tesseract::TessBaseAPI* eng, double k) {
    RECT screen = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    // до трёх снимков: фон под плашкой движется, и со второго раза текст может прочитаться
    for (int attempt = 0; attempt < 3 && !g_stop; ++attempt) {
        if (attempt) Sleep(400);
        std::wstring name = readNick(rus, eng, screen, nick::own(screen.bottom, k));
        if (!name.empty()) return name;
    }
    return L"";
}

static void scan(RECT region, std::vector<std::wstring> phrases, std::wstring hook, bool watchDecoder) {
    // русская модель лежит внутри exe
    HRSRC res = FindResourceW(nullptr, L"RUS", RT_RCDATA);
    const char* model = res ? static_cast<const char*>(LockResource(LoadResource(nullptr, res))) : nullptr;
    tesseract::TessBaseAPI ocr;
    if (!model || ocr.Init(model, int(SizeofResource(nullptr, res)), "rus", tesseract::OEM_LSTM_ONLY,
                           nullptr, 0, nullptr, nullptr, false, nullptr)) {
        post(WM_FAIL, L"Не удалось запустить распознавание");
        return;
    }
    ocr.SetPageSegMode(tesseract::PSM_SINGLE_BLOCK);
    // английская модель нужна для ников латиницей
    tesseract::TessBaseAPI latin;
    HRSRC engRes = FindResourceW(nullptr, L"ENG", RT_RCDATA);
    bool hasLatin = engRes && latin.Init(static_cast<const char*>(LockResource(LoadResource(nullptr, engRes))),
                                         int(SizeofResource(nullptr, engRes)), "eng", tesseract::OEM_LSTM_ONLY,
                                         nullptr, 0, nullptr, nullptr, false, nullptr) == 0;
    std::map<std::wstring, ULONGLONG> seen;  // когда фраза последний раз была на экране
    std::map<std::wstring, ULONGLONG> sent;  // когда её последний раз отправляли
    ULONGLONG decoderSeen = 0, decoderSent = 0;
    ULONGLONG alarmSeen = 0, alarmSent = 0;
    bool area = !IsRectEmpty(&region);
    ULONGLONG textAt = 0;  // когда текст распознавали в последний раз
    while (!g_stop) {
        flush(hook);
        if (watchDecoder) checkDecoder(ocr, hasLatin ? &latin : nullptr, hook, decoderSeen, decoderSent);
        auto px = area ? grab(region) : std::vector<uint8_t>();
        // значок атаки на базу в выбранной области
        int icon = 0;
        if (!px.empty() && alarm::find(px.data(), region.right - region.left, region.bottom - region.top, icon)) {
            ULONGLONG now = GetTickCount64();
            bool appeared = !alarmSeen || now - alarmSeen > 30000;  // как у фраз: пропадал на 30 секунд
            alarmSeen = now;
            if (appeared && (!alarmSent || now - alarmSent >= 60000) && !hook.empty()) {
                alarmSent = now;
                auto image = discord::png(px, region.right - region.left, region.bottom - region.top);
                std::wstring name = ownNick(ocr, hasLatin ? &latin : nullptr, icon / double(alarm::TW));
                std::wstring message = name.empty() ? L"базу атакуют! (ник не прочитан)" : L"базу атакуют: " + name;
                queue(narrow(message), image);
            }
        }
        // значки проверяются каждую секунду, а распознавание текста тяжёлое: раз в 15 секунд
        if (!px.empty() && !phrases.empty() && (!textAt || GetTickCount64() - textAt >= 15000)) {
            textAt = GetTickCount64();
            std::vector<std::wstring> texts;
            for (auto& img : core::prepare(px.data(), region.right - region.left, region.bottom - region.top)) {
                ocr.SetImage(img.px.data(), img.w, img.h, 1, img.w);
                ocr.SetSourceResolution(300);
                std::unique_ptr<char[]> out(ocr.GetUTF8Text());
                texts.push_back(out ? widen(out.get()) : L"");
            }
            std::string report;
            for (auto& phrase : phrases)
                for (auto& t : texts)
                    if (core::contains(t, phrase)) {
                        ULONGLONG now = GetTickCount64();
                        // новое появление: фразы не было две проверки подряд (35 секунд)
                        bool appeared = !seen.count(phrase) || now - seen[phrase] > 35000;
                        seen[phrase] = now;
                        // одну и ту же фразу отправляем не чаще раза в минуту
                        if (appeared && (!sent.count(phrase) || now - sent[phrase] >= 60000)) {
                            sent[phrase] = now;
                            report += narrow(core::normalize(phrase)) + "\n";
                        }
                        break;
                    }
            if (!report.empty() && !hook.empty()) {
                auto image = discord::png(px, region.right - region.left, region.bottom - region.top);
                queue(report, image);
            }
        }
        for (int i = 0; i < 10 && !g_stop; ++i) Sleep(100);
    }
}

// окно с ошибкой: только когда что-то не получилось
static void error(const wchar_t* text) {
    MessageBoxW(g_main, text, L"RR Raid Ping", MB_OK | MB_ICONWARNING);
}

static void stopScan() {
    g_stop = true;
    if (g_worker.joinable()) g_worker.join();
    SetWindowTextW(g_start, L"Старт");
    SetThreadExecutionState(ES_CONTINUOUS);
    InvalidateRect(g_main, nullptr, FALSE);
}

static void startScan() {
    std::vector<std::wstring> phrases;
    std::wstringstream ss(editText(g_edit));
    for (std::wstring line; std::getline(ss, line);)
        if (!core::normalize(line).empty()) phrases.push_back(line);
    if (!g_decoder && IsRectEmpty(&g_region)) {
        error(L"Выберите область");
        return;
    }
    save();
    g_stop = false;
    g_worker = std::thread(scan, g_region, phrases, hook::url.open(), g_decoder);
    SetWindowTextW(g_start, L"Стоп");
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED);
    InvalidateRect(g_main, nullptr, FALSE);
}

static RECT dragRect() {
    return {std::min(g_from.x, g_to.x), std::min(g_from.y, g_to.y),
            std::max(g_from.x, g_to.x), std::max(g_from.y, g_to.y)};
}

static LRESULT CALLBACK overlayProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    POINT p = {GET_X_LPARAM(l), GET_Y_LPARAM(l)};
    switch (m) {
    case WM_LBUTTONDOWN:
        g_drag = true;
        g_from = g_to = p;
        SetCapture(h);
        return 0;
    case WM_MOUSEMOVE:
        if (g_drag) {
            g_to = p;
            InvalidateRect(h, nullptr, TRUE);
        }
        return 0;
    case WM_LBUTTONUP:
        if (g_drag) {
            g_drag = false;
            g_to = p;
            ReleaseCapture();
            RECT r = dragRect();
            if (r.right - r.left > 10 && r.bottom - r.top > 10) {
                MapWindowPoints(h, nullptr, reinterpret_cast<POINT*>(&r), 2);
                g_region = r;
                save();
            }
            DestroyWindow(h);
        }
        return 0;
    case WM_KEYDOWN:
        if (w == VK_ESCAPE) DestroyWindow(h);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        if (g_drag) {
            RECT r = dragRect();
            FillRect(dc, &r, HBRUSH(GetStockObject(WHITE_BRUSH)));
        }
        EndPaint(h, &ps);
        return 0;
    }
    }
    return DefWindowProcW(h, m, w, l);
}

static void selectRegion() {
    stopScan();
    g_drag = false;
    HWND o = CreateWindowExW(WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TOOLWINDOW, L"ScanOverlay", L"", WS_POPUP,
                             GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN),
                             GetSystemMetrics(SM_CXVIRTUALSCREEN), GetSystemMetrics(SM_CYVIRTUALSCREEN),
                             g_main, nullptr, GetModuleHandleW(nullptr), nullptr);
    SetLayeredWindowAttributes(o, 0, 90, LWA_ALPHA);
    ShowWindow(o, SW_SHOW);
    SetForegroundWindow(o);
}

// скруглённый прямоугольник со сглаживанием, градиентом и рамкой
static Gdiplus::Color gp(COLORREF c, BYTE alpha = 255) {
    return Gdiplus::Color(alpha, GetRValue(c), GetGValue(c), GetBValue(c));
}

static void box(HDC dc, RECT r, int radius, COLORREF top, COLORREF bottom, COLORREF border, BYTE borderAlpha = 255) {
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    float x = float(r.left), y = float(r.top), w = float(r.right - r.left - 1), h = float(r.bottom - r.top - 1);
    float d = float(2 * radius);
    Gdiplus::GraphicsPath path;
    path.AddArc(x, y, d, d, 180, 90);
    path.AddArc(x + w - d, y, d, d, 270, 90);
    path.AddArc(x + w - d, y + h - d, d, d, 0, 90);
    path.AddArc(x, y + h - d, d, d, 90, 90);
    path.CloseFigure();
    Gdiplus::LinearGradientBrush brush(Gdiplus::PointF(x, y - 1), Gdiplus::PointF(x, y + h + 1), gp(top), gp(bottom));
    g.FillPath(&brush, &path);
    Gdiplus::Pen pen(gp(border, borderAlpha), float(S(1)));
    g.DrawPath(&pen, &path);
}

static void label(HDC dc, const wchar_t* text, RECT r, HFONT font, COLORREF color, UINT format) {
    SelectObject(dc, font);
    SetTextColor(dc, color);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, text, -1, &r, format | DT_SINGLELINE | DT_VCENTER);
}

static RECT rc(int x, int y, int w, int h) { return {S(x), S(y), S(x + w), S(y + h)}; }

// кнопки и переключатель рисуются вручную (через буфер, чтобы не мигали)
static void drawButton(const DRAWITEMSTRUCT* d) {
    int w = d->rcItem.right, h = d->rcItem.bottom;
    HDC dc = CreateCompatibleDC(d->hDC);
    HBITMAP bmp = CreateCompatibleBitmap(d->hDC, w, h);
    HGDIOBJ old = SelectObject(dc, bmp);
    RECT all = {0, 0, w, h};
    wchar_t text[64];
    GetWindowTextW(d->hwndItem, text, 64);
    bool hover = g_hover == d->hwndItem;
    bool pressed = (d->itemState & ODS_SELECTED) != 0;
    bool focus = (d->itemState & ODS_FOCUS) && !(d->itemState & ODS_NOFOCUSRECT);

    if (d->CtlID == ID_AUTORUN || d->CtlID == ID_DECODER) {
        bool on = d->CtlID == ID_AUTORUN ? g_autorun : g_decoder;
        FillRect(dc, &all, g_panelBrush);
        if (hover || focus) box(dc, all, S(10), RGB(36, 40, 59), RGB(36, 40, 59), ACCENT, 150);
        label(dc, text, {S(14), 0, w - S(70), h}, g_font, TEXT, DT_LEFT);
        RECT track = {w - S(58), h / 2 - S(12), w - S(12), h / 2 + S(12)};
        COLORREF fill = on ? ACCENT : LINE;
        box(dc, track, S(11), fill, fill, hover ? TEXT : fill, hover ? 120 : 255);
        int x = on ? track.right - S(21) : track.left + S(3);
        box(dc, {x, track.top + S(3), x + S(18), track.top + S(21)}, S(8), TEXT, TEXT, TEXT);
    } else {
        FillRect(dc, &all, g_bgBrush);
        COLORREF top = RGB(40, 44, 66), bottom = RGB(33, 36, 55), border = LINE;
        if (d->CtlID == ID_START) {
            bool stop = wcscmp(text, L"Стоп") == 0;
            top = stop ? RGB(232, 86, 106) : RGB(52, 199, 123);
            bottom = stop ? RGB(190, 52, 86) : RGB(32, 150, 100);
            border = top;
        }
        if (hover) {  // подсветка под курсором
            auto lighter = [](COLORREF c) {
                return RGB(std::min(255, GetRValue(c) + 24), std::min(255, GetGValue(c) + 24),
                           std::min(255, GetBValue(c) + 24));
            };
            top = lighter(top);
            bottom = lighter(bottom);
            border = d->CtlID == ID_START ? TEXT : ACCENT;
        }
        if (pressed) std::swap(top, bottom);
        RECT r = {S(2), S(2), w - S(2), h - S(2)};
        if (hover || focus) box(dc, all, S(14), BG, BG, border, 110);  // свечение
        box(dc, r, S(11), top, bottom, border);
        label(dc, text, r, g_bold, TEXT, DT_CENTER);
    }
    BitBlt(d->hDC, 0, 0, w, h, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
}

// следим за курсором над кнопками
static WNDPROC g_buttonProc;
static LRESULT CALLBACK hoverProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_MOUSEMOVE && g_hover != h) {
        g_hover = h;
        TRACKMOUSEEVENT t = {sizeof(t), TME_LEAVE, h, 0};
        TrackMouseEvent(&t);
        InvalidateRect(h, nullptr, FALSE);
    }
    if (m == WM_MOUSELEAVE && g_hover == h) {
        g_hover = nullptr;
        InvalidateRect(h, nullptr, FALSE);
    }
    if (m == WM_SETCURSOR) {
        SetCursor(LoadCursorW(nullptr, IDC_HAND));
        return TRUE;
    }
    if (m == WM_LBUTTONDBLCLK) m = WM_LBUTTONDOWN;
    return CallWindowProcW(g_buttonProc, h, m, w, l);
}

// фон окна: шапка и карточки
static void paintMain(HWND h) {
    PAINTSTRUCT ps;
    HDC screen = BeginPaint(h, &ps);
    RECT all;
    GetClientRect(h, &all);
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateCompatibleBitmap(screen, all.right, all.bottom);
    HGDIOBJ old = SelectObject(dc, bmp);
    FillRect(dc, &all, g_bgBrush);

    DrawIconEx(dc, S(18), S(16), g_icon, S(44), S(44), 0, nullptr, DI_NORMAL);
    label(dc, L"RR Raid Ping", rc(74, 14, 220, 28), g_title, TEXT, DT_LEFT);
    std::wstring version = L"версия " + widen(APP_VERSION);
    label(dc, version.c_str(), rc(75, 42, 200, 18), g_small, MUTED, DT_LEFT);
    bool on = g_worker.joinable();
    COLORREF state = on ? RGB(52, 199, 123) : MUTED;
    box(dc, rc(306, 24, 118, 28), S(13), PANEL, PANEL, state, 140);
    box(dc, rc(318, 34, 9, 9), S(4), state, state, state);
    bool lost = on && g_sendFailed;
    label(dc, lost ? L"Нет связи" : on ? L"Работает" : L"Остановлено", rc(332, 24, 90, 28), g_small,
          lost ? RGB(232, 86, 106) : state, DT_LEFT);

    if (g_faq) {
        box(dc, rc(16, 76, 408, 332), S(14), PANEL, PANEL, LINE);
    } else {
    box(dc, rc(16, 76, 408, 142), S(14), PANEL, PANEL, LINE);
    label(dc, L"ФРАЗЫ ДЛЯ ПОИСКА  ·  каждая с новой строки", rc(30, 84, 380, 22), g_small, MUTED, DT_LEFT);
    box(dc, rc(28, 110, 384, 96), S(9), FIELD, FIELD, GetFocus() == g_edit ? ACCENT : LINE);

    box(dc, rc(16, 288, 408, 56), S(14), PANEL, PANEL, LINE);
    box(dc, rc(16, 352, 408, 56), S(14), PANEL, PANEL, LINE);
    }
    BitBlt(screen, 0, 0, all.right, all.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
    EndPaint(h, &ps);
}

// пробное сообщение; отправляется в отдельном потоке, чтобы окно не зависало
static void sendTest(int id) {
    std::wstring text = id == ID_TEST_PHRASE  ? L"ТЕСТ: претензия выиграла"
                        : id == ID_TEST_ALARM ? L"ТЕСТ: базу атакуют: Игрок"
                                              : L"ТЕСТ: декодер: Игрок";
    std::thread([text, hook = std::wstring(hook::url.open())] {
        bool ok = discord::send(hook, narrow(text), "");
        MessageBoxW(nullptr, ok ? L"Тест отправлен в Discord." : L"Не отправлено. Проверьте интернет и вебхук.",
                    L"RR Raid Ping", MB_TOPMOST | (ok ? MB_ICONINFORMATION : MB_ICONWARNING));
    }).detach();
}

static LRESULT CALLBACK mainProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    std::unique_ptr<std::wstring> text;
    if (m == WM_FAIL) text.reset(reinterpret_cast<std::wstring*>(l));
    if (g_taskbarCreated && m == g_taskbarCreated) tray(NIM_ADD);  // проводник перезапустился
    switch (m) {
    case WM_TIMER:
        if (w == WM_UPDATED) {
            KillTimer(h, w);
            PostMessageW(h, WM_UPDATED, 0, 0);
        }
        if (w == TIMER_UPDATE && !g_checking) {
            if (g_updater.joinable()) g_updater.join();
            g_checking = true;
            g_updater = std::thread([] {
                if (update::apply()) PostMessageW(g_main, WM_UPDATED, 0, 0);
                else g_checking = false;
            });
        }
        return 0;
    case WM_UPDATED:
        if (FindWindowW(L"ScanOverlay", nullptr)) {  // пользователь выделяет область, подождём
            SetTimer(h, WM_UPDATED, 10000, nullptr);
            return 0;
        }
        g_restart = L"\"" + update::exePath() + L"\"";
        if (!IsWindowVisible(h)) g_restart += L" --tray";
        if (g_worker.joinable()) g_restart += L" --scan";
        DestroyWindow(h);
        return 0;
    case WM_SHOWME:
        showMain();
        return 0;
    case WM_TRAY:
        if (LOWORD(l) == WM_LBUTTONUP || LOWORD(l) == WM_LBUTTONDBLCLK) showMain();
        if (LOWORD(l) == WM_RBUTTONUP) {
            HMENU menu = CreatePopupMenu();
            AppendMenuW(menu, MF_STRING, ID_OPEN, L"Открыть");
            AppendMenuW(menu, MF_STRING, ID_START, g_worker.joinable() ? L"Стоп" : L"Старт");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, ID_EXIT, L"Выход");
            POINT p;
            GetCursorPos(&p);
            SetForegroundWindow(h);
            TrackPopupMenu(menu, TPM_RIGHTBUTTON, p.x, p.y, 0, h, nullptr);
            DestroyMenu(menu);
        }
        return 0;
    case WM_CLOSE:  // крестик прячет в трей, выход через меню значка
        save();
        ShowWindow(h, SW_HIDE);
        return 0;
    case WM_SYSCOMMAND:
        if ((w & 0xFFF0) == SC_MINIMIZE) {
            ShowWindow(h, SW_HIDE);
            return 0;
        }
        break;
    case WM_DRAWITEM:
        drawButton(reinterpret_cast<const DRAWITEMSTRUCT*>(l));
        return TRUE;
    case WM_PAINT:
        paintMain(h);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_CTLCOLOREDIT:
        SetTextColor(HDC(w), TEXT);
        SetBkColor(HDC(w), FIELD);
        return LRESULT(g_fieldBrush);
    case WM_CTLCOLORSTATIC:
        SetTextColor(HDC(w), TEXT);
        SetBkColor(HDC(w), PANEL);
        return LRESULT(g_panelBrush);
    case WM_COMMAND:
        if (HIWORD(w) == EN_SETFOCUS || HIWORD(w) == EN_KILLFOCUS) InvalidateRect(h, nullptr, FALSE);
        if (LOWORD(w) == ID_OPEN) showMain();
        if (LOWORD(w) == ID_EXIT) DestroyWindow(h);
        if (LOWORD(w) == ID_AUTORUN) {
            if (setAutorun(!g_autorun)) g_autorun = !g_autorun;
            else error(L"Не удалось изменить автозапуск");
            InvalidateRect(HWND(l), nullptr, TRUE);
        }
        if (LOWORD(w) == ID_DECODER) {
            g_decoder = !g_decoder;
            save();
            InvalidateRect(HWND(l), nullptr, TRUE);
            if (g_worker.joinable()) {  // применяем сразу
                stopScan();
                startScan();
            }
        }
        if (LOWORD(w) == ID_FAQ) {
            g_faq = !g_faq;
            for (int id : {ID_EDIT, ID_SELECT, ID_START, ID_AUTORUN, ID_DECODER, ID_TEST})
                ShowWindow(GetDlgItem(h, id), g_faq ? SW_HIDE : SW_SHOW);
            ShowWindow(GetDlgItem(h, ID_FAQTEXT), g_faq ? SW_SHOW : SW_HIDE);
            SetWindowTextW(HWND(l), g_faq ? L"Назад" : L"FAQ");
            InvalidateRect(h, nullptr, FALSE);
        }
        if (LOWORD(w) == ID_SELECT) selectRegion();
        if (LOWORD(w) == ID_START) {
            if (g_worker.joinable()) {
                stopScan();
            } else {
                startScan();
                if (g_worker.joinable()) ShowWindow(h, SW_HIDE);  // чтобы окно не закрывало область
            }
        }
        if (LOWORD(w) == ID_TEST) {
            HMENU menu = CreatePopupMenu();
            AppendMenuW(menu, MF_STRING, ID_TEST_PHRASE, L"Фраза в чате");
            AppendMenuW(menu, MF_STRING, ID_TEST_ALARM, L"Атака на базу");
            AppendMenuW(menu, MF_STRING, ID_TEST_DECODER, L"Декодер");
            POINT p;
            GetCursorPos(&p);
            TrackPopupMenu(menu, TPM_RIGHTBUTTON, p.x, p.y, 0, h, nullptr);
            DestroyMenu(menu);
        }
        if (LOWORD(w) >= ID_TEST_PHRASE && LOWORD(w) <= ID_TEST_DECODER) sendTest(LOWORD(w));
        return 0;
    case WM_FAIL:
        stopScan();
        error(text->c_str());
        return 0;
    case WM_DESTROY:
        tray(NIM_DELETE);
        stopScan();
        save();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static HWND control(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id,
                    HFONT font = nullptr) {
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w), S(h), g_main,
                             HMENU(INT_PTR(id)), GetModuleHandleW(nullptr), nullptr);
    SendMessageW(c, WM_SETFONT, WPARAM(font ? font : g_font), TRUE);
    if (style & BS_OWNERDRAW && wcscmp(cls, L"BUTTON") == 0)
        g_buttonProc = WNDPROC(SetWindowLongPtrW(c, GWLP_WNDPROC, LONG_PTR(hoverProc)));
    return c;
}

static HFONT makeFont(int size, int weight) {
    return CreateFontW(-S(size), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                       CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR args, int show) {
    if (update::apply() && update::restart(GetCommandLineW())) return 0;
    HANDLE mutex = CreateMutexW(nullptr, FALSE, L"TextWatchSingle");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {  // уже запущена: показываем её окно
        if (HWND other = FindWindowW(L"ScanMain", nullptr)) {
            AllowSetForegroundWindow(ASFW_ANY);
            PostMessageW(other, WM_SHOWME, 0, 0);
        }
        return 0;
    }
    SetProcessDPIAware();
    HDC screen = GetDC(nullptr);
    g_dpi = GetDeviceCaps(screen, LOGPIXELSX);
    ReleaseDC(nullptr, screen);
    g_font = makeFont(14, FW_NORMAL);
    g_bold = makeFont(14, FW_SEMIBOLD);
    g_title = makeFont(22, FW_BOLD);
    g_small = makeFont(12, FW_SEMIBOLD);
    g_bgBrush = CreateSolidBrush(BG);
    g_panelBrush = CreateSolidBrush(PANEL);
    g_fieldBrush = CreateSolidBrush(FIELD);
    ULONG_PTR gdiplus = 0;
    Gdiplus::GdiplusStartupInput gdiplusInput;
    Gdiplus::GdiplusStartup(&gdiplus, &gdiplusInput, nullptr);

    WNDCLASSW wc = {};
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = g_bgBrush;
    g_icon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    g_smallIcon = HICON(LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                   GetSystemMetrics(SM_CYSMICON), 0));
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    wc.hIcon = g_icon;
    wc.lpfnWndProc = mainProc;
    wc.lpszClassName = L"ScanMain";
    RegisterClassW(&wc);
    wc.lpfnWndProc = overlayProc;
    wc.lpszClassName = L"ScanOverlay";
    wc.hCursor = LoadCursorW(nullptr, IDC_CROSS);
    wc.hbrBackground = HBRUSH(GetStockObject(BLACK_BRUSH));
    RegisterClassW(&wc);

    std::wstring title = L"RR Raid Ping";
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    RECT size = {0, 0, S(440), S(478)};
    AdjustWindowRect(&size, style, FALSE);
    g_main = CreateWindowExW(WS_EX_TOPMOST, L"ScanMain", title.c_str(), style, CW_USEDEFAULT, CW_USEDEFAULT,
                             size.right - size.left, size.bottom - size.top, nullptr, nullptr, inst, nullptr);
    BOOL dark = TRUE;
    DwmSetWindowAttribute(g_main, 20 /* тёмный заголовок */, &dark, sizeof(dark));
    g_edit = control(L"EDIT", L"", ES_MULTILINE | ES_WANTRETURN | ES_AUTOVSCROLL, 36, 116, 368, 84, ID_EDIT);
    control(L"BUTTON", L"Выбрать область", BS_OWNERDRAW | WS_TABSTOP, 14, 228, 202, 48, ID_SELECT);
    g_start = control(L"BUTTON", L"Старт", BS_OWNERDRAW | WS_TABSTOP, 224, 228, 202, 48, ID_START);
    control(L"BUTTON", L"Запускать вместе с Windows", BS_OWNERDRAW | WS_TABSTOP, 22, 294, 396, 44, ID_AUTORUN);
    control(L"BUTTON", L"Следить за красным декодером", BS_OWNERDRAW | WS_TABSTOP, 22, 358, 396, 44, ID_DECODER);
    control(L"BUTTON", L"Тест отправки в Discord", BS_OWNERDRAW | WS_TABSTOP, 14, 418, 412, 46, ID_TEST);
    control(L"BUTTON", L"FAQ", BS_OWNERDRAW | WS_TABSTOP, 232, 20, 68, 36, ID_FAQ);
    HWND faq = control(L"EDIT", FAQ_TEXT, ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL, 30, 88, 384,
                       308, ID_FAQTEXT);
    SetWindowTheme(faq, L"DarkMode_Explorer", nullptr);  // тёмная полоса прокрутки
    ShowWindow(faq, SW_HIDE);
    // перенос автозапуска, включённого под прежним названием
    if (RegDeleteKeyValueW(HKEY_CURRENT_USER, RUN_KEY, L"TextWatch") == ERROR_SUCCESS) setAutorun(true);
    g_autorun = autorunEnabled();
    if (g_autorun) setAutorun(true);  // обновляем путь, если exe переместили
    load();
    tray(NIM_ADD);
    if (!wcsstr(args, L"--tray")) ShowWindow(g_main, show);  // автозапуск открывается сразу в трей
    if (wcsstr(args, L"--scan")) startScan();                // продолжаем после обновления
    SetTimer(g_main, TIMER_UPDATE, UPDATE_EVERY, nullptr);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_TAB && GetAncestor(msg.hwnd, GA_ROOT) == g_main) {
            SetFocus(GetNextDlgTabItem(g_main, GetFocus(), GetKeyState(VK_SHIFT) < 0));
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (g_updater.joinable()) g_updater.join();
    CloseHandle(mutex);  // иначе новая копия решит, что программа уже запущена
    if (!g_restart.empty()) update::restart(g_restart);
    return 0;
}
