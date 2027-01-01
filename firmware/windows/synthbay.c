/* IDE Synth Bay 9x: controls the drive from the system tray of Windows 95 and
   98: changes the CD, sets the CD music's volume and the drive's settings,
   shows what it is doing. Its commands
   go to the CD-ROM drive through ASPI (docs/windows-control.md). It asks the
   drive nothing while its menu and windows are closed.

   Run from a CD it installs itself on the hard disk first: changing the disc
   would pull a running program's own file away. */
#include "aspi.h"

#include <commctrl.h>
#include <shellapi.h>

#define NAME "IDE Synth Bay 9x"
#define FILE_NAME "SYNTHBAY.EXE"
#define OLD_NAME "IDE Synth Bay" /* its first version, ISBTRAY.EXE: install() replaces it */
#define OLD_FILE_NAME "ISBTRAY.EXE"
#define CLASS "IDESynthBayTray"
#define VOLUME_CLASS "IDESynthBayVolume"
#define SETTINGS_CLASS "IDESynthBaySettings"
#define RUN_KEY "Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define OLD_KEY "Software\\IDE Synth Bay" /* where that version kept the volume */

/* The firmware's functions and answers: src/mmc.h, src/bay_control.cpp, src/disc_list.h,
   src/disc_titles.h */
enum { HELLO = 0, STATUS = 2, LIST = 3, REFRESH = 4, DISC = 5, VOLUME = 6, SETTINGS = 7, SET = 8, TITLES = 9 };
enum { READING = 1, READY = 2 };
enum { STATUS_BYTES = 128, LIST_BYTES = 512, SETTINGS_BYTES = 128, SET_BYTES = 80, NAME_BYTES = 66, MAX_DISCS = 256, PROTOCOL = 1 };
enum { LABEL_BYTES = 2 * NAME_BYTES + 4 };
#define S_DISC ((const char *)status + 16)
#define S_NOTE ((const char *)status + 84)
#define SET_DISC ((const char *)settings + 16)
#define SET_SPEED ((const char *)settings + 84)

enum { WM_TRAY = WM_APP + 1 };
enum { TIMER_CHANGE = 1, TIMER_ICON = 2 };
enum { ID_EJECT = 1, ID_TOOLS, ID_VOLUME, ID_SETTINGS, ID_STATUS, ID_STARTUP, ID_EXIT, ID_DISCS = 1000 };

static HINSTANCE instance;
static HWND window, volume_window, slider, settings_window, disc_box, speed_box, light_box;
static HICON icon;
static UINT taskbar_created;
static BOOL connected, busy;
static int changing; /* half seconds left to wait for a disc change */
static Drive drive;
static BYTE hello[33], status[STATUS_BYTES + 1], settings[SETTINGS_BYTES + 1], page[LIST_BYTES];
/* The discs on the card, by the names the menu shows */
typedef struct {
    char name[NAME_BYTES], title[NAME_BYTES]; /* its file's name; its full name, or "" */
} Disc;
static Disc disc_pool[MAX_DISCS], *discs[MAX_DISCS];
static char wanted[LABEL_BYTES];
static int disc_count, last_level;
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

/* The firmware's text is UTF-8, as SynthWifi writes it; Windows 95 has only its
   own code page. Changes it in place to Windows-1252, '?' for a character it
   hasn't. Text that isn't UTF-8 was saved on such a PC, and stays as it is. */
static void from_utf8(char *text) {
    static const struct {
        WORD code;
        BYTE byte;
    } others[] = {{0x20AC, 0x80}, {0x2026, 0x85}, {0x0160, 0x8A}, {0x0152, 0x8C}, {0x017D, 0x8E}, {0x2018, 0x91},
                  {0x2019, 0x92}, {0x201C, 0x93}, {0x201D, 0x94}, {0x2022, 0x95}, {0x2013, 0x96}, {0x2014, 0x97},
                  {0x2122, 0x99}, {0x0161, 0x9A}, {0x0153, 0x9C}, {0x017E, 0x9E}, {0x0178, 0x9F}};
    for (int pass = 0; pass < 2; ++pass) { /* the first only checks it */
        BYTE *to = (BYTE *)text;
        for (const BYTE *p = (const BYTE *)text; *p;) {
            DWORD c = *p++;
            int more = c < 0x80 ? 0 : c >= 0xC2 && c < 0xE0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : c >= 0xF0 && c < 0xF5 ? 3 : -1;
            if (more < 0) return;
            if (more) c &= 0x3Fu >> more;
            while (more--) {
                if ((*p & 0xC0) != 0x80) return;
                c = c << 6 | (*p++ & 0x3F);
            }
            if (!pass) continue;
            if (c >= 0x80 && (c < 0xA0 || c > 0xFF)) {
                BYTE byte = '?';
                for (int i = 0; i < (int)(sizeof others / sizeof others[0]); ++i)
                    if (others[i].code == c) byte = others[i].byte;
                c = byte;
            }
            *to++ = (BYTE)c;
        }
        if (pass) *to = 0;
    }
}

static const char *shown_name(const Disc *d) { return d->title[0] ? d->title : d->name; }

/* Disc `i` as it's shown: its full name if the card has one, else its file's.
   With the file's name too if the disc next to it has the same one (GAME.ISO
   and GAME.CUE share GAME.TXT). */
static void disc_label(int i, char label[LABEL_BYTES]) {
    const char *name = shown_name(discs[i]);
    if (discs[i]->title[0] && ((i && lstrcmpiA(name, shown_name(discs[i - 1])) == 0) ||
                               (i + 1 < disc_count && lstrcmpiA(name, shown_name(discs[i + 1])) == 0)))
        wsprintfA(label, "%s (%s)", name, discs[i]->name);
    else
        lstrcpyA(label, name);
}

static int find_disc(const char *name) { /* -1: it isn't on the card */
    for (int i = 0; i < disc_count; ++i)
        if (lstrcmpiA(discs[i]->name, name) == 0) return i;
    return -1;
}

/* The discs' full names, if the drive has any. Without them the files' names do. */
static void get_titles(int per_page) {
    for (int at = 0; at < disc_count; at += per_page) {
        if (!command(TITLES, (BYTE)(at >> 8), (BYTE)at, ASPI_IN, page, LIST_BYTES) || page[5] != per_page) return;
        for (int i = 0; i < per_page && at + i < disc_count; ++i) {
            char *title = disc_pool[at + i].title;
            memcpy(title, page + 16 + i * NAME_BYTES, NAME_BYTES - 1);
            from_utf8(title);
        }
    }
}

static void sort_discs(void) {
    for (int i = 0; i < disc_count; ++i) {
        Disc *d = &disc_pool[i];
        int at = i;
        while (at && lstrcmpiA(shown_name(d), shown_name(discs[at - 1])) < 0) {
            discs[at] = discs[at - 1];
            --at;
        }
        discs[at] = d;
    }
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
    int total = page[0] | page[1] << 8, per_page = page[5], count = 0;
    BOOL titled = page[6], more = TRUE; /* 0 before 0.37.0-dev.25, which hadn't titles */
    if (total > MAX_DISCS) total = MAX_DISCS;
    if (!per_page || 16 + per_page * NAME_BYTES > LIST_BYTES) return FALSE;
    while (more && count < total) {
        if (count && !command(LIST, (BYTE)(count >> 8), (BYTE)count, ASPI_IN, page, LIST_BYTES)) return FALSE;
        for (int i = 0; i < per_page && count < total; ++i) {
            Disc *d = &disc_pool[count];
            memset(d, 0, sizeof *d);
            memcpy(d->name, page + 16 + i * NAME_BYTES, NAME_BYTES - 1);
            more = d->name[0] != 0; /* or the list got shorter meanwhile */
            if (!more) break;
            ++count;
        }
    }
    disc_count = count;
    if (titled) get_titles(per_page);
    sort_discs();
    return TRUE;
}

static BOOL get_settings(void) {
    memset(settings, 0, sizeof settings);
    return command(SETTINGS, 0, 0, ASPI_IN, settings, SETTINGS_BYTES);
}

/* Saves one setting on the SD card, and waits until it is. */
static BOOL save_setting(const char *key, const char *value) {
    static char line[SET_BYTES + 60];
    memset(line, 0, sizeof line);
    int n = wsprintfA(line, "%s=%s", key, value);
    if (n > SET_BYTES || !command(SET, 0, 0, ASPI_OUT, line, (WORD)((n + 1) & ~1))) return FALSE;
    for (int i = 0; i < 100; ++i) {
        if (!get_settings()) return FALSE;
        if (!settings[0]) return settings[1] == 1;
        Sleep(50);
    }
    return FALSE;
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

/* ---- The volume window ---- */

/* The slider's 0-100 as a level of 0-255, squared: nearer to how loud it
   sounds (drive_config::volumeLevel) */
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
        case WM_DESTROY: {
            /* Saved once, as the window closes: it's then the volume at power-on too */
            char value[8];
            int pos = (int)SendMessageA(slider, TBM_GETPOS, 0, 0);
            volume_window = NULL;
            if (get_settings() && settings[2] != pos) {
                wsprintfA(value, "%d", pos);
                if (!save_setting("cd_volume", value))
                    say("The volume is set, but couldn't be saved on the SD card: it lasts until the power goes off.",
                        MB_ICONEXCLAMATION);
            }
            return 0;
        }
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

/* ---- The settings window ---- */

static const struct {
    const char *value, *text;
} speeds[] = {
    {"off", "As fast as it can"},
    {"stepper85", "Like a 1985 stepper drive (slowest)"},
    {"voice91", "Like a 1991 drive"},
    {"voice97", "Like a 1997 drive"},
    {"fdb05", "Like a 2005 drive"},
    {"synth", "Like the drive the IDE Synth is playing"},
};
enum { SPEEDS = sizeof speeds / sizeof speeds[0] };
/* activity_light, in the order of the firmware's activity_light::Setting. The
   drives are named by what they are: this program needs the CD-ROM, so it's
   either beside a hard disk or alone. */
static const char *const lights[] = {"both", "primary", "secondary"};
static const char *const light_texts[2][3] = {
    {"Both drives", "The primary drive only (CD-ROM)", "The secondary drive only"},
    {"Both drives", "The primary drive only (hard disk)", "The secondary drive only (CD-ROM)"},
};
enum { LIGHTS = 3 };
static int disc_was, speed_was, light_was;

static HWND control(const char *class, const char *text, DWORD style, int x, int y, int cx, int cy, int id) {
    HWND w = CreateWindowExA(lstrcmpiA(class, "COMBOBOX") ? 0 : WS_EX_CLIENTEDGE, class, text, WS_CHILD | WS_VISIBLE | style, x,
                             y, cx, cy, settings_window, (HMENU)(INT_PTR)id, instance, NULL);
    SendMessageA(w, WM_SETFONT, (WPARAM)GetStockObject(ANSI_VAR_FONT), 0);
    return w;
}

static void save_settings(void) {
    char name[NAME_BYTES];
    int disc = (int)SendMessageA(disc_box, CB_GETCURSEL, 0, 0), speed = (int)SendMessageA(speed_box, CB_GETCURSEL, 0, 0),
        light = (int)SendMessageA(light_box, CB_GETCURSEL, 0, 0), failures = 0;
    const char *failed = NULL;
    HCURSOR before = SetCursor(LoadCursorA(NULL, (LPCSTR)IDC_WAIT));
    if (speed >= 0 && speed != speed_was && !save_setting("seek_timing", speeds[speed].value)) {
        failed = "The hard disk's speed";
        ++failures;
    }
    if (light >= 0 && light != light_was && !save_setting("activity_light", lights[light])) {
        failed = "The disk light's setting";
        ++failures;
    }
    /* By its place in the list: the discs, then the tools disc, then one that's not on the card */
    if (disc >= 0 && disc != disc_was && disc <= disc_count) {
        lstrcpyA(name, disc < disc_count ? discs[disc]->name : "tools");
        if (!save_setting("cdrom", name)) {
            failed = "The disc at power-on";
            ++failures;
        }
    }
    SetCursor(before);
    DestroyWindow(settings_window);
    if (failed) {
        char s[200];
        wsprintfA(s, "%s couldn't be saved on the SD card.", failures > 1 ? "Some of the settings" : failed);
        say(s, MB_ICONEXCLAMATION);
    }
}

static LRESULT CALLBACK settings_proc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
        case WM_SETFOCUS:
            SetFocus(speed_box);
            return 0;
        case WM_COMMAND:
            if (LOWORD(wp) == IDOK) save_settings();
            if (LOWORD(wp) == IDCANCEL) DestroyWindow(w);
            return 0;
        case WM_DESTROY:
            settings_window = NULL;
            return 0;
    }
    return DefWindowProcA(w, m, wp, lp);
}

static void show_settings(void) {
    if (settings_window) {
        SetForegroundWindow(settings_window);
        return;
    }
    if (!get_settings()) {
        say("The drive's settings can't be read.", MB_ICONEXCLAMATION);
        return;
    }
    RECT r = {0, 0, 330, 250};
    DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    AdjustWindowRect(&r, style, FALSE);
    int cx = r.right - r.left, cy = r.bottom - r.top;
    settings_window = CreateWindowExA(0, SETTINGS_CLASS, NAME " settings", style, (GetSystemMetrics(SM_CXSCREEN) - cx) / 2,
                                      (GetSystemMetrics(SM_CYSCREEN) - cy) / 2, cx, cy, NULL, NULL, instance, NULL);
    if (!settings_window) return;
    DWORD box = WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST;
    control("STATIC", "&Hard disk speed (from now on):", 0, 12, 12, 306, 16, 0);
    speed_box = control("COMBOBOX", "", box, 12, 30, 306, 160, 100);
    control("STATIC", "Disk &light flashes for:", 0, 12, 66, 306, 16, 0);
    light_box = control("COMBOBOX", "", box, 12, 84, 306, 100, 102);
    control("STATIC", "&Disc in the CD-ROM drive when the PC is switched on:", 0, 12, 120, 306, 16, 0);
    disc_box = control("COMBOBOX", "", box, 12, 138, 306, 200, 101);
    control("STATIC", "Saved on the SD card. The CD music's volume is saved when you close its own window.", 0, 12, 172, 306, 32, 0);
    control("BUTTON", "OK", WS_TABSTOP | BS_DEFPUSHBUTTON, 154, 214, 78, 24, IDOK);
    control("BUTTON", "Cancel", WS_TABSTOP, 240, 214, 78, 24, IDCANCEL);

    speed_was = -1;
    for (int i = 0; i < SPEEDS; ++i) {
        SendMessageA(speed_box, CB_ADDSTRING, 0, (LPARAM)speeds[i].text);
        if (lstrcmpiA(speeds[i].value, SET_SPEED) == 0) speed_was = i;
    }
    for (int i = 0; i < LIGHTS; ++i) SendMessageA(light_box, CB_ADDSTRING, 0, (LPARAM)light_texts[settings[5] & 1][i]);
    light_was = settings[4] <= LIGHTS ? settings[4] - 1 : -1; /* 0, so none: firmware without the setting */
    for (int i = 0; i < disc_count; ++i) {
        char label[LABEL_BYTES];
        disc_label(i, label);
        SendMessageA(disc_box, CB_ADDSTRING, 0, (LPARAM)label);
    }
    disc_was = find_disc(SET_DISC);
    SendMessageA(disc_box, CB_ADDSTRING, 0, (LPARAM) "Tools disc (built in)");
    if (lstrcmpiA(SET_DISC, "tools") == 0) disc_was = disc_count;
    if (disc_was < 0) {
        char s[NAME_BYTES + 40];
        wsprintfA(s, lstrcmpiA(SET_DISC, "none") ? "%s (not on the SD card)" : "Test disc (built in)", SET_DISC);
        SendMessageA(disc_box, CB_ADDSTRING, 0, (LPARAM)s);
        disc_was = disc_count + 1;
    }
    SendMessageA(speed_box, CB_SETCURSEL, (WPARAM)speed_was, 0);
    SendMessageA(light_box, CB_SETCURSEL, (WPARAM)light_was, 0);
    SendMessageA(disc_box, CB_SETCURSEL, (WPARAM)disc_was, 0);
    EnableWindow(light_box, light_was >= 0);
    EnableWindow(disc_box, settings[3]); /* off: HDDSYNTH.INI's device1 names the disc itself */
    ShowWindow(settings_window, SW_SHOW);
    SetForegroundWindow(settings_window);
    SetFocus(speed_box);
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

static void change_disc(const char *name, const char *label) {
    static char data[64];
    int n = lstrlenA(name);
    memset(data, 0, sizeof data);
    memcpy(data, name, (size_t)n);
    lstrcpyA(wanted, label);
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
    int i = find_disc(S_DISC);
    if (i >= 0 && discs[i]->title[0])
        wsprintfA(s, "Firmware %s\n\nDisc: %s (%s)\n", (const char *)hello + 8, discs[i]->title, disc);
    else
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
    char label[LABEL_BYTES], text[2 * LABEL_BYTES], path[MAX_PATH];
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
            disc_label(i, label);
            for (const char *p = label; *p; ++p) {
                if (*p == '&') *t++ = '&';
                *t++ = *p;
            }
            *t = 0;
            AppendMenuA(menu, MF_STRING | off | (i && i % rows == 0 ? MF_MENUBARBREAK : 0), (UINT)(ID_DISCS + i), text);
        }
        if (find_disc(S_DISC) >= 0) current = ID_DISCS + find_disc(S_DISC);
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
        AppendMenuA(menu, MF_STRING, ID_SETTINGS, "Se&ttings...");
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
        const char *name = discs[id - ID_DISCS]->name;
        disc_label(id - ID_DISCS, label);
        if (lstrcmpiA(name, S_DISC) != 0) change_disc(name, label);
    } else if (id == ID_TOOLS) {
        if (lstrcmpiA(S_DISC, "tools") != 0) change_disc("tools", "The tools disc");
    } else if (id == ID_EJECT) {
        change_disc("none", "No disc");
    } else if (id == ID_VOLUME) {
        show_volume();
    } else if (id == ID_SETTINGS) {
        show_settings();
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
            if (settings_window) DestroyWindow(settings_window);
            tray(NIM_DELETE);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcA(w, m, wp, lp);
}

/* ---- Starting ---- */

/* This program's first version: its file, its start-up entry and its volume. */
static void remove_old(const char *folder, const char *slash) {
    char old[MAX_PATH];
    HKEY k;
    wsprintfA(old, "%s%s" OLD_FILE_NAME, folder, slash);
    if (GetFileAttributesA(old) != 0xFFFFFFFF)
        for (int i = 0; i < 15 && !DeleteFileA(old); ++i) Sleep(200); /* it may still be closing */
    if (RegOpenKeyExA(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_WRITE, &k) == ERROR_SUCCESS) {
        RegDeleteValueA(k, OLD_NAME);
        RegCloseKey(k);
    }
    RegDeleteKeyA(HKEY_CURRENT_USER, OLD_KEY);
}

static void install(const char *from) {
    char to[MAX_PATH], folder[MAX_PATH], text[MAX_PATH + 200];
    GetWindowsDirectoryA(folder, sizeof folder - 20);
    const char *slash = folder[lstrlenA(folder) - 1] == '\\' ? "" : "\\";
    wsprintfA(to, "%s%s" FILE_NAME, folder, slash);
    wsprintfA(text,
              "Install " NAME " on this PC?\n\n"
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
    remove_old(folder, slash);
    SetCurrentDirectoryA(folder); /* it mustn't start in the CD's */
    if (WinExec(to, SW_SHOW) > 31)
        MessageBoxA(NULL, "Installed. Click its icon next to the clock to change the disc.", NAME,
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
    c.lpfnWndProc = settings_proc;
    c.lpszClassName = SETTINGS_CLASS;
    if (!RegisterClassA(&c)) return;
    window = CreateWindowExA(WS_EX_TOOLWINDOW, CLASS, NAME, WS_POPUP, 0, 0, 0, 0, NULL, NULL, instance, NULL);
    if (!window) return;
    taskbar_created = RegisterWindowMessageA("TaskbarCreated");
    add_icon();

    while (GetMessageA(&m, NULL, 0, 0) > 0) {
        if (volume_window && IsDialogMessageA(volume_window, &m)) continue;
        if (settings_window && IsDialogMessageA(settings_window, &m)) continue;
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
}

void __stdcall start(void) {
    instance = GetModuleHandleA(NULL);
    run();
    ExitProcess(0);
}
