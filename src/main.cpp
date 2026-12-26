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
#include "discord.hpp"
#include "hook.hpp"
#include "update.hpp"

enum { ID_SELECT = 1, ID_START, ID_EDIT, ID_AUTORUN, ID_OPEN, ID_EXIT };
enum { WM_SEEN = WM_APP + 1, WM_FOUND, WM_FAIL, WM_SENT, WM_TRAY, WM_SHOWME, WM_UPDATED };
enum { TIMER_UPDATE = 1 };
static const UINT UPDATE_EVERY = 60 * 60 * 1000;  // проверка обновлений раз в час

static HWND g_main, g_edit, g_start, g_status;
static RECT g_region = {};
static std::thread g_worker;
static std::atomic<bool> g_stop{false};
static POINT g_from, g_to;
static bool g_drag = false;

// оформление
static const COLORREF BG = RGB(22, 24, 34), PANEL = RGB(33, 36, 50), TEXT = RGB(232, 234, 240),
                      MUTED = RGB(140, 146, 165), GREEN = RGB(46, 160, 90), RED = RGB(200, 65, 70),
                      BUTTON = RGB(55, 60, 82);
static int g_dpi = 96;
static HFONT g_font, g_bold, g_title;
static HBRUSH g_bgBrush, g_panelBrush;
static bool g_autorun = false;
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
    lstrcpynW(n.szTip, L"Text Watch", 64);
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
    return RegGetValueW(HKEY_CURRENT_USER, RUN_KEY, L"TextWatch", RRF_RT_REG_SZ, nullptr, nullptr, nullptr) ==
           ERROR_SUCCESS;
}

static bool setAutorun(bool on) {
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) return false;
    LONG res;
    if (on) {
        std::wstring cmd = L"\"" + update::exePath() + L"\" --tray";
        res = RegSetValueExW(key, L"TextWatch", 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()),
                             DWORD((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        res = RegDeleteValueW(key, L"TextWatch");
    }
    RegCloseKey(key);
    return res == ERROR_SUCCESS;
}

static void fillRound(HDC dc, const RECT& r, COLORREF color, int radius) {
    HBRUSH brush = CreateSolidBrush(color);
    HGDIOBJ oldBrush = SelectObject(dc, brush), oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
    RoundRect(dc, r.left, r.top, r.right + 1, r.bottom + 1, radius, radius);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(brush);
}

// кнопки и переключатель рисуются вручную
static void drawButton(const DRAWITEMSTRUCT* d) {
    FillRect(d->hDC, &d->rcItem, g_bgBrush);
    wchar_t label[64];
    GetWindowTextW(d->hwndItem, label, 64);
    SetBkMode(d->hDC, TRANSPARENT);
    SetTextColor(d->hDC, TEXT);
    RECT r = d->rcItem;
    bool pressed = (d->itemState & ODS_SELECTED) != 0;
    if (d->CtlID == ID_AUTORUN) {
        RECT track = {r.left, r.top + S(4), r.left + S(44), r.top + S(26)};
        fillRound(d->hDC, track, g_autorun ? GREEN : BUTTON, S(22));
        int x = track.left + (g_autorun ? S(25) : S(3));
        RECT knob = {x, track.top + S(3), x + S(16), track.top + S(19)};
        fillRound(d->hDC, knob, TEXT, S(16));
        r.left += S(56);
        SelectObject(d->hDC, g_font);
        DrawTextW(d->hDC, label, -1, &r, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    } else {
        COLORREF color = BUTTON;
        if (d->CtlID == ID_START) color = wcscmp(label, L"Стоп") ? GREEN : RED;
        if (pressed) color = RGB(GetRValue(color) * 4 / 5, GetGValue(color) * 4 / 5, GetBValue(color) * 4 / 5);
        fillRound(d->hDC, r, color, S(10));
        SelectObject(d->hDC, g_bold);
        DrawTextW(d->hDC, label, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    if ((d->itemState & ODS_FOCUS) && !(d->itemState & ODS_NOFOCUSRECT)) DrawFocusRect(d->hDC, &d->rcItem);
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
    case WM_CTLCOLOREDIT:
        SetTextColor(HDC(w), TEXT);
        SetBkColor(HDC(w), PANEL);
        return LRESULT(g_panelBrush);
    case WM_CTLCOLORSTATIC:
        SetTextColor(HDC(w), GetDlgCtrlID(HWND(l)) == 100 ? TEXT : MUTED);
        SetBkColor(HDC(w), BG);
        return LRESULT(g_bgBrush);
    case WM_COMMAND:
        if (LOWORD(w) == ID_OPEN) showMain();
        if (LOWORD(w) == ID_EXIT) DestroyWindow(h);
        if (LOWORD(w) == ID_AUTORUN) {
            if (setAutorun(!g_autorun)) g_autorun = !g_autorun;
            else SetWindowTextW(g_status, L"Не удалось изменить автозапуск");
            InvalidateRect(HWND(l), nullptr, TRUE);
        }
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
    g_bgBrush = CreateSolidBrush(BG);
    g_panelBrush = CreateSolidBrush(PANEL);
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

    std::wstring title = L"Text Watch";
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT size = {0, 0, S(440), S(424)};
    AdjustWindowRect(&size, style, FALSE);
    g_main = CreateWindowExW(WS_EX_TOPMOST, L"ScanMain", title.c_str(), style, CW_USEDEFAULT, CW_USEDEFAULT,
                             size.right - size.left, size.bottom - size.top, nullptr, nullptr, inst, nullptr);
    BOOL dark = TRUE;
    DwmSetWindowAttribute(g_main, 20 /* тёмный заголовок */, &dark, sizeof(dark));
    control(L"STATIC", L"Text Watch", 0, 20, 14, 280, 32, 100, g_title);
    control(L"STATIC", (L"версия " + widen(APP_VERSION)).c_str(), SS_RIGHT, 300, 24, 120, 20, 0);
    control(L"STATIC", L"Что искать (каждая фраза с новой строки)", 0, 20, 58, 400, 20, 0);
    g_edit = control(L"EDIT", L"", ES_MULTILINE | ES_WANTRETURN | ES_AUTOVSCROLL, 20, 82, 400, 100, ID_EDIT);
    SendMessageW(g_edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(S(8), S(8)));
    control(L"BUTTON", L"Выбрать область", BS_OWNERDRAW | WS_TABSTOP, 20, 196, 195, 40, ID_SELECT);
    g_start = control(L"BUTTON", L"Старт", BS_OWNERDRAW | WS_TABSTOP, 225, 196, 195, 40, ID_START);
    g_status = control(L"STATIC", L"Выберите область и нажмите «Старт»", 0, 20, 250, 400, 76, 0);
    control(L"STATIC", L"Настройки", 0, 20, 344, 400, 20, 0);
    control(L"BUTTON", L"Запускать вместе с Windows", BS_OWNERDRAW | WS_TABSTOP, 20, 372, 300, 30, ID_AUTORUN);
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
