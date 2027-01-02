// Ventana para preparar la SD de ROLLY DSi: elige data.win y la SD; el resto lo hace solo.
#include <windows.h>
#include <commdlg.h>
#include <shlobj.h>
#include <shellapi.h>
#include <string>
#include <thread>

static HWND win, editGame, editSd, logBox, goBtn;
static std::wstring game, sd;

static std::wstring here() {
    wchar_t p[MAX_PATH]; GetModuleFileNameW(nullptr, p, MAX_PATH);
    std::wstring s = p; return s.substr(0, s.find_last_of(L"\\/") + 1);
}
static void say(const std::wstring &t) {
    const int n = GetWindowTextLengthW(logBox);
    SendMessageW(logBox, EM_SETSEL, n, n);
    SendMessageW(logBox, EM_REPLACESEL, FALSE, (LPARAM)(t + L"\r\n").c_str());
}
static bool exists(const std::wstring &p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }
static std::wstring join(std::wstring d, const std::wstring &f) {
    if (!d.empty() && d.back() != L'\\') d += L'\\';
    return d + f;
}
static bool run_packer(const std::wstring &out) {
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE rd, wr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return false;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{}; si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES; si.hStdOutput = wr; si.hStdError = wr;
    PROCESS_INFORMATION pi{};
    std::wstring cmd = L"\"" + here() + L"regml-windows.exe\" pack-dsi \"" + game + L"\" \"" + out + L"\"";
    const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(wr);
    if (!ok) { CloseHandle(rd); return false; }
    char buf[512]; DWORD got; std::string line;
    while (ReadFile(rd, buf, sizeof buf, &got, nullptr) && got) {
        for (DWORD i = 0; i < got; ++i) {
            if (buf[i] == '\r') continue;
            if (buf[i] != '\n') { line += buf[i]; continue; }
            const int n = MultiByteToWideChar(CP_ACP, 0, line.data(), (int)line.size(), nullptr, 0);
            std::wstring w(n, 0);
            MultiByteToWideChar(CP_ACP, 0, line.data(), (int)line.size(), w.data(), n);
            say(w); line.clear();
        }
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1; GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread); CloseHandle(rd);
    return code == 0;
}
static bool copy(const std::wstring &from, const std::wstring &to) {
    wchar_t a[MAX_PATH], b[MAX_PATH]; // el mismo archivo: nada que copiar
    GetFullPathNameW(from.c_str(), MAX_PATH, a, nullptr); GetFullPathNameW(to.c_str(), MAX_PATH, b, nullptr);
    if (lstrcmpiW(a, b) == 0) return true;
    SetFileAttributesW(to.c_str(), FILE_ATTRIBUTE_NORMAL); // una copia anterior de solo lectura
    return CopyFileW(from.c_str(), to.c_str(), FALSE);
}
static void work() {
    const std::wstring folder = join(sd, L"ROLLY");
    bool ok = true;
    const std::wstring gameDir = game.substr(0, game.find_last_of(L"\\/") + 1);
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((gameDir + L"*.ogg").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) say(L"AVISO: no hay archivos .ogg junto al data.win: el juego no tendra musica.");
    else FindClose(h);
    CreateDirectoryW(folder.c_str(), nullptr);
    if (!exists(folder)) { say(L"ERROR: no se puede crear la carpeta ROLLY en la SD."); ok = false; }
    if (ok) { say(L"Creando los packs (puede tardar varios minutos)..."); ok = run_packer(folder); if (!ok) say(L"ERROR al crear los packs."); }
    if (ok) { say(L"Copiando data.win..."); ok = copy(game, join(folder, L"data.win")); if (!ok) say(L"ERROR al copiar data.win (queda espacio en la SD?)."); }
    if (ok) { say(L"Copiando el runner..."); ok = copy(here() + L"rolly-dsi.nds", join(sd, L"rolly-dsi.nds")); if (!ok) say(L"ERROR al copiar rolly-dsi.nds."); }
    if (ok) { say(L"LISTO. Expulsa la SD, ponla en la DSi y abre rolly-dsi.nds."); MessageBoxW(win, L"La SD esta lista.", L"ROLLY DSi", MB_ICONINFORMATION); }
    else MessageBoxW(win, L"No se pudo terminar. Mira el texto de la ventana.", L"ROLLY DSi", MB_ICONERROR);
    EnableWindow(goBtn, TRUE);
}
static void pick_game() {
    wchar_t p[MAX_PATH] = L"";
    OPENFILENAMEW o{}; o.lStructSize = sizeof o; o.hwndOwner = win; o.lpstrFile = p; o.nMaxFile = MAX_PATH;
    o.lpstrFilter = L"data.win\0data.win;*.win\0Todos\0*.*\0"; o.Flags = OFN_FILEMUSTEXIST;
    if (GetOpenFileNameW(&o)) { game = p; SetWindowTextW(editGame, p); }
}
static void pick_sd() {
    BROWSEINFOW b{}; b.hwndOwner = win; b.lpszTitle = L"Elige la tarjeta SD (la raiz)"; b.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    if (PIDLIST_ABSOLUTE id = SHBrowseForFolderW(&b)) {
        wchar_t p[MAX_PATH];
        if (SHGetPathFromIDListW(id, p)) { sd = p; SetWindowTextW(editSd, p); }
        CoTaskMemFree(id);
    }
}
static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_COMMAND) {
        if (LOWORD(w) == 1) pick_game();
        if (LOWORD(w) == 2) pick_sd();
        if (LOWORD(w) == 3) {
            if (game.empty() || sd.empty()) MessageBoxW(h, L"Primero elige el data.win y la tarjeta SD.", L"ROLLY DSi", MB_ICONWARNING);
            else { EnableWindow(goBtn, FALSE); std::thread(work).detach(); }
        }
    }
    if (m == WM_DESTROY) PostQuitMessage(0);
    return DefWindowProcW(h, m, w, l);
}
static HWND add(const wchar_t *cls, const wchar_t *text, DWORD style, int x, int y, int cx, int cy, int id) {
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, x, y, cx, cy, win, (HMENU)(INT_PTR)id, nullptr, nullptr);
    SendMessageW(c, WM_SETFONT, (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE);
    return c;
}
int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    CoInitialize(nullptr);
    WNDCLASSW c{}; c.lpfnWndProc = proc; c.hInstance = inst; c.lpszClassName = L"rolly"; c.hCursor = LoadCursor(nullptr, IDC_ARROW);
    c.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1); RegisterClassW(&c);
    win = CreateWindowExW(0, L"rolly", L"ROLLY DSi - preparar la SD", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                          CW_USEDEFAULT, CW_USEDEFAULT, 520, 390, nullptr, nullptr, inst, nullptr);
    add(L"BUTTON", L"1. Elegir data.win", 0, 12, 14, 150, 28, 1);
    editGame = add(L"EDIT", L"", WS_BORDER | ES_READONLY | ES_AUTOHSCROLL, 172, 17, 320, 22, 0);
    add(L"BUTTON", L"2. Elegir la tarjeta SD", 0, 12, 52, 150, 28, 2);
    editSd = add(L"EDIT", L"", WS_BORDER | ES_READONLY | ES_AUTOHSCROLL, 172, 55, 320, 22, 0);
    goBtn = add(L"BUTTON", L"3. Preparar la SD", BS_DEFPUSHBUTTON, 12, 92, 480, 36, 3);
    logBox = add(L"EDIT", L"", WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, 12, 138, 480, 200, 0);
    int argc = 0; // opcional: rutas ya puestas (data.win y SD)
    if (LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc); argv && argc == 3) {
        game = argv[1]; sd = argv[2]; SetWindowTextW(editGame, argv[1]); SetWindowTextW(editSd, argv[2]);
    }
    ShowWindow(win, show);
    MSG msg; while (GetMessageW(&msg, nullptr, 0, 0)) { if (!IsDialogMessageW(win, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); } }
    return 0;
}
