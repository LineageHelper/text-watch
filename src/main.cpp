#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>
#include <tesseract/baseapi.h>

#include <atomic>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <thread>

#include "core.hpp"
#include "discord.hpp"
#include "hook.hpp"
#include "update.hpp"

enum { ID_SELECT = 1, ID_START, ID_EDIT };
enum { WM_SEEN = WM_APP + 1, WM_FOUND, WM_FAIL, WM_SENT };

static HWND g_main, g_edit, g_start, g_status;
static RECT g_region = {};
static std::thread g_worker;
static std::atomic<bool> g_stop{false};
static POINT g_from, g_to;
static bool g_drag = false;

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
    std::ofstream(dataFile(L"phrases.txt").c_str(), std::ios::binary) << narrow(editText(g_edit));
}

static void load() {
    std::ifstream r(dataFile(L"region.txt").c_str());
    if (!(r >> g_region.left >> g_region.top >> g_region.right >> g_region.bottom)) g_region = {};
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

static void scan(RECT region, std::vector<std::wstring> phrases, std::wstring hook) {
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
    std::map<std::wstring, ULONGLONG> seen;
    while (!g_stop) {
        auto px = grab(region);
        if (!px.empty()) {
            std::vector<std::wstring> texts;
            for (auto& img : core::prepare(px.data(), region.right - region.left, region.bottom - region.top)) {
                ocr.SetImage(img.px.data(), img.w, img.h, 1, img.w);
                ocr.SetSourceResolution(300);
                std::unique_ptr<char[]> out(ocr.GetUTF8Text());
                texts.push_back(out ? widen(out.get()) : L"");
            }
            std::wstring longest;
            for (auto& t : texts)
                if (t.size() > longest.size()) longest = t;
            post(WM_SEEN, L"Вижу: " + longest);
            std::wstring found;
            std::string report;
            bool fresh = false;
            for (auto& phrase : phrases)
                for (auto& t : texts)
                    if (core::contains(t, phrase)) {
                        ULONGLONG now = GetTickCount64();
                        // повторно сработает, только если фраза пропадала на 30 секунд
                        if (!seen.count(phrase) || now - seen[phrase] > 30000) fresh = true;
                        seen[phrase] = now;
                        found = t;
                        report += narrow(core::normalize(phrase)) + "\n";
                        break;
                    }
            if (fresh) {
                post(WM_FOUND, found);
                if (!hook.empty()) {
                    auto image = discord::png(px, region.right - region.left, region.bottom - region.top);
                    bool ok = discord::send(hook, report, image);
                    post(WM_SENT, ok ? L"Отправлено в Discord" : L"Не удалось отправить в Discord");
                    for (int i = 0; i < 30 && !g_stop; ++i) Sleep(100);  // чтобы статус успели прочитать
                }
            }
        }
        for (int i = 0; i < 10 && !g_stop; ++i) Sleep(100);
    }
}

static void stopScan() {
    g_stop = true;
    if (g_worker.joinable()) g_worker.join();
    SetWindowTextW(g_start, L"Старт");
}

static void startScan() {
    std::vector<std::wstring> phrases;
    std::wstringstream ss(editText(g_edit));
    for (std::wstring line; std::getline(ss, line);)
        if (!core::normalize(line).empty()) phrases.push_back(line);
    if (IsRectEmpty(&g_region) || phrases.empty()) {
        SetWindowTextW(g_status, L"Выберите область и введите хотя бы одну фразу");
        return;
    }
    save();
    g_stop = false;
    g_worker = std::thread(scan, g_region, phrases, hook::url.open());
    SetWindowTextW(g_start, L"Стоп");
    SetWindowTextW(g_status, L"Сканирую...");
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
                SetWindowTextW(g_status, L"Область выбрана");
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

static LRESULT CALLBACK mainProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    std::unique_ptr<std::wstring> text;
    if (m == WM_SEEN || m == WM_FOUND || m == WM_FAIL || m == WM_SENT) text.reset(reinterpret_cast<std::wstring*>(l));
    switch (m) {
    case WM_COMMAND:
        if (LOWORD(w) == ID_SELECT) selectRegion();
        if (LOWORD(w) == ID_START) {
            if (g_worker.joinable()) {
                stopScan();
                SetWindowTextW(g_status, L"Остановлено");
            } else {
                startScan();
            }
        }
        return 0;
    case WM_SEEN:
    case WM_SENT:
        if (g_worker.joinable()) SetWindowTextW(g_status, text->c_str());
        return 0;
    case WM_FOUND:
        MessageBeep(MB_ICONEXCLAMATION);
        MessageBoxW(nullptr, text->c_str(), L"Текст найден!", MB_OK | MB_TOPMOST | MB_SETFOREGROUND);
        return 0;
    case WM_FAIL:
        stopScan();
        SetWindowTextW(g_status, text->c_str());
        return 0;
    case WM_DESTROY:
        stopScan();
        save();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static HWND control(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id) {
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, x, y, w, h, g_main,
                             HMENU(INT_PTR(id)), GetModuleHandleW(nullptr), nullptr);
    SendMessageW(c, WM_SETFONT, WPARAM(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
    return c;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    if (update::run()) return 0;
    SetProcessDPIAware();
    ULONG_PTR gdiplus = 0;
    Gdiplus::GdiplusStartupInput gdiplusInput;
    Gdiplus::GdiplusStartup(&gdiplus, &gdiplusInput, nullptr);

    WNDCLASSW wc = {};
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = HBRUSH(COLOR_BTNFACE + 1);
    wc.lpfnWndProc = mainProc;
    wc.lpszClassName = L"ScanMain";
    RegisterClassW(&wc);
    wc.lpfnWndProc = overlayProc;
    wc.lpszClassName = L"ScanOverlay";
    wc.hCursor = LoadCursorW(nullptr, IDC_CROSS);
    wc.hbrBackground = HBRUSH(GetStockObject(BLACK_BRUSH));
    RegisterClassW(&wc);

    std::wstring title = L"Сканер текста " + widen(APP_VERSION);
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT size = {0, 0, 420, 260};
    AdjustWindowRect(&size, style, FALSE);
    g_main = CreateWindowExW(WS_EX_TOPMOST, L"ScanMain", title.c_str(), style, CW_USEDEFAULT, CW_USEDEFAULT,
                             size.right - size.left, size.bottom - size.top, nullptr, nullptr, inst, nullptr);
    control(L"STATIC", L"Что искать (каждая фраза с новой строки):", 0, 10, 8, 400, 18, 0);
    g_edit = control(L"EDIT", L"", WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_WANTRETURN | ES_AUTOVSCROLL,
                     10, 30, 400, 110, ID_EDIT);
    control(L"BUTTON", L"Выбрать область", 0, 90, 150, 140, 30, ID_SELECT);
    g_start = control(L"BUTTON", L"Старт", 0, 240, 150, 90, 30, ID_START);
    g_status = control(L"STATIC", L"Выберите область и нажмите «Старт»", 0, 10, 190, 400, 62, 0);
    load();
    ShowWindow(g_main, show);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
