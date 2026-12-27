/* ISBTRAY: controls IDE Synth Bay from Windows 95's system tray: changes the
   CD, sets the CD music's volume, shows what the drive is doing. Its commands
   go to the CD-ROM drive through ASPI (docs/windows-control.md). It asks the
   drive nothing while its menu and windows are closed.

   Run from a CD it installs itself on the hard disk first: changing the disc
   would pull a running program's own file away. */
#include "aspi.h"

#include <commctrl.h>
#include <shellapi.h>

#define NAME "IDE Synth Bay"
#define CLASS "IDESynthBayTray"
#define VOLUME_CLASS "IDESynthBayVolume"
#define RUN_KEY "Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define OUR_KEY "Software\\IDE Synth Bay"

/* The firmware's functions and answers: src/mmc.h, src/bay_control.cpp, src/disc_list.h */
enum { HELLO = 0, STATUS = 2, LIST = 3, REFRESH = 4, DISC = 5, VOLUME = 6 };
enum { READING = 1, READY = 2 };
enum { STATUS_BYTES = 128, LIST_BYTES = 512, NAME_BYTES = 66, MAX_DISCS = 256, PROTOCOL = 1 };
#define S_DISC ((const char *)status + 16)
#define S_NOTE ((const char *)status + 84)

enum { WM_TRAY = WM_APP + 1 };
enum { TIMER_CHANGE = 1, TIMER_ICON = 2 };
enum { ID_EJECT = 1, ID_TOOLS, ID_VOLUME, ID_STATUS, ID_STARTUP, ID_EXIT, ID_DISCS = 1000 };

static HINSTANCE instance;
static HWND window, volume_window, slider;
static HICON icon;
static UINT taskbar_created;
static BOOL connected, busy;
static int changing; /* half seconds left to wait for a disc change */
static Drive drive;
static BYTE hello[33], status[STATUS_BYTES + 1], page[LIST_BYTES];
static char discs[MAX_DISCS][NAME_BYTES];
static char wanted[NAME_BYTES];
static int disc_count, last_level = -1;
static const char *problem;

static void say(const char *text, UINT kind) {
    busy = TRUE;
    SetForegroundWindow(window);
    MessageBoxA(window, text, NAME, MB_OK | kind);
    busy = FALSE;
}

/* ---- The drive ---- */

static BOOL command(BYTE function, BYTE a, BYTE b, int direction, void *data, WORD bytes) {
    BYTE cdb[12];
    bay_cdb(cdb, function, bytes);
    cdb[5] = a;
    cdb[6] = b;
    return aspi_command(&drive, cdb, direction, data, bytes).status == 1;
}

static BOOL get_status(void) {
    memset(status, 0, sizeof status);
    return command(STATUS, 0, 0, ASPI_IN, status, STATUS_BYTES) && status[0] == PROTOCOL;
}

/* Finds the drive if it isn't yet, and reads its status. FALSE: `problem` says why. */
static BOOL connect_drive(void) {
    static BOOL open;
    if (connected && get_status()) return TRUE;
    connected = FALSE;
    if (!open) {
        problem = aspi_open();
        if (problem) return FALSE;
        open = TRUE;
    }
    problem = "No IDE Synth Bay CD-ROM drive was found.";
    if (!aspi_find(&drive)) return FALSE;
    memset(hello, 0, sizeof hello);
    problem = "The drive's firmware is too old or too new for this program.";
    if (!command(HELLO, 0, 0, ASPI_IN, hello, 32) || hello[0] != 'I' || hello[3] != PROTOCOL || !get_status())
        return FALSE;
    connected = TRUE;
    return TRUE;
}

/* Has the drive read the card's folder, and gets the discs' names. */
static BOOL get_discs(void) {
    disc_count = 0;
    if (!command(REFRESH, 0, 0, ASPI_NONE, NULL, 0)) return FALSE;
    for (int tries = 0;; ++tries) {
        if (!command(LIST, 0, 0, ASPI_IN, page, LIST_BYTES)) return FALSE;
        if (page[4] != READING) break;
        if (tries == 100) return FALSE;
        Sleep(20);
    }
    if (page[4] != READY) return FALSE;
    int total = page[0] | page[1] << 8, per_page = page[5];
    if (total > MAX_DISCS) total = MAX_DISCS;
    if (!per_page || 16 + per_page * NAME_BYTES > LIST_BYTES) return FALSE;
    while (disc_count < total) {
        if (disc_count && !command(LIST, (BYTE)(disc_count >> 8), (BYTE)disc_count, ASPI_IN, page, LIST_BYTES))
            return FALSE;
        for (int i = 0; i < per_page && disc_count < total; ++i) {
            memcpy(discs[disc_count], page + 16 + i * NAME_BYTES, NAME_BYTES);
            discs[disc_count][NAME_BYTES - 1] = 0;
            if (!discs[disc_count][0]) return TRUE; /* the list got shorter meanwhile */
            ++disc_count;
        }
    }
    return TRUE;
}

/* ---- The registry ---- */

static BOOL starts_with_windows(void) {
    HKEY k;
    BOOL there = FALSE;
    if (RegOpenKeyExA(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_READ, &k) == ERROR_SUCCESS) {
        there = RegQueryValueExA(k, NAME, NULL, NULL, NULL, NULL) == ERROR_SUCCESS;
        RegCloseKey(k);
    }
    return there;
}

static void start_with_windows(const char *path) { /* NULL: don't */
    HKEY k;
    if (RegCreateKeyExA(HKEY_CURRENT_USER, RUN_KEY, 0, NULL, 0, KEY_WRITE, NULL, &k, NULL) != ERROR_SUCCESS) return;
    if (path)
        RegSetValueExA(k, NAME, 0, REG_SZ, (const BYTE *)path, (DWORD)lstrlenA(path) + 1);
    else
        RegDeleteValueA(k, NAME);
    RegCloseKey(k);
}

/* The volume last chosen, 0-255: the drive starts at full after a power cut. -1: none. */
static int saved_level(void) {
    HKEY k;
    DWORD v = 0, n = sizeof v, type = 0;
    BOOL ok = FALSE;
    if (RegOpenKeyExA(HKEY_CURRENT_USER, OUR_KEY, 0, KEY_READ, &k) == ERROR_SUCCESS) {
        ok = RegQueryValueExA(k, "Volume", NULL, &type, (BYTE *)&v, &n) == ERROR_SUCCESS && type == REG_DWORD;
        RegCloseKey(k);
    }
    return ok && v <= 255 ? (int)v : -1;
}

static void save_level(DWORD v) {
    HKEY k;
    if (RegCreateKeyExA(HKEY_CURRENT_USER, OUR_KEY, 0, NULL, 0, KEY_WRITE, NULL, &k, NULL) != ERROR_SUCCESS) return;
    RegSetValueExA(k, "Volume", 0, REG_DWORD, (const BYTE *)&v, sizeof v);
    RegCloseKey(k);
}

/* ---- The volume window ---- */

/* The slider's 0-100 as a level of 0-255, squared: nearer to how loud it sounds */
static int level_at(int pos) { return (pos * pos * 255 + 5000) / 10000; }

static int position_of(int level) {
    int pos = 0;
    while (pos < 100 && level_at(pos) < level) ++pos;
    return pos;
}

static LRESULT CALLBACK volume_proc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
        case WM_HSCROLL: {
            int level = level_at((int)SendMessageA(slider, TBM_GETPOS, 0, 0));
            if (level != last_level && command(VOLUME, (BYTE)level, 0, ASPI_NONE, NULL, 0)) last_level = level;
            return 0;
        }
        case WM_SETFOCUS:
            SetFocus(slider);
            return 0;
        case WM_COMMAND:
            if (LOWORD(wp) == IDCANCEL || LOWORD(wp) == IDOK) DestroyWindow(w);
            return 0;
        case WM_DESTROY:
            if (last_level >= 0) save_level((DWORD)last_level);
            volume_window = NULL;
            return 0;
    }
    return DefWindowProcA(w, m, wp, lp);
}

static void show_volume(void) {
    if (volume_window) {
        SetForegroundWindow(volume_window);
        return;
    }
    RECT r = {0, 0, 260, 78}, desk;
    DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    AdjustWindowRect(&r, style, FALSE);
    int cx = r.right - r.left, cy = r.bottom - r.top;
    SystemParametersInfoA(SPI_GETWORKAREA, 0, &desk, 0);
    volume_window = CreateWindowExA(WS_EX_TOPMOST, VOLUME_CLASS, "CD music volume", style, desk.right - cx - 8,
                                    desk.bottom - cy - 8, cx, cy, NULL, NULL, instance, NULL);
    if (!volume_window) return;
    HFONT font = (HFONT)GetStockObject(ANSI_VAR_FONT);
    slider = CreateWindowExA(0, TRACKBAR_CLASSA, "", WS_CHILD | WS_VISIBLE | WS_TABSTOP | TBS_HORZ | TBS_AUTOTICKS, 8, 10,
                             244, 34, volume_window, NULL, instance, NULL);
    HWND quiet = CreateWindowExA(0, "STATIC", "Off", WS_CHILD | WS_VISIBLE, 14, 50, 60, 18, volume_window, NULL, instance, NULL);
    HWND loud = CreateWindowExA(0, "STATIC", "Full", WS_CHILD | WS_VISIBLE | SS_RIGHT, 186, 50, 60, 18, volume_window, NULL,
                                instance, NULL);
    SendMessageA(quiet, WM_SETFONT, (WPARAM)font, 0);
    SendMessageA(loud, WM_SETFONT, (WPARAM)font, 0);
    last_level = status[8];
    SendMessageA(slider, TBM_SETRANGE, FALSE, MAKELONG(0, 100));
    SendMessageA(slider, TBM_SETTICFREQ, 10, 0);
    SendMessageA(slider, TBM_SETPAGESIZE, 0, 10);
    SendMessageA(slider, TBM_SETPOS, TRUE, position_of(last_level));
    ShowWindow(volume_window, SW_SHOW);
    SetForegroundWindow(volume_window);
    SetFocus(slider);
}

/* ---- The tray icon and its menu ---- */

static BOOL tray(DWORD what) {
    NOTIFYICONDATAA n;
    memset(&n, 0, sizeof n);
    n.cbSize = 88; /* Windows 95's size of it */
    n.hWnd = window;
    n.uID = 1;
    n.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    n.uCallbackMessage = WM_TRAY;
    n.hIcon = icon;
    lstrcpyA(n.szTip, NAME);
    return Shell_NotifyIconA(what, &n);
}

static void add_icon(void) {
    if (!tray(NIM_ADD)) SetTimer(window, TIMER_ICON, 2000, NULL); /* no taskbar yet */
}

static void change_disc(const char *name) {
    static char data[64];
    int n = lstrlenA(name);
    memset(data, 0, sizeof data);
    memcpy(data, name, (size_t)n);
    lstrcpyA(wanted, name);
    if (!command(DISC, 0, 0, ASPI_OUT, data, (WORD)((n + 1) & ~1))) { /* whole words */
        say("The drive didn't take the change. Another one may still be under way, or the disc has gone from the SD card.",
            MB_ICONEXCLAMATION);
        return;
    }
    changing = 60;
    SetTimer(window, TIMER_CHANGE, 500, NULL);
}

static void check_change(void) {
    if (busy) return; /* a message is open: next time */
    BOOL answered = get_status();
    if (answered && !status[1]) {
        KillTimer(window, TIMER_CHANGE);
        if (status[2] == 2) {
            char s[300];
            wsprintfA(s, "%s can't be used: %s.\n\nThe drive is empty now.", wanted, S_NOTE[0] ? S_NOTE : "unknown reason");
            say(s, MB_ICONEXCLAMATION);
        }
    } else if (--changing <= 0) {
        KillTimer(window, TIMER_CHANGE);
        say("The disc change hasn't finished after 30 seconds. A program may still be using the drive.", MB_ICONEXCLAMATION);
    }
}

static void show_status(void) {
    char s[800], line[200];
    const char *disc = S_DISC[0] ? S_DISC : "none";
    wsprintfA(s, "Firmware %s\n\nDisc: %s\n", (const char *)hello + 8, disc);
    if (!status[4])
        lstrcpyA(line, "CD music: not on this board\n");
    else if (status[6])
        wsprintfA(line, "CD music: track %d of %d, %s\n", status[6], status[7], status[5] == 0x12 ? "paused" : "playing");
    else if (status[7] > 1)
        wsprintfA(line, "CD music: stopped (%d tracks on the disc)\n", status[7]);
    else
        lstrcpyA(line, "CD music: none on this disc\n");
    lstrcatA(s, line);
    wsprintfA(line, "SD card: %s\n\nThe drive is unit %d on ASPI adapter %d.", status[3] ? "OK" : "not working", drive.target,
              drive.ha);
    lstrcatA(s, line);
    say(s, MB_ICONINFORMATION);
}

static void show_menu(void) {
    char text[2 * NAME_BYTES + 60], path[MAX_PATH];
    POINT at;
    if (busy) return;
    busy = TRUE;
    GetCursorPos(&at);
    HCURSOR before = SetCursor(LoadCursorA(NULL, (LPCSTR)IDC_WAIT));
    BOOL there = connect_drive(), listed = there && get_discs();
    SetCursor(before);

    HMENU menu = CreatePopupMenu();
    if (there) {
        UINT off = status[1] ? MF_GRAYED : 0; /* a change is under way */
        int current = 0, rows = GetSystemMetrics(SM_CYSCREEN) / (GetSystemMetrics(SM_CYMENU) + 1) - 2;
        for (int i = 0; i < disc_count; ++i) {
            char *t = text;
            for (const char *p = discs[i]; *p; ++p) {
                if (*p == '&') *t++ = '&';
                *t++ = *p;
            }
            *t = 0;
            AppendMenuA(menu, MF_STRING | off | (i && i % rows == 0 ? MF_MENUBARBREAK : 0), (UINT)(ID_DISCS + i), text);
            if (lstrcmpiA(discs[i], S_DISC) == 0) current = ID_DISCS + i;
        }
        if (!disc_count)
            AppendMenuA(menu, MF_STRING | MF_GRAYED, 0,
                        listed ? "No .ISO or .CUE files on the SD card" : "The SD card's discs can't be read");
        else if (disc_count >= rows - 8)
            AppendMenuA(menu, MF_STRING | MF_GRAYED | MF_MENUBARBREAK, 0, NAME);
        AppendMenuA(menu, MF_STRING | off, ID_TOOLS, "Tools disc (built in)");
        if (lstrcmpiA(S_DISC, "tools") == 0) current = ID_TOOLS;
        if (current) CheckMenuItem(menu, (UINT)current, MF_BYCOMMAND | MF_CHECKED);
        AppendMenuA(menu, MF_SEPARATOR, 0, NULL);
        AppendMenuA(menu, MF_STRING | (S_DISC[0] ? off : MF_GRAYED), ID_EJECT, "&Eject");
        AppendMenuA(menu, MF_STRING | (status[4] ? 0 : MF_GRAYED), ID_VOLUME, "CD music &volume...");
        AppendMenuA(menu, MF_STRING, ID_STATUS, "&Status...");
    } else {
        AppendMenuA(menu, MF_STRING | MF_GRAYED, 0, problem);
    }
    AppendMenuA(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuA(menu, MF_STRING | (starts_with_windows() ? MF_CHECKED : 0), ID_STARTUP, "Start &with Windows");
    AppendMenuA(menu, MF_STRING, ID_EXIT, "E&xit");

    SetForegroundWindow(window); /* or the menu stays when the user clicks elsewhere */
    int id = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON | TPM_RIGHTALIGN | TPM_BOTTOMALIGN, at.x,
                            at.y, 0, window, NULL);
    PostMessageA(window, WM_NULL, 0, 0);
    DestroyMenu(menu);
    busy = FALSE;

    if (id >= ID_DISCS && id < ID_DISCS + disc_count) {
        if (lstrcmpiA(discs[id - ID_DISCS], S_DISC) != 0) change_disc(discs[id - ID_DISCS]);
    } else if (id == ID_TOOLS) {
        if (lstrcmpiA(S_DISC, "tools") != 0) change_disc("tools");
    } else if (id == ID_EJECT) {
        change_disc("none");
    } else if (id == ID_VOLUME) {
        show_volume();
    } else if (id == ID_STATUS) {
        show_status();
    } else if (id == ID_STARTUP) {
        GetModuleFileNameA(NULL, path, sizeof path);
        start_with_windows(starts_with_windows() ? NULL : path);
    } else if (id == ID_EXIT) {
        DestroyWindow(window);
    }
}

static LRESULT CALLBACK window_proc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    if (m == taskbar_created && m) { /* Explorer started again */
        add_icon();
        return 0;
    }
    switch (m) {
        case WM_TRAY:
            if (lp == WM_LBUTTONUP || lp == WM_RBUTTONUP) show_menu();
            return 0;
        case WM_TIMER:
            if (wp == TIMER_CHANGE) check_change();
            if (wp == TIMER_ICON && tray(NIM_ADD)) KillTimer(w, TIMER_ICON);
            return 0;
        case WM_DESTROY:
            if (volume_window) DestroyWindow(volume_window);
            tray(NIM_DELETE);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcA(w, m, wp, lp);
}

/* ---- Starting ---- */

static void install(const char *from) {
    char to[MAX_PATH], folder[MAX_PATH], text[MAX_PATH + 200];
    GetWindowsDirectoryA(folder, sizeof folder - 16);
    wsprintfA(to, "%s%sISBTRAY.EXE", folder, folder[lstrlenA(folder) - 1] == '\\' ? "" : "\\");
    wsprintfA(text,
              "Install the IDE Synth Bay control program on this PC?\n\n"
              "It's copied to %s and starts with Windows.",
              to);
    if (MessageBoxA(NULL, text, NAME, MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    HWND running = FindWindowA(CLASS, NULL);
    if (running) PostMessageA(running, WM_CLOSE, 0, 0);
    BOOL copied = FALSE;
    for (int i = 0; i < 25 && !copied; ++i) { /* the running one takes a moment to go */
        SetFileAttributesA(to, FILE_ATTRIBUTE_NORMAL);
        copied = CopyFileA(from, to, FALSE);
        if (!copied) Sleep(200);
    }
    if (!copied) {
        wsprintfA(text, "Couldn't copy the program to %s (error %d).", to, (int)GetLastError());
        MessageBoxA(NULL, text, NAME, MB_OK | MB_ICONEXCLAMATION);
        return;
    }
    SetFileAttributesA(to, FILE_ATTRIBUTE_NORMAL); /* a CD's files are read-only */
    start_with_windows(to);
    SetCurrentDirectoryA(folder); /* it mustn't start in the CD's */
    if (WinExec(to, SW_SHOW) > 31)
        MessageBoxA(NULL, "Installed. Click the CD icon next to the clock to change the disc.", NAME,
                    MB_OK | MB_ICONINFORMATION);
}

static void run(void) {
    char path[MAX_PATH], root[4];
    MSG m;
    GetModuleFileNameA(NULL, path, sizeof path);
    memcpy(root, path, 3);
    root[3] = 0;
    if (GetDriveTypeA(root) == DRIVE_CDROM) {
        install(path);
        return;
    }
    if (FindWindowA(CLASS, NULL)) return; /* running already */

    InitCommonControls();
    icon = (HICON)LoadImageA(instance, (LPCSTR)MAKEINTRESOURCE(1), IMAGE_ICON, 16, 16, 0);
    WNDCLASSA c;
    memset(&c, 0, sizeof c);
    c.hInstance = instance;
    c.hIcon = LoadIconA(instance, (LPCSTR)MAKEINTRESOURCE(1));
    c.hCursor = LoadCursorA(NULL, (LPCSTR)IDC_ARROW);
    c.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    c.lpfnWndProc = window_proc;
    c.lpszClassName = CLASS;
    if (!RegisterClassA(&c)) return;
    c.lpfnWndProc = volume_proc;
    c.lpszClassName = VOLUME_CLASS;
    if (!RegisterClassA(&c)) return;
    window = CreateWindowExA(WS_EX_TOOLWINDOW, CLASS, NAME, WS_POPUP, 0, 0, 0, 0, NULL, NULL, instance, NULL);
    if (!window) return;
    taskbar_created = RegisterWindowMessageA("TaskbarCreated");
    add_icon();
    int level = saved_level();
    if (level >= 0 && connect_drive() && status[4]) command(VOLUME, (BYTE)level, 0, ASPI_NONE, NULL, 0);

    while (GetMessageA(&m, NULL, 0, 0) > 0) {
        if (volume_window && IsDialogMessageA(volume_window, &m)) continue;
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
}

void __stdcall start(void) {
    instance = GetModuleHandleA(NULL);
    run();
    ExitProcess(0);
}
