/* console.c - PC port: the console window (controllers.ini [hotkeys] console, F9 by default).
 *
 * A window of its own beside the game: everything the runtime prints (the run's log: errors, warnings, the mods' and the
 * loaders' lines) and a command line. F9 in the game window or in the console opens / closes it; closing the window only
 * hides it.
 *
 * The text comes from the log file the run writes (stdout of the process, scripts/run.py and the launcher send it to
 * build/run/<name>.log): read once when the console opens (the last 512 KB), then followed every 150 ms. Nothing of the
 * game's own output path changes, so the console can never hold up a print or lose the end of a log. When stdout is not
 * a file (a terminal), the console says so and only shows its own lines.
 *
 * Commands: `help` lists them. A command is either local (it changes only this PC: overlay, volume, screenshot, ...) or
 * host-only (it changes the game for everyone in a co-op session; then only the session's host may run it, see
 * console_is_host: coop.c).
 */
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

void smo_capture_request(void);                    /* nvn_vk_draw.c */
void smo_audio_set_volume(int percent);            /* smo_audio.c */
void dbg_set_overlay(int mode);                    /* debug_menu.c */
void dbg_toggle_keys(void);                        /* debug_menu.c */
double dbg_current_fps(void);                      /* debug_menu.c */
void display_post_key(int vk);                     /* display.c: a key to the game window (F11 fullscreen) */
int exefs_keybind_lines(const char **out, int max);   /* exefs.c */

#define CMD_LOCAL 0
#define CMD_HOST 1                                 /* changes the game for everyone: only the co-op host */
typedef struct { const char *name, *args, *help; int flags; void (*fn)(const char *args); } Cmd;

static HWND g_win, g_log, g_in;
static HFONT g_font;
static WNDPROC g_in_proc;
static volatile LONG g_started, g_visible;
static HANDLE g_logfile = INVALID_HANDLE_VALUE;
static LONGLONG g_pos;
static char g_logpath[MAX_PATH];
static char g_hist[32][256];
static int g_hn, g_hi;
#define WM_CON_TOGGLE (WM_APP + 41)

int coop_is_host(void); void coop_command(const char *args);   /* coop.c */
int console_is_host(void) { return coop_is_host(); }   /* 1 when not in a session or hosting */

/* ---- output */
static void append(const char *s) {
    if (!g_log) return;
    int len = GetWindowTextLengthA(g_log);
    if (len > 1500000) { SendMessageA(g_log, EM_SETSEL, 0, 500000); SendMessageA(g_log, EM_REPLACESEL, FALSE, (LPARAM)""); len = GetWindowTextLengthA(g_log); }
    SendMessageA(g_log, EM_SETSEL, len, len);
    SendMessageA(g_log, EM_REPLACESEL, FALSE, (LPARAM)s);
}
static void say(const char *fmt, ...) {            /* a line of the console itself (also into the log, so the run keeps it) */
    char b[1024]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b - 3, fmt, ap); va_end(ap);
    printf("console: %s\n", b);
    if (g_logfile == INVALID_HANDLE_VALUE) { strcat(b, "\r\n"); append(b); }     /* without a log file nothing comes back to show it */
}
static void follow(void) {                         /* new bytes of the log file */
    if (g_logfile == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(g_logfile, &sz) || sz.QuadPart <= g_pos) return;
    LONGLONG n = sz.QuadPart - g_pos;
    if (n > 512 * 1024) { g_pos = sz.QuadPart - 512 * 1024; n = 512 * 1024; }
    char *buf = malloc((size_t)n * 2 + 1), *out = buf + n;
    LARGE_INTEGER at; at.QuadPart = g_pos;
    DWORD got = 0;
    if (buf && SetFilePointerEx(g_logfile, at, NULL, FILE_BEGIN) && ReadFile(g_logfile, buf, (DWORD)n, &got, NULL) && got) {
        size_t o = 0;                              /* bare \n -> \r\n for the edit control; NULs dropped */
        out = malloc((size_t)got * 2 + 1);
        for (DWORD i = 0; out && i < got; i++) {
            char ch = buf[i];
            if (!ch) continue;
            if (ch == '\n' && (o == 0 || out[o - 1] != '\r')) out[o++] = '\r';
            out[o++] = ch;
        }
        if (out) { out[o] = 0; append(out); free(out); }
        g_pos += got;
    }
    free(buf);
}
static void open_log(void) {
    HANDLE so = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!so || so == INVALID_HANDLE_VALUE || GetFileType(so) != FILE_TYPE_DISK ||
        !GetFinalPathNameByHandleA(so, g_logpath, sizeof g_logpath, FILE_NAME_NORMALIZED)) {
        append("(The output of this run is not a file, so earlier lines cannot be shown here. Start the game from the launcher or scripts\\run.py.)\r\n");
        return;
    }
    g_logfile = CreateFileA(g_logpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (g_logfile == INVALID_HANDLE_VALUE) { append("(The log file cannot be read.)\r\n"); return; }
    LARGE_INTEGER sz;
    g_pos = GetFileSizeEx(g_logfile, &sz) && sz.QuadPart > 512 * 1024 ? sz.QuadPart - 512 * 1024 : 0;
    follow();
}

/* ---- commands */
static void c_help(const char *a);
static void c_clear(const char *a) { (void)a; SetWindowTextA(g_log, ""); }
static void c_fps(const char *a) { (void)a; say("%.1f fps", dbg_current_fps()); }
static void c_overlay(const char *a) {
    int m = !_stricmp(a, "off") || !strcmp(a, "0") ? 0 : !_stricmp(a, "fps") || !strcmp(a, "1") ? 1 : !_stricmp(a, "detailed") || !strcmp(a, "2") ? 2 : -1;
    if (m < 0) { say("overlay off | fps | detailed"); return; }
    dbg_set_overlay(m); say("performance overlay: %s", (const char *[]){"off", "fps", "detailed"}[m]);
}
static void c_volume(const char *a) {
    if (!*a || !isdigit((unsigned char)*a)) { say("volume <0..100>"); return; }
    int v = atoi(a); if (v > 100) v = 100;
    smo_audio_set_volume(v); say("volume %d%%", v);
}
static void c_shot(const char *a) { (void)a; smo_capture_request(); say("screenshot saved to the album folder"); }
static void c_full(const char *a) { (void)a; display_post_key(VK_F11); }
static void c_keys(const char *a) { (void)a; dbg_toggle_keys(); }
static void c_mods(const char *a) {
    (void)a;
    const char *e = getenv("SMO_EXEFS"), *c = getenv("SMO_MODS");
    say("Switch code mods (converted): %s", e && *e ? e : "none");
    say("code mods (DLL): %s", c && *c ? c : "none");
    const char *l[32]; int n = exefs_keybind_lines(l, 32);
    for (int i = 0; i < n; i++) say("  %s", l[i]);
}
static void c_log(const char *a) { (void)a; say("log file: %s", g_logpath[0] ? g_logpath : "(none: the output is not a file)"); }
static void c_coop(const char *a) { coop_command(a); }
static void c_quit(const char *a) { (void)a; say("quitting"); ExitProcess(0); }
static const Cmd g_cmds[] = {
    {"help", "", "this list", CMD_LOCAL, c_help},
    {"clear", "", "empty the console (the log file keeps everything)", CMD_LOCAL, c_clear},
    {"fps", "", "the current frame rate", CMD_LOCAL, c_fps},
    {"overlay", "off|fps|detailed", "the performance overlay", CMD_LOCAL, c_overlay},
    {"volume", "<0..100>", "the game's volume", CMD_LOCAL, c_volume},
    {"screenshot", "", "a picture to the album folder", CMD_LOCAL, c_shot},
    {"fullscreen", "", "window <-> fullscreen", CMD_LOCAL, c_full},
    {"keys", "", "the key overview in the game", CMD_LOCAL, c_keys},
    {"mods", "", "the loaded mods and their buttons", CMD_LOCAL, c_mods},
    {"log", "", "where the log file is", CMD_LOCAL, c_log},
    {"coop", "<command>", "multiplayer: coop help lists its commands", CMD_LOCAL, c_coop},
    {"quit", "", "end the game", CMD_LOCAL, c_quit},
};
static void c_help(const char *a) {
    (void)a;
    for (size_t i = 0; i < sizeof g_cmds / sizeof g_cmds[0]; i++)
        say("  %-11s %-17s %s%s", g_cmds[i].name, g_cmds[i].args, g_cmds[i].help, g_cmds[i].flags & CMD_HOST ? "  [host only]" : "");
    say("Commands marked [host only] change the game for everyone in a co-op session; only the host may run them.");
}
static void run(char *line) {
    while (*line == ' ' || *line == '/') line++;
    if (!*line) return;
    if (g_hn < 32) snprintf(g_hist[g_hn++], sizeof g_hist[0], "%s", line);
    else { memmove(g_hist, g_hist + 1, sizeof g_hist[0] * 31); snprintf(g_hist[31], sizeof g_hist[0], "%s", line); }
    g_hi = g_hn;
    printf("console> %s\n", line);
    char *sp = strchr(line, ' ');
    const char *args = "";
    if (sp) { *sp = 0; args = sp + 1; while (*args == ' ') args++; }
    for (size_t i = 0; i < sizeof g_cmds / sizeof g_cmds[0]; i++) {
        if (_stricmp(line, g_cmds[i].name)) continue;
        if ((g_cmds[i].flags & CMD_HOST) && !console_is_host()) { say("%s: only the host of the session may do that", line); return; }
        g_cmds[i].fn(args);
        return;
    }
    say("unknown command \"%s\" (help lists them)", line);
}

/* ---- the window (its own thread) */
static LRESULT CALLBACK in_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_KEYDOWN && w == VK_RETURN) { char b[512]; GetWindowTextA(h, b, sizeof b); SetWindowTextA(h, ""); run(b); return 0; }
    if (m == WM_KEYDOWN && (w == VK_UP || w == VK_DOWN) && g_hn) {
        g_hi += w == VK_UP ? -1 : 1; if (g_hi < 0) g_hi = 0; if (g_hi > g_hn) g_hi = g_hn;
        SetWindowTextA(h, g_hi < g_hn ? g_hist[g_hi] : ""); SendMessageA(h, EM_SETSEL, 0x7fff, 0x7fff); return 0;
    }
    if (m == WM_CHAR && (w == '\r' || w == '\n')) return 0;
    if (m == WM_KEYDOWN) { int nnpad_hotkey_vk(int); int k = nnpad_hotkey_vk(3); if (k && (int)w == k) { PostMessageA(g_win, WM_CON_TOGGLE, 0, 0); return 0; } }
    return CallWindowProcA(g_in_proc, h, m, w, l);
}
static ULONGLONG g_asked;                          /* when F9 asked for the console the first time (the log line: how long it took) */
static ULONGLONG ms_since(void) { return GetTickCount64() - g_asked; }
static LRESULT CALLBACK win_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_SIZE: {
        int W = LOWORD(l), H = HIWORD(l), ih = 26;
        MoveWindow(g_log, 0, 0, W, H - ih - 4, TRUE); MoveWindow(g_in, 0, H - ih, W, ih, TRUE);
        return 0; }
    case WM_CLOSE: ShowWindow(h, SW_HIDE); InterlockedExchange(&g_visible, 0); return 0;
    case WM_SETFOCUS: SetFocus(g_in); return 0;
    case WM_TIMER: if (g_visible) follow(); return 0;
    case WM_CTLCOLORSTATIC: case WM_CTLCOLOREDIT: {
        static HBRUSH bg; if (!bg) bg = CreateSolidBrush(RGB(18, 20, 40));
        SetTextColor((HDC)w, (HWND)l == g_in ? RGB(246, 185, 59) : RGB(225, 228, 240)); SetBkColor((HDC)w, RGB(18, 20, 40)); return (LRESULT)bg; }
    case WM_CON_TOGGLE: {
        int on = !g_visible;
        InterlockedExchange(&g_visible, on);
        ShowWindow(h, on ? SW_SHOW : SW_HIDE);
        if (on) { follow(); SetForegroundWindow(h); SetFocus(g_in); }
        { static int once; if (on && !once) { once = 1; printf("console: shown %llu ms after F9\n", ms_since()); } }
        return 0; }
    }
    return DefWindowProcA(h, m, w, l);
}
static DWORD WINAPI con_thread(LPVOID p) {
    (void)p;
    ULONGLONG t_start = ms_since();
    WNDCLASSA wc; memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = win_proc; wc.hInstance = GetModuleHandleA(NULL); wc.lpszClassName = "SmoConsole";
    wc.hCursor = LoadCursor(NULL, IDC_ARROW); wc.hbrBackground = CreateSolidBrush(RGB(18, 20, 40));
    wc.hIcon = LoadIconA(GetModuleHandleA(NULL), MAKEINTRESOURCEA(1));
    RegisterClassA(&wc);
    g_win = CreateWindowExA(0, "SmoConsole", "Console  (F9)", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 1000, 560, NULL, NULL, wc.hInstance, NULL);
    g_font = CreateFontA(-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, FIXED_PITCH, "Consolas");
    /* no word wrap (WS_HSCROLL | ES_AUTOHSCROLL): wrapping the log's last 512 KB took the edit control 7 s in the game's
     * process (3.5 s of CPU for 180,000 characters at the title screen), unwrapped 50 ms */
    g_log = CreateWindowExA(0, "EDIT", "", WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | ES_NOHIDESEL | WS_HSCROLL | ES_AUTOHSCROLL,
                            0, 0, 10, 10, g_win, NULL, wc.hInstance, NULL);
    g_in = CreateWindowExA(0, "EDIT", "", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 10, 10, g_win, NULL, wc.hInstance, NULL);
    SendMessageA(g_log, WM_SETFONT, (WPARAM)g_font, TRUE); SendMessageA(g_in, WM_SETFONT, (WPARAM)g_font, TRUE);
    SendMessageA(g_log, EM_SETLIMITTEXT, 0, 0);
    g_in_proc = (WNDPROC)SetWindowLongPtrA(g_in, GWLP_WNDPROC, (LONG_PTR)in_proc);
    ULONGLONG t_win = ms_since();
    open_log();
    { FILETIME a, b, k, u; GetThreadTimes(GetCurrentThread(), &a, &b, &k, &u);
      printf("console: opening: thread after %llu ms, window after %llu ms, log shown after %llu ms (cpu %llu ms, %d chars)\n", t_start, t_win, ms_since(),
             ((((ULONGLONG)k.dwHighDateTime << 32) | k.dwLowDateTime) + (((ULONGLONG)u.dwHighDateTime << 32) | u.dwLowDateTime)) / 10000, GetWindowTextLengthA(g_log)); }
    append("--- Console: commands below (help lists them). F9 closes it. ---\r\n");
    SetTimer(g_win, 1, 150, NULL);
    PostMessageA(g_win, WM_CON_TOGGLE, 0, 0);
    MSG msg;
    while (GetMessageA(&msg, NULL, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageA(&msg); }
    return 0;
}
void console_toggle(void) {
    if (!InterlockedExchange(&g_started, 1)) { g_asked = GetTickCount64(); HANDLE t = CreateThread(NULL, 0, con_thread, NULL, 0, NULL); if (t) CloseHandle(t); return; }
    if (g_win) PostMessageA(g_win, WM_CON_TOGGLE, 0, 0);
}
