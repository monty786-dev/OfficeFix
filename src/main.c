/*
 * Office 2010 Winlator Helper  -  window application (pure Win32, no .NET)
 *
 * Run it INSIDE a Winlator / Wine container. It gives you a small panel with
 * four steps:
 *   1. Check container      environment report (Wine/Windows version, DLLs, leftovers)
 *   2. Apply fixes          small reversible HKCU Wine tweaks + folders Office uses
 *   3. Install Office       finds your media, runs setup.exe, collects + explains the logs
 *      Diagnose             replays the package that failed with FULL msiexec logging
 *   4. First-run tweaks     after a successful install
 *
 * It contains no Microsoft files, product keys or activation tools.
 * Setup logs contain your product key (and an encoded copy of it); every log
 * this program copies is passed through a redactor first.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "log_analyzer.h"

#define APP_NAME  "Office 2010 Winlator Helper"
#define APP_VER   "2.0.0"
#define STATE_DIR "C:\\OfficeHelper"
#define UNDO_FILE STATE_DIR "\\undo.ini"

/* ---------------------------------------------------------------- ids */
enum {
    ID_SETUP = 101, ID_BROWSE, ID_FIND, ID_LOGIN, ID_BROWSELOG, ID_ARGS, ID_USEMSP,
    ID_SCAN = 111, ID_FIX, ID_INSTALL, ID_DIAG, ID_POST, ID_UNDO,
    ID_LBL1 = 121, ID_LBL2, ID_LBL3, ID_STATUS, ID_LOG
};
enum { OP_SCAN = 1, OP_FIX, OP_INSTALL, OP_DIAG, OP_POST, OP_UNDO, OP_FIND };

#define WM_APP_LOG     (WM_APP + 1)   /* lParam = malloc'd text, CRLF line ends */
#define WM_APP_STATUS  (WM_APP + 2)   /* lParam = malloc'd text                  */
#define WM_APP_DONE    (WM_APP + 3)
#define WM_APP_SETPATH (WM_APP + 4)   /* lParam = malloc'd path                  */

/* -------------------------------------------------------------- state */
static FILE            *g_rep = NULL;        /* report.txt                      */
static char             g_outdir[MAX_PATH];  /* report.txt + logs\ live here     */
static CRITICAL_SECTION g_cs;
static HWND             g_hwnd = NULL;       /* NULL = headless                  */
static HFONT            g_font, g_mono;
static volatile LONG    g_busy = 0;
static char             g_status_base[300] = "Ready";
static DWORD            g_t0;

static char g_setup[MAX_PATH], g_logpath[MAX_PATH], g_args[512];
static int  g_usemsp = 0;

/* ------------------------------------------------------------ logging */
static char *dup_crlf(const char *s)
{
    size_t n = strlen(s), i, j = 0;
    char *m = (char *)malloc(n * 2 + 3);
    if (!m) return NULL;
    for (i = 0; i < n; i++) {
        if (s[i] == '\n' && (i == 0 || s[i - 1] != '\r')) m[j++] = '\r';
        m[j++] = s[i];
    }
    if (j < 2 || m[j - 1] != '\n') { m[j++] = '\r'; m[j++] = '\n'; }
    m[j] = '\0';
    return m;
}

static void say(const char *fmt, ...)
{
    static char buf[12288];
    va_list ap;
    char *m;

    EnterCriticalSection(&g_cs);
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (g_rep) { fputs(buf, g_rep); fputc('\n', g_rep); fflush(g_rep); }
    m = g_hwnd ? dup_crlf(buf) : NULL;
    LeaveCriticalSection(&g_cs);
    if (m) PostMessageA(g_hwnd, WM_APP_LOG, 0, (LPARAM)m);
}

static void set_status(const char *fmt, ...)
{
    char buf[300];
    char *m;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (!g_hwnd) return;
    m = (char *)malloc(strlen(buf) + 1);
    if (m) { strcpy(m, buf); PostMessageA(g_hwnd, WM_APP_STATUS, 0, (LPARAM)m); }
}

/* ------------------------------------------------------------ helpers */
static int is_dir(const char *p)
{
    DWORD a = GetFileAttributesA(p);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static int is_file(const char *p)
{
    DWORD a = GetFileAttributesA(p);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static void make_dirs(const char *path)
{
    char tmp[MAX_PATH];
    size_t i;
    snprintf(tmp, sizeof tmp, "%s", path);
    for (i = 3; tmp[i]; i++)
        if (tmp[i] == '\\') { tmp[i] = '\0'; CreateDirectoryA(tmp, NULL); tmp[i] = '\\'; }
    CreateDirectoryA(tmp, NULL);
}

/* directory part of a path; `out` may be the same buffer as `file` */
static void dir_of(const char *file, char *out, size_t cap)
{
    char *slash;
    if (out != file) snprintf(out, cap, "%s", file);
    slash = strrchr(out, '\\');
    if (slash) *slash = '\0';
}

static const char *base_of(const char *path)
{
    const char *s = strrchr(path, '\\');
    return s ? s + 1 : path;
}

static int contains(const unsigned char *buf, size_t n, const char *needle)
{
    size_t m = strlen(needle), i;
    if (m > n) return 0;
    for (i = 0; i + m <= n; i++)
        if (memcmp(buf + i, needle, m) == 0) return 1;
    return 0;
}

static int has_ext(const char *name, const char *ext)
{
    size_t a = strlen(name), b = strlen(ext);
    return a > b && _stricmp(name + a - b, ext) == 0;
}

static void choose_outdir(void)
{
    char exe[MAX_PATH], probe[MAX_PATH];

    /* Prefer the folder the exe lives in: on D: (Android storage) you can open
       report.txt without root. Fall back to inside the container. */
    GetModuleFileNameA(NULL, exe, sizeof exe);
    dir_of(exe, exe, sizeof exe);
    snprintf(g_outdir, sizeof g_outdir, "%s\\OfficeHelper-logs", exe);
    make_dirs(g_outdir);
    snprintf(probe, sizeof probe, "%s\\report.txt", g_outdir);
    g_rep = fopen(probe, "w");
    if (!g_rep) {
        snprintf(g_outdir, sizeof g_outdir, "%s", STATE_DIR);
        make_dirs(g_outdir);
        snprintf(probe, sizeof probe, "%s\\report.txt", g_outdir);
        g_rep = fopen(probe, "w");
    }
}

/* ------------------------------------------------------- registry tweaks */
/* HKEY_CURRENT_USER only; originals saved to undo.ini before the first change. */
typedef struct {
    char        key[160];
    const char *name;
    DWORD       type;       /* REG_SZ or REG_DWORD */
    const char *sval;
    DWORD       dval;
    int         phase;      /* 0 = before Setup, 1 = after a successful install */
} Tweak;

static Tweak g_tw[64];
static int   g_ntw = 0;

static void add_sz(const char *key, const char *name, const char *val, int phase)
{
    Tweak *t = &g_tw[g_ntw++];
    snprintf(t->key, sizeof t->key, "%s", key);
    t->name = name; t->type = REG_SZ; t->sval = val; t->dval = 0; t->phase = phase;
}

static void add_dw(const char *key, const char *name, DWORD val, int phase)
{
    Tweak *t = &g_tw[g_ntw++];
    snprintf(t->key, sizeof t->key, "%s", key);
    t->name = name; t->type = REG_DWORD; t->sval = NULL; t->dval = val; t->phase = phase;
}

static void build_tweaks(void)
{
    static const char *exes[] = {
        "setup.exe", "msiexec.exe", "ose.exe",
        "winword.exe", "excel.exe", "powerpnt.exe", "outlook.exe",
        "msaccess.exe", "mspub.exe", "onenote.exe", "infopath.exe", NULL
    };
    char key[160];
    int i;
    g_ntw = 0;
    for (i = 0; exes[i]; i++) {   /* Windows 7 mode for Office binaries only */
        snprintf(key, sizeof key, "Software\\Wine\\AppDefaults\\%s", exes[i]);
        add_sz(key, "Version", "win7", 0);
    }
    add_sz("Software\\Wine\\DllOverrides", "winemenubuilder.exe", "", 0);
    add_dw("Software\\Microsoft\\Office\\14.0\\Registration", "AcceptAllEulas", 1, 1);
    add_dw("Software\\Microsoft\\Office\\14.0\\Common\\General", "ShownFirstRunOptin", 1, 1);
    add_dw("Software\\Microsoft\\Office\\14.0\\Common\\Graphics", "DisableHardwareAcceleration", 1, 1);
}

static void record_original(int i)
{
    const Tweak *t = &g_tw[i];
    char sec[16], probe[8], old[520] = "", num[16];
    HKEY h;
    DWORD type = 0, sz;
    BYTE buf[512];
    int existed = 0;

    snprintf(sec, sizeof sec, "t%d", i);
    if (GetPrivateProfileStringA(sec, "key", "", probe, sizeof probe, UNDO_FILE) > 0)
        return;                       /* keep the FIRST recorded original */

    if (RegOpenKeyExA(HKEY_CURRENT_USER, t->key, 0, KEY_QUERY_VALUE, &h) == ERROR_SUCCESS) {
        sz = sizeof buf - 1;
        if (RegQueryValueExA(h, t->name, NULL, &type, buf, &sz) == ERROR_SUCCESS) {
            existed = 1;
            if (type == REG_DWORD && sz >= sizeof(DWORD)) {
                DWORD d;
                memcpy(&d, buf, sizeof d);
                snprintf(old, sizeof old, "%lu", (unsigned long)d);
            } else if (type == REG_SZ) {
                buf[sz] = '\0';
                snprintf(old, sizeof old, "%s", (const char *)buf);
            }
        }
        RegCloseKey(h);
    }
    WritePrivateProfileStringA(sec, "key", t->key, UNDO_FILE);
    WritePrivateProfileStringA(sec, "name", t->name, UNDO_FILE);
    snprintf(num, sizeof num, "%d", existed);
    WritePrivateProfileStringA(sec, "existed", num, UNDO_FILE);
    snprintf(num, sizeof num, "%lu", (unsigned long)type);
    WritePrivateProfileStringA(sec, "type", num, UNDO_FILE);
    WritePrivateProfileStringA(sec, "old", old, UNDO_FILE);
}

static int apply_phase(int phase)
{
    int i, ok = 0, bad = 0;
    make_dirs(STATE_DIR);
    for (i = 0; i < g_ntw; i++) {
        const Tweak *t = &g_tw[i];
        HKEY h;
        DWORD disp;
        LONG rc;
        if (t->phase != phase) continue;
        record_original(i);
        rc = RegCreateKeyExA(HKEY_CURRENT_USER, t->key, 0, NULL, 0, KEY_SET_VALUE, NULL, &h, &disp);
        if (rc != ERROR_SUCCESS) { say("  [FAIL] cannot open HKCU\\%s (error %ld)", t->key, (long)rc); bad++; continue; }
        if (t->type == REG_SZ)
            rc = RegSetValueExA(h, t->name, 0, REG_SZ, (const BYTE *)t->sval, (DWORD)strlen(t->sval) + 1);
        else
            rc = RegSetValueExA(h, t->name, 0, REG_DWORD, (const BYTE *)&t->dval, sizeof t->dval);
        RegCloseKey(h);
        if (rc == ERROR_SUCCESS) { ok++; say("  [ OK ] HKCU\\%s  %s", t->key, t->name); }
        else { bad++; say("  [FAIL] HKCU\\%s  %s (error %ld)", t->key, t->name, (long)rc); }
    }
    say("  %d applied, %d failed", ok, bad);
    return bad == 0;
}

static void do_undo(void)
{
    int i, n = 0;
    say("Undoing tweaks recorded in %s", UNDO_FILE);
    for (i = 0; i < 256; i++) {
        char sec[16], key[200], name[200], old[520];
        int existed, type;
        HKEY h;
        LONG rc = ERROR_SUCCESS;

        snprintf(sec, sizeof sec, "t%d", i);
        if (GetPrivateProfileStringA(sec, "key", "", key, sizeof key, UNDO_FILE) == 0) continue;
        GetPrivateProfileStringA(sec, "name", "", name, sizeof name, UNDO_FILE);
        GetPrivateProfileStringA(sec, "old", "", old, sizeof old, UNDO_FILE);
        existed = (int)GetPrivateProfileIntA(sec, "existed", 0, UNDO_FILE);
        type    = (int)GetPrivateProfileIntA(sec, "type", 0, UNDO_FILE);

        if (RegOpenKeyExA(HKEY_CURRENT_USER, key, 0, KEY_SET_VALUE, &h) != ERROR_SUCCESS) {
            say("  [skip] HKCU\\%s no longer exists", key);
            continue;
        }
        if (!existed) rc = RegDeleteValueA(h, name);
        else if (type == REG_SZ) rc = RegSetValueExA(h, name, 0, REG_SZ, (const BYTE *)old, (DWORD)strlen(old) + 1);
        else if (type == REG_DWORD) { DWORD d = (DWORD)strtoul(old, NULL, 10); rc = RegSetValueExA(h, name, 0, REG_DWORD, (const BYTE *)&d, sizeof d); }
        else { say("  [skip] HKCU\\%s  %s had an unsupported type; left as is", key, name); RegCloseKey(h); continue; }
        RegCloseKey(h);
        say("  [%s] restored HKCU\\%s  %s", rc == ERROR_SUCCESS ? " OK " : "FAIL", key, name);
        n++;
    }
    DeleteFileA(UNDO_FILE);
    say("  %d value(s) processed", n);
}

static void ensure_dirs(void)
{
    static const char *dirs[] = {
        "C:\\MSOCache\\All Users",
        "C:\\windows\\Installer",
        "C:\\ProgramData\\Microsoft\\Windows\\Start Menu\\Programs",
        "C:\\Program Files\\Common Files\\Microsoft Shared",
        "C:\\Program Files (x86)\\Common Files\\Microsoft Shared",
        "C:\\Program Files\\Microsoft Office",
        "C:\\Program Files (x86)\\Microsoft Office",
        NULL
    };
    int i;
    for (i = 0; dirs[i]; i++) {
        if (is_dir(dirs[i])) say("  [exists ] %s", dirs[i]);
        else { make_dirs(dirs[i]); say("  [%s] %s", is_dir(dirs[i]) ? "created" : " FAIL ", dirs[i]); }
    }
}

/* ------------------------------------------------------ environment report */
static const char *dll_kind(const char *path, DWORD *size)
{
    unsigned char buf[512];
    size_t n;
    long len;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    n = fread(buf, 1, sizeof buf, f);
    fseek(f, 0, SEEK_END);
    len = ftell(f);
    fclose(f);
    *size = len > 0 ? (DWORD)len : 0;
    if (contains(buf, n, "Wine builtin DLL"))     return "Wine builtin";
    if (contains(buf, n, "Wine placeholder DLL")) return "Wine placeholder";
    return "native/other";
}

static int reg_exists(HKEY root, const char *key, REGSAM view)
{
    HKEY h;
    if (RegOpenKeyExA(root, key, 0, KEY_QUERY_VALUE | view, &h) == ERROR_SUCCESS) { RegCloseKey(h); return 1; }
    return 0;
}

static int count_entries(const char *dir)
{
    WIN32_FIND_DATAA fd;
    char pat[MAX_PATH];
    HANDLE h;
    int n = 0;
    snprintf(pat, sizeof pat, "%s\\*", dir);
    h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do { if (strcmp(fd.cFileName, ".") && strcmp(fd.cFileName, "..")) n++; } while (FindNextFileA(h, &fd));
    FindClose(h);
    return n;
}

static void report_environment(void)
{
    typedef const char *(__cdecl *wine_get_version_t)(void);
    typedef LONG (WINAPI *rtl_get_version_t)(OSVERSIONINFOW *);
    static const char *dlls[] = {
        "msxml6.dll", "msxml3.dll", "msi.dll", "riched20.dll",
        "gdiplus.dll", "usp10.dll", "mscoree.dll", "mshtml.dll", NULL
    };
    HMODULE nt = GetModuleHandleA("ntdll.dll");
    wine_get_version_t wgv = nt ? (wine_get_version_t)GetProcAddress(nt, "wine_get_version") : NULL;
    rtl_get_version_t rgv = nt ? (rtl_get_version_t)GetProcAddress(nt, "RtlGetVersion") : NULL;
    OSVERSIONINFOW vi;
    SYSTEM_INFO si;
    MEMORYSTATUSEX ms;
    ULARGE_INTEGER freeb, totalb, totfree;
    char win[MAX_PATH], tmp[MAX_PATH], p[MAX_PATH], val[128];
    HKEY h;
    DWORD i, n, sz;
    int d;

    say("=== %s %s (%s build) ===", APP_NAME, APP_VER, sizeof(void *) == 8 ? "x64" : "x86");
#ifndef _WIN64
    say("NOTE: 32-bit build - Wine redirects system32 to syswow64 for this process. Prefer the x64 build.");
#endif
    say("Wine version     : %s", wgv ? wgv() : "not Wine (or version not exported)");
    memset(&vi, 0, sizeof vi);
    vi.dwOSVersionInfoSize = sizeof vi;
    if (rgv && rgv(&vi) == 0)
        say("Windows reported : %lu.%lu build %lu", (unsigned long)vi.dwMajorVersion,
            (unsigned long)vi.dwMinorVersion, (unsigned long)vi.dwBuildNumber);
    GetNativeSystemInfo(&si);
    say("CPU architecture : %s",
        si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_AMD64 ? "x86-64" :
        si.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_INTEL ? "x86 (32-bit only)" : "other");
    GetWindowsDirectoryA(win, sizeof win);
    snprintf(p, sizeof p, "%s\\syswow64", win);
    say("WoW64 layout     : %s", is_dir(p) ? "yes (syswow64 present - 64-bit prefix)" : "no (32-bit prefix)");

    ms.dwLength = sizeof ms;
    if (GlobalMemoryStatusEx(&ms))
        say("RAM              : %lu MB total, %lu MB free",
            (unsigned long)(ms.ullTotalPhys >> 20), (unsigned long)(ms.ullAvailPhys >> 20));
    if (GetDiskFreeSpaceExA("C:\\", &freeb, &totalb, &totfree)) {
        unsigned long mb = (unsigned long)(freeb.QuadPart >> 20);
        say("Free space on C: : %lu MB%s", mb,
            mb < 6144 ? "   <-- LOW: Office 2010 needs ~3 GB plus a similar amount for MSOCache" : "");
    }
    GetTempPathA(sizeof tmp, tmp);
    say("TEMP             : %s", tmp);

    say("Wine global Windows version (HKCU\\Software\\Wine\\Version):");
    if (RegOpenKeyExA(HKEY_CURRENT_USER, "Software\\Wine", 0, KEY_QUERY_VALUE, &h) == ERROR_SUCCESS) {
        sz = sizeof val - 1;
        if (RegQueryValueExA(h, "Version", NULL, NULL, (BYTE *)val, &sz) == ERROR_SUCCESS) { val[sz] = '\0'; say("  %s", val); }
        else say("  (not set - Wine default)");
        RegCloseKey(h);
    }
    say("DLL overrides (HKCU\\Software\\Wine\\DllOverrides):");
    if (RegOpenKeyExA(HKEY_CURRENT_USER, "Software\\Wine\\DllOverrides", 0, KEY_QUERY_VALUE, &h) == ERROR_SUCCESS) {
        for (i = 0;; i++) {
            char nm[128];
            n = sizeof nm; sz = sizeof val - 1;
            if (RegEnumValueA(h, i, nm, &n, NULL, NULL, (BYTE *)val, &sz) != ERROR_SUCCESS) break;
            val[sz < sizeof val ? sz : sizeof val - 1] = '\0';
            say("  %-24s = \"%s\"", nm, val);
        }
        RegCloseKey(h);
    } else say("  (none)");

    say("Key DLLs (heuristic: 'Wine builtin' vs real native file):");
    for (i = 0; dlls[i]; i++)
        for (d = 0; d < 2; d++) {
            static const char *sub[2] = { "system32", "syswow64" };
            DWORD fsz = 0;
            const char *kind;
            snprintf(p, sizeof p, "%s\\%s\\%s", win, sub[d], dlls[i]);
            kind = dll_kind(p, &fsz);
            if (kind) say("  %-12s %-9s %-16s %lu KB", dlls[i], sub[d], kind, (unsigned long)(fsz / 1024));
            else      say("  %-12s %-9s MISSING", dlls[i], sub[d]);
        }

    say("Leftovers from earlier attempts:");
    say("  HKLM\\SOFTWARE\\Microsoft\\Office\\14.0 (64-bit view): %s",
        reg_exists(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Office\\14.0", KEY_WOW64_64KEY) ? "present" : "absent");
    say("  HKLM\\SOFTWARE\\Microsoft\\Office\\14.0 (32-bit view): %s",
        reg_exists(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Office\\14.0", KEY_WOW64_32KEY) ? "present" : "absent");
    say("  Uninstall entry Office14.PROPLUS            : %s",
        reg_exists(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Office14.PROPLUS", KEY_WOW64_32KEY) ||
        reg_exists(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Office14.PROPLUS", KEY_WOW64_64KEY) ? "present" : "absent");
    say("  C:\\MSOCache\\All Users entries                 : %d", count_entries("C:\\MSOCache\\All Users"));
    say("  WINWORD.EXE already installed               : %s",
        is_file("C:\\Program Files (x86)\\Microsoft Office\\Office14\\WINWORD.EXE") ||
        is_file("C:\\Program Files\\Microsoft Office\\Office14\\WINWORD.EXE") ? "yes" : "no");
    say("");
}

/* ------------------------------------------------------------ find media */
static int scan_dir(const char *dir, int depth, DWORD deadline, char *out, size_t cap)
{
    char probe[MAX_PATH], pat[MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE h;

    snprintf(probe, sizeof probe, "%s\\setup.exe", dir);
    if (is_file(probe)) {
        snprintf(pat, sizeof pat, "%s\\ProPlus.WW", dir);
        if (is_dir(pat)) { snprintf(out, cap, "%s", probe); return 1; }
    }
    if (depth <= 0 || GetTickCount() > deadline) return 0;

    snprintf(pat, sizeof pat, "%s\\*", dir);
    h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        char sub[MAX_PATH];
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (fd.cFileName[0] == '.' || _stricmp(fd.cFileName, "Android") == 0) continue;
        snprintf(sub, sizeof sub, "%s\\%s", dir, fd.cFileName);
        if (scan_dir(sub, depth - 1, deadline, out, cap)) { FindClose(h); return 1; }
    } while (FindNextFileA(h, &fd) && GetTickCount() <= deadline);
    FindClose(h);
    return 0;
}

static int find_setup_auto(char *out, size_t cap)
{
    DWORD drives = GetLogicalDrives(), deadline = GetTickCount() + 20000;
    char root[8];
    int i;
    say("Searching drives D: to Y: (3 folder levels, max 20 s) for setup.exe + ProPlus.WW ...");
    for (i = 3; i < 25; i++) {          /* D..Y; C is the container, Z is the Linux root */
        if (!(drives & (1u << i))) continue;
        snprintf(root, sizeof root, "%c:", 'A' + i);
        if (scan_dir(root, 3, deadline, out, cap)) { say("  found: %s", out); return 1; }
        if (GetTickCount() > deadline) break;
    }
    say("  not found. Use the Browse button to pick setup.exe.");
    return 0;
}

/* look for a file by name: dir\ProPlus.WW\name, dir\name, then 2 levels down */
static int find_file_under(const char *dir, const char *name, int depth, char *out, size_t cap)
{
    char p[MAX_PATH], pat[MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE h;

    snprintf(p, sizeof p, "%s\\%s", dir, name);
    if (is_file(p)) { snprintf(out, cap, "%s", p); return 1; }
    if (depth <= 0) return 0;
    snprintf(pat, sizeof pat, "%s\\*", dir);
    h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.') continue;
        snprintf(p, sizeof p, "%s\\%s", dir, fd.cFileName);
        if (find_file_under(p, name, depth - 1, out, cap)) { FindClose(h); return 1; }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return 0;
}

static void validate_media(const char *setup)
{
    char dir[MAX_PATH], p[MAX_PATH];
    static const char *must[] = { "ProPlus.WW", "ProPlus.WW\\ProPlusWW.msi", "ProPlus.WW\\Office64WW.msi", NULL };
    int i;
    dir_of(setup, dir, sizeof dir);
    say("Office media folder: %s", dir);
    for (i = 0; must[i]; i++) {
        snprintf(p, sizeof p, "%s\\%s", dir, must[i]);
        say("  %-32s %s", must[i], (is_file(p) || is_dir(p)) ? "found" : "NOT FOUND (repacked media may differ - not fatal)");
    }
}

static int first_msp(const char *setup, char *out, size_t cap)
{
    char dir[MAX_PATH], p[MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    if (!setup[0]) return 0;
    dir_of(setup, dir, sizeof dir);
    snprintf(p, sizeof p, "%s\\*.msp", dir);
    h = FindFirstFileA(p, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    snprintf(out, cap, "%s", fd.cFileName);
    FindClose(h);
    return 1;
}

/* ------------------------------------------------------ process + logs */
/* returns 1 finished, 0 could not start, -1 timed out (process killed) */
static int run_cmd(char *cmd, const char *dir, DWORD timeout_ms, const char *label, DWORD *code)
{
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    DWORD waited = 0, slice = 30000;

    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    *code = (DWORD)-1;
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, dir, &si, &pi)) {
        say("CreateProcess failed (error %lu)", (unsigned long)GetLastError());
        return 0;
    }
    while (WaitForSingleObject(pi.hProcess, slice) == WAIT_TIMEOUT) {
        waited += slice;
        if (waited % 300000 == 0) say("  %s still running (%lu min)", label, (unsigned long)(waited / 60000));
        if (timeout_ms != INFINITE && waited >= timeout_ms) {
            TerminateProcess(pi.hProcess, 1);
            say("  %s timed out after %lu min and was stopped", label, (unsigned long)(waited / 60000));
            CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
            return -1;
        }
    }
    GetExitCodeProcess(pi.hProcess, code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 1;
}

/* Copy a text log while blanking product keys + licensing blobs.
   1 = copied+redacted, 2 = copied as-is (binary/UTF-16), 0 = failed. */
static int copy_redacted(const char *src, const char *dst)
{
    static char line[65536];
    unsigned char probe[512];
    size_t n, i;
    FILE *out, *in = fopen(src, "rb");

    if (!in) return 0;
    n = fread(probe, 1, sizeof probe, in);
    for (i = 0; i < n; i++)
        if (probe[i] == 0) { fclose(in); return CopyFileA(src, dst, FALSE) ? 2 : 0; }
    rewind(in);
    out = fopen(dst, "wb");
    if (!out) { fclose(in); return 0; }
    while (fgets(line, sizeof line, in)) { redact_product_keys(line); fputs(line, out); }
    fclose(in);
    fclose(out);
    return 1;
}

static int redact_in_place(const char *path)
{
    char tmp[MAX_PATH];
    int rc;
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    rc = copy_redacted(path, tmp);
    if (rc) { DeleteFileA(path); MoveFileA(tmp, path); }
    else DeleteFileA(tmp);
    return rc;
}

static void newest_in(const char *dir, const char *prefix, const char *ext, FILETIME *best, char *out, size_t cap)
{
    char pat[MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    size_t pl = strlen(prefix);
    snprintf(pat, sizeof pat, "%s\\*", dir);
    h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (_strnicmp(fd.cFileName, prefix, pl) != 0 || !has_ext(fd.cFileName, ext)) continue;
        if (CompareFileTime(&fd.ftLastWriteTime, best) > 0) {
            *best = fd.ftLastWriteTime;
            snprintf(out, cap, "%s\\%s", dir, fd.cFileName);
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

/* copy every .log/.txt written to %TEMP% since `since`; returns newest SetupExe log */
static int collect_logs(const FILETIME *since, char *setup_log, size_t cap)
{
    char tmp[MAX_PATH], pat[MAX_PATH], dst[MAX_PATH], logs[MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    ULARGE_INTEGER t;
    FILETIME cutoff, newest;
    int copied = 0, found = 0, rc;

    t.LowPart = since->dwLowDateTime;
    t.HighPart = since->dwHighDateTime;
    t.QuadPart -= 100000000ULL;                      /* 10 s of slack */
    cutoff.dwLowDateTime = t.LowPart;
    cutoff.dwHighDateTime = t.HighPart;
    newest.dwLowDateTime = newest.dwHighDateTime = 0;

    GetTempPathA(sizeof tmp, tmp);
    snprintf(logs, sizeof logs, "%s\\logs", g_outdir);
    make_dirs(logs);
    snprintf(pat, sizeof pat, "%s*", tmp);
    h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        char src[MAX_PATH];
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (!has_ext(fd.cFileName, ".log") && !has_ext(fd.cFileName, ".txt")) continue;
        if (CompareFileTime(&fd.ftLastWriteTime, &cutoff) < 0) continue;
        if (fd.nFileSizeHigh != 0 || fd.nFileSizeLow > 50u * 1024u * 1024u) continue;
        snprintf(src, sizeof src, "%s%s", tmp, fd.cFileName);
        snprintf(dst, sizeof dst, "%s\\%s", logs, fd.cFileName);
        rc = copy_redacted(src, dst);
        if (rc) {
            copied++;
            say("  collected %s (%lu KB)%s", fd.cFileName, (unsigned long)(fd.nFileSizeLow / 1024),
                rc == 2 ? "  [binary/UTF-16: NOT redacted - remove licensing data before sharing]" : "  [keys redacted]");
            if (_strnicmp(fd.cFileName, "SetupExe", 8) == 0 && has_ext(fd.cFileName, ".log") &&
                CompareFileTime(&fd.ftLastWriteTime, &newest) > 0) {
                newest = fd.ftLastWriteTime;
                snprintf(setup_log, cap, "%s", dst);
                found = 1;
            }
        }
    } while (FindNextFileA(h, &fd) && copied < 200);
    FindClose(h);
    say("  %d log file(s) copied to %s", copied, logs);
    return found;
}

/* ------------------------------------------------------------ operations */
static void do_install(void)
{
    static SetupLogSummary s;
    static char summary[8192];
    char cmd[1024], extra[512], msp[MAX_PATH], setup_log[MAX_PATH] = "";
    FILETIME started;
    DWORD code = (DWORD)-1;
    int r;

    if (!g_setup[0] || !is_file(g_setup)) {
        say("No valid setup.exe selected - searching ...");
        if (!find_setup_auto(g_setup, sizeof g_setup)) { set_status("setup.exe not found"); return; }
        if (g_hwnd) {
            char *m = (char *)malloc(strlen(g_setup) + 1);
            if (m) { strcpy(m, g_setup); PostMessageA(g_hwnd, WM_APP_SETPATH, 0, (LPARAM)m); }
        }
    }
    say("Wine tweaks:");
    apply_phase(0);
    say("Folders:");
    ensure_dirs();
    validate_media(g_setup);

    snprintf(extra, sizeof extra, "%s", g_args);
    if (g_usemsp && first_msp(g_setup, msp, sizeof msp) && !strstr(extra, "/adminfile")) {
        size_t l = strlen(extra);
        snprintf(extra + l, sizeof extra - l, "%s/adminfile %s", l ? " " : "", msp);
    }
    if (extra[0]) snprintf(cmd, sizeof cmd, "\"%s\" %s", g_setup, extra);
    else          snprintf(cmd, sizeof cmd, "\"%s\"", g_setup);

    say("\nLaunching: %s", cmd);
    set_status("Office Setup is running - its own window appears in Winlator (10-30 min)");
    {   char dir[MAX_PATH];
        dir_of(g_setup, dir, sizeof dir);
        GetSystemTimeAsFileTime(&started);
        r = run_cmd(cmd, dir, INFINITE, "Office Setup", &code);
    }
    if (r != 1) { set_status("Could not start setup.exe"); return; }
    say("setup.exe exited with code %lu", (unsigned long)code);

    say("\nCollecting logs from TEMP:");
    if (collect_logs(&started, setup_log, sizeof setup_log)) {
        analyze_setup_log(setup_log, &s);
        format_summary(&s, summary, sizeof summary);
        say("\n=== Analysis of %s ===\n%s", base_of(setup_log), summary);
        if (s.failed_package[0] && !s.failing_action[0])
            say("\nThe Setup log cannot say WHY it failed. Press \"Diagnose failing package\" next: it replays\n"
                "%s with full Windows Installer logging and reports the real failing action.", s.failed_package);
        set_status(s.finished && (s.return_code == 0 || s.return_code == 3010) ? "Office installed - press 4. First-run tweaks"
                   : "Install FAILED - press Diagnose failing package");
    } else {
        say("No SetupExe log was found in TEMP (exit code %lu).", (unsigned long)code);
        set_status("Finished (exit code %lu) - no Setup log found", (unsigned long)code);
    }
}

static void do_diagnose(void)
{
    static SetupLogSummary s;
    static MsiLogSummary m;
    static char cmd[17500], props[16384], summary[9000];
    char logp[MAX_PATH], logs[MAX_PATH], media[MAX_PATH], msi[MAX_PATH], vlog[MAX_PATH];
    char val[MAX_PATH], win[MAX_PATH], exe[MAX_PATH], pkg[128], dir[MAX_PATH];
    FILETIME best;
    DWORD code = (DWORD)-1;
    int r, n, i;

    /* 1. which Setup log? explicit path > newest in our logs folder > newest in TEMP */
    logp[0] = '\0';
    if (g_logpath[0] && is_file(g_logpath)) snprintf(logp, sizeof logp, "%s", g_logpath);
    else {
        best.dwLowDateTime = best.dwHighDateTime = 0;
        snprintf(logs, sizeof logs, "%s\\logs", g_outdir);
        newest_in(logs, "SetupExe", ".log", &best, logp, sizeof logp);
        GetTempPathA(sizeof val, val);
        val[strlen(val) - 1] = '\0';
        newest_in(val, "SetupExe", ".log", &best, logp, sizeof logp);
    }
    if (!logp[0]) {
        say("No Setup log found. Run \"3. Install Office\" first, or choose a saved SetupExe*.log with the second Browse button.");
        set_status("No Setup log to diagnose");
        return;
    }
    say("Using Setup log: %s", logp);
    if (!analyze_setup_log(logp, &s) || !s.failed_package[0] || !s.failed_pkg_cmdline[0]) {
        say("That log does not contain a failed package with a recorded command line - nothing to replay.");
        set_status("Nothing to diagnose in that log");
        return;
    }
    say("Failed package: %s (error %ld). Installed OK before it: %d package(s).",
        s.failed_package, s.failed_error, s.packages_before_failure);
    snprintf(pkg, sizeof pkg, "%s", s.failed_package);

    /* 2. find the .msi on the media (Setup's MSOCache copy is deleted by the rollback) */
    media[0] = '\0';
    if (g_setup[0] && is_file(g_setup)) dir_of(g_setup, media, sizeof media);
    else if (find_setup_auto(val, sizeof val)) dir_of(val, media, sizeof media);
    msi[0] = '\0';
    if (media[0]) find_file_under(media, base_of(s.failed_pkg_file), 2, msi, sizeof msi);
    if (!msi[0] && is_file(s.failed_pkg_file)) snprintf(msi, sizeof msi, "%s", s.failed_pkg_file);
    if (!msi[0]) {
        say("Cannot find %s on your Office media. Select the Office setup.exe first.", base_of(s.failed_pkg_file));
        set_status("Package file not found");
        return;
    }
    say("Package file: %s", msi);

    /* 3. rebuild Setup's own command line, minus paths that no longer exist */
    snprintf(props, sizeof props, "%s", s.failed_pkg_cmdline);
    cmdline_strip_property(props, "SETUPINTLDLLDIRECTORY");
    if (cmdline_get_quoted(props, "TRANSFORMS", val, sizeof val) && !is_file(val)) {
        say("  (transform %s no longer exists - replaying without it)", base_of(val));
        cmdline_strip_property(props, "TRANSFORMS");
    }
    snprintf(logs, sizeof logs, "%s\\logs", g_outdir);
    make_dirs(logs);
    snprintf(vlog, sizeof vlog, "%s\\msi_verbose_%s.log", logs, pkg);
    DeleteFileA(vlog);
    GetWindowsDirectoryA(win, sizeof win);
    snprintf(exe, sizeof exe, "%s\\system32\\msiexec.exe", win);
    if (!is_file(exe)) snprintf(exe, sizeof exe, "msiexec.exe");
    snprintf(cmd, sizeof cmd, "\"%s\" /i \"%s\" /qn /l*vx \"%s\" %s", exe, msi, vlog, props);
    for (n = 0, i = 0; props[i]; i++) if (props[i] == '=') n++;
    say("\nReplaying %s with msiexec and full logging (~%d properties copied from the Setup log;\n"
        "the command line itself is not shown or saved because it contains licensing data).", pkg, n);
    set_status("Replaying %s with verbose logging (about 1 minute)", pkg);

    dir_of(msi, dir, sizeof dir);
    r = run_cmd(cmd, dir, 20 * 60 * 1000, "msiexec", &code);
    memset(cmd, 0, sizeof cmd);                       /* do not keep licensing data in memory longer than needed */
    memset(props, 0, sizeof props);
    memset(s.failed_pkg_cmdline, 0, sizeof s.failed_pkg_cmdline);
    if (r == 0) { set_status("Could not start msiexec"); return; }
    say("msiexec returned %lu (%s)", (unsigned long)code, explain_msi_error((long)code));

    /* 4. redact, analyse, report */
    if (!is_file(vlog)) {
        say("msiexec wrote no verbose log (%s). Your Wine build may ignore /l*vx - use the WINEDEBUG route in the README.", vlog);
    } else {
        r = redact_in_place(vlog);
        say("Verbose log saved: %s  %s", vlog, r == 1 ? "[keys redacted]" : "[NOT redacted - check before sharing]");
        analyze_msi_log(vlog, &m);
        format_msi_summary(&m, summary, sizeof summary);
        say("\n=== Verbose MSI log analysis ===\n%s", summary);
    }
    if (code == 0 || code == 3010) {
        say("\nSUCCESS: %s installed when run directly. Now press \"3. Install Office\" again - Setup should find it\n"
            "already installed and continue with the main product.", pkg);
        set_status("%s installed directly - now run Install Office again", pkg);
    } else {
        say("\nStill failing (%lu). The lines above show where it stops. Send report.txt (and the verbose log) for the next step.",
            (unsigned long)code);
        set_status("Diagnosis finished - see the log pane / report.txt");
    }
}

static void run_op(int op)
{
    switch (op) {
    case OP_SCAN:    report_environment(); set_status("Environment report written"); break;
    case OP_FIX:     say("Wine tweaks:"); apply_phase(0); say("Folders:"); ensure_dirs(); set_status("Fixes applied (undo with the Undo button)"); break;
    case OP_INSTALL: do_install(); break;
    case OP_DIAG:    do_diagnose(); break;
    case OP_POST:    say("First-run tweaks:"); apply_phase(1); set_status("First-run tweaks applied"); break;
    case OP_UNDO:    do_undo(); set_status("Tweaks restored"); break;
    case OP_FIND: {
        char found[MAX_PATH];
        if (find_setup_auto(found, sizeof found)) {
            char *m = (char *)malloc(strlen(found) + 1);
            if (m && g_hwnd) { strcpy(m, found); PostMessageA(g_hwnd, WM_APP_SETPATH, 0, (LPARAM)m); }
            else free(m);
            set_status("Found setup.exe");
        } else set_status("setup.exe not found - use Browse");
        break;
    }
    }
}

static DWORD WINAPI worker(LPVOID p)
{
    int op = (int)(INT_PTR)p;
    run_op(op);
    if (g_hwnd) PostMessageA(g_hwnd, WM_APP_DONE, (WPARAM)op, 0);
    return 0;
}

/* ------------------------------------------------------------------- GUI */
static HWND mk(HWND parent, const char *cls, const char *text, DWORD style, DWORD ex, int id, HFONT font)
{
    HWND h = CreateWindowExA(ex, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 10, parent,
                             (HMENU)(INT_PTR)id, GetModuleHandleA(NULL), NULL);
    SendMessageA(h, WM_SETFONT, (WPARAM)font, TRUE);
    return h;
}

static void place(HWND parent, int id, int x, int y, int w, int h)
{
    MoveWindow(GetDlgItem(parent, id), x, y, w < 10 ? 10 : w, h, TRUE);
}

static void layout(HWND hw)
{
    RECT rc;
    int W, H, m = 10, bw = 92, g = 6, bwid, y;
    GetClientRect(hw, &rc);
    W = rc.right; H = rc.bottom;

    place(hw, ID_LBL1, m, 8, W - 2 * m, 18);
    place(hw, ID_SETUP, m, 28, W - 2 * m - 2 * (bw + g), 28);
    place(hw, ID_BROWSE, W - m - 2 * bw - g, 28, bw, 28);
    place(hw, ID_FIND, W - m - bw, 28, bw, 28);

    place(hw, ID_LBL2, m, 64, W - 2 * m, 18);
    place(hw, ID_LOGIN, m, 84, W - 2 * m - (bw + g), 28);
    place(hw, ID_BROWSELOG, W - m - bw, 84, bw, 28);

    place(hw, ID_LBL3, m, 120, W - 2 * m, 18);
    place(hw, ID_ARGS, m, 140, W - 2 * m, 28);
    place(hw, ID_USEMSP, m, 176, W - 2 * m, 22);

    bwid = (W - 2 * m - 2 * g) / 3;
    y = 206;
    place(hw, ID_SCAN,    m,                 y, bwid, 40);
    place(hw, ID_FIX,     m + bwid + g,      y, bwid, 40);
    place(hw, ID_INSTALL, m + 2 * (bwid + g), y, bwid, 40);
    y += 46;
    place(hw, ID_DIAG,    m,                 y, bwid, 40);
    place(hw, ID_POST,    m + bwid + g,      y, bwid, 40);
    place(hw, ID_UNDO,    m + 2 * (bwid + g), y, bwid, 40);

    place(hw, ID_STATUS, m, 300, W - 2 * m, 20);
    place(hw, ID_LOG, m, 324, W - 2 * m, H - 324 - m);
}

static void set_busy(HWND hw, int busy)
{
    static const int ids[] = { ID_SCAN, ID_FIX, ID_INSTALL, ID_DIAG, ID_POST, ID_UNDO, ID_FIND, ID_BROWSE, ID_BROWSELOG, 0 };
    int i;
    g_busy = busy;
    for (i = 0; ids[i]; i++) EnableWindow(GetDlgItem(hw, ids[i]), !busy);
    if (busy) { g_t0 = GetTickCount(); SetTimer(hw, 1, 1000, NULL); }
    else KillTimer(hw, 1);
}

static void start_op(HWND hw, int op)
{
    HANDLE t;
    if (g_busy) return;
    GetDlgItemTextA(hw, ID_SETUP, g_setup, sizeof g_setup);
    GetDlgItemTextA(hw, ID_LOGIN, g_logpath, sizeof g_logpath);
    GetDlgItemTextA(hw, ID_ARGS, g_args, sizeof g_args);
    g_usemsp = SendDlgItemMessageA(hw, ID_USEMSP, BM_GETCHECK, 0, 0) == BST_CHECKED;
    set_busy(hw, 1);
    t = CreateThread(NULL, 0, worker, (LPVOID)(INT_PTR)op, 0, NULL);
    if (t) CloseHandle(t);
    else { set_busy(hw, 0); say("Could not start worker thread."); }
}

static int browse(HWND owner, const char *title, const char *filter, char *out, size_t cap)
{
    OPENFILENAMEA ofn;
    char file[MAX_PATH] = "";
    memset(&ofn, 0, sizeof ofn);
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = file;
    ofn.nMaxFile = sizeof file;
    ofn.lpstrTitle = title;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameA(&ofn)) return 0;
    snprintf(out, cap, "%s", file);
    return 1;
}

static void update_msp_checkbox(HWND hw, const char *setup)
{
    char msp[MAX_PATH], txt[MAX_PATH + 80];
    if (first_msp(setup, msp, sizeof msp)) {
        snprintf(txt, sizeof txt, "Pass customization file \"%s\" to Setup (/adminfile)", msp);
        SetDlgItemTextA(hw, ID_USEMSP, txt);
        EnableWindow(GetDlgItem(hw, ID_USEMSP), TRUE);
        SendDlgItemMessageA(hw, ID_USEMSP, BM_SETCHECK, BST_CHECKED, 0);
    } else {
        SetDlgItemTextA(hw, ID_USEMSP, "No customization (.MSP) file found next to setup.exe");
        SendDlgItemMessageA(hw, ID_USEMSP, BM_SETCHECK, BST_UNCHECKED, 0);
        EnableWindow(GetDlgItem(hw, ID_USEMSP), FALSE);
    }
}

static void append_log(const char *text)
{
    HWND e = GetDlgItem(g_hwnd, ID_LOG);
    int len = GetWindowTextLengthA(e);
    SendMessageA(e, EM_SETSEL, (WPARAM)len, (LPARAM)len);
    SendMessageA(e, EM_REPLACESEL, FALSE, (LPARAM)text);
}

static void show_status(HWND hw)
{
    char buf[400];
    if (g_busy) {
        DWORD s = (GetTickCount() - g_t0) / 1000;
        snprintf(buf, sizeof buf, "%s   [%lu:%02lu]", g_status_base, (unsigned long)(s / 60), (unsigned long)(s % 60));
    } else snprintf(buf, sizeof buf, "%s", g_status_base);
    SetDlgItemTextA(hw, ID_STATUS, buf);
}

static LRESULT CALLBACK WndProc(HWND hw, UINT msg, WPARAM wp, LPARAM lp)
{
    char path[MAX_PATH];
    switch (msg) {
    case WM_CREATE: {
        const DWORD bs = BS_PUSHBUTTON | WS_TABSTOP;
        const DWORD es = ES_AUTOHSCROLL | WS_TABSTOP;
        mk(hw, "STATIC", "Office 2010 setup.exe (on your media):", 0, 0, ID_LBL1, g_font);
        mk(hw, "EDIT", g_setup, es, WS_EX_CLIENTEDGE, ID_SETUP, g_font);
        mk(hw, "BUTTON", "Browse...", bs, 0, ID_BROWSE, g_font);
        mk(hw, "BUTTON", "Auto-find", bs, 0, ID_FIND, g_font);
        mk(hw, "STATIC", "Setup log to diagnose (optional - the newest one is used if empty):", 0, 0, ID_LBL2, g_font);
        mk(hw, "EDIT", g_logpath, es, WS_EX_CLIENTEDGE, ID_LOGIN, g_font);
        mk(hw, "BUTTON", "Browse...", bs, 0, ID_BROWSELOG, g_font);
        mk(hw, "STATIC", "Extra arguments for Setup (optional):", 0, 0, ID_LBL3, g_font);
        mk(hw, "EDIT", g_args, es, WS_EX_CLIENTEDGE, ID_ARGS, g_font);
        mk(hw, "BUTTON", "No customization (.MSP) file found next to setup.exe", BS_AUTOCHECKBOX | WS_TABSTOP, 0, ID_USEMSP, g_font);
        mk(hw, "BUTTON", "1. Check container", bs, 0, ID_SCAN, g_font);
        mk(hw, "BUTTON", "2. Apply fixes", bs, 0, ID_FIX, g_font);
        mk(hw, "BUTTON", "3. Install Office", bs | BS_DEFPUSHBUTTON, 0, ID_INSTALL, g_font);
        mk(hw, "BUTTON", "Diagnose failing package", bs, 0, ID_DIAG, g_font);
        mk(hw, "BUTTON", "4. First-run tweaks", bs, 0, ID_POST, g_font);
        mk(hw, "BUTTON", "Undo fixes", bs, 0, ID_UNDO, g_font);
        mk(hw, "STATIC", "Ready", 0, 0, ID_STATUS, g_font);
        mk(hw, "EDIT", "", WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, WS_EX_CLIENTEDGE, ID_LOG, g_mono);
        EnableWindow(GetDlgItem(hw, ID_USEMSP), FALSE);
        SendDlgItemMessageA(hw, ID_LOG, EM_SETLIMIT, 0x7FFFFFFE, 0);
        return 0;
    }
    case WM_SIZE:
        layout(hw);
        return 0;
    case WM_GETMINMAXINFO:
        ((MINMAXINFO *)lp)->ptMinTrackSize.x = 560;
        ((MINMAXINFO *)lp)->ptMinTrackSize.y = 460;
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_SCAN:    start_op(hw, OP_SCAN); break;
        case ID_FIX:     start_op(hw, OP_FIX); break;
        case ID_INSTALL: start_op(hw, OP_INSTALL); break;
        case ID_DIAG:    start_op(hw, OP_DIAG); break;
        case ID_POST:    start_op(hw, OP_POST); break;
        case ID_UNDO:    start_op(hw, OP_UNDO); break;
        case ID_FIND:    start_op(hw, OP_FIND); break;
        case ID_BROWSE:
            if (!g_busy && browse(hw, "Select setup.exe of your Office 2010 media", "setup.exe\0setup.exe\0All files\0*.*\0", path, sizeof path)) {
                SetDlgItemTextA(hw, ID_SETUP, path);
                update_msp_checkbox(hw, path);
            }
            break;
        case ID_BROWSELOG:
            if (!g_busy && browse(hw, "Select a SetupExe*.log", "Log files\0*.log;*.txt\0All files\0*.*\0", path, sizeof path))
                SetDlgItemTextA(hw, ID_LOGIN, path);
            break;
        }
        return 0;
    case WM_TIMER:
        show_status(hw);
        return 0;
    case WM_APP_LOG:
        append_log((char *)lp);
        free((void *)lp);
        return 0;
    case WM_APP_STATUS:
        snprintf(g_status_base, sizeof g_status_base, "%s", (char *)lp);
        free((void *)lp);
        show_status(hw);
        return 0;
    case WM_APP_SETPATH:
        snprintf(path, sizeof path, "%s", (char *)lp);
        free((void *)lp);
        SetDlgItemTextA(hw, ID_SETUP, path);
        update_msp_checkbox(hw, path);
        return 0;
    case WM_APP_DONE:
        set_busy(hw, 0);
        show_status(hw);
        return 0;
    case WM_CLOSE:
        if (g_busy && MessageBoxA(hw, "A job is still running. Quit anyway?", APP_NAME, MB_YESNO | MB_ICONQUESTION) != IDYES)
            return 0;
        DestroyWindow(hw);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(hw, msg, wp, lp);
}

static int run_gui(HINSTANCE inst)
{
    WNDCLASSA wc;
    MSG msg;
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    int w = sw - 20 < 820 ? sw - 20 : 820, h = sh - 60 < 680 ? sh - 60 : 680;

    g_font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    g_mono = (HFONT)GetStockObject(ANSI_FIXED_FONT);
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(INT_PTR)(COLOR_BTNFACE + 1);
    wc.lpszClassName = "OfficeHelperWnd";
    if (!RegisterClassA(&wc)) return 1;

    g_hwnd = CreateWindowExA(0, "OfficeHelperWnd", APP_NAME " " APP_VER, WS_OVERLAPPEDWINDOW,
                             CW_USEDEFAULT, CW_USEDEFAULT, w, h, NULL, NULL, inst, NULL);
    if (!g_hwnd) return 1;
    ShowWindow(g_hwnd, SW_SHOWNORMAL);
    UpdateWindow(g_hwnd);

    say("Report file: %s\\report.txt\n", g_outdir);
    say("Steps:  1 Check container  ->  2 Apply fixes  ->  3 Install Office  ->  (if it fails) Diagnose failing package.\n"
        "Nothing is sent anywhere. Product keys in collected logs are blanked automatically.\n");
    if (!g_setup[0]) PostMessageA(g_hwnd, WM_COMMAND, ID_FIND, 0);
    else { char *m = (char *)malloc(strlen(g_setup) + 1); if (m) { strcpy(m, g_setup); PostMessageA(g_hwnd, WM_APP_SETPATH, 0, (LPARAM)m); } }

    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    return 0;
}

/* ------------------------------------------------------------------ main */
static int split_args(char *cmd, char **argv, int max)
{
    int argc = 0;
    char *p = cmd;
    while (*p && argc < max) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        if (*p == '"') { argv[argc++] = ++p; while (*p && *p != '"') p++; }
        else { argv[argc++] = p; while (*p && *p != ' ' && *p != '\t') p++; }
        if (*p) *p++ = '\0';
    }
    return argc;
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmdline, int show)
{
    char cmd[2048];
    char *av[32];
    int ac, i, op = 0, rc, nomsp = 0;
    (void)prev; (void)show;

    InitializeCriticalSection(&g_cs);
    snprintf(cmd, sizeof cmd, "%s", cmdline ? cmdline : "");
    ac = split_args(cmd, av, 32);
    for (i = 0; i < ac; i++) {
        if      (!strcmp(av[i], "--report-only"))  op = OP_SCAN;
        else if (!strcmp(av[i], "--tweaks-only"))  op = OP_FIX;
        else if (!strcmp(av[i], "--install"))      op = OP_INSTALL;
        else if (!strcmp(av[i], "--diagnose"))     op = OP_DIAG;
        else if (!strcmp(av[i], "--post-install")) op = OP_POST;
        else if (!strcmp(av[i], "--undo"))         op = OP_UNDO;
        else if (!strcmp(av[i], "--nomsp"))        nomsp = 1;
        else if (!strcmp(av[i], "--setup") && i + 1 < ac) snprintf(g_setup, sizeof g_setup, "%s", av[++i]);
        else if (!strcmp(av[i], "--log")   && i + 1 < ac) snprintf(g_logpath, sizeof g_logpath, "%s", av[++i]);
        else if (!strcmp(av[i], "--args")  && i + 1 < ac) snprintf(g_args, sizeof g_args, "%s", av[++i]);
        else if (!strcmp(av[i], "--help") || !strcmp(av[i], "-h") || !strcmp(av[i], "/?")) {
            MessageBoxA(NULL,
                "Run without options for the window.\n\n"
                "Headless options (output goes to report.txt):\n"
                "--report-only  --tweaks-only  --install  --diagnose\n"
                "--post-install  --undo\n"
                "--setup \"PATH\"   --log \"PATH\"   --args \"TEXT\"   --nomsp",
                APP_NAME, MB_OK | MB_ICONINFORMATION);
            return 0;
        }
    }

    choose_outdir();
    build_tweaks();
    if (op) {                          /* headless */
        say("Report folder: %s\n", g_outdir);
        g_usemsp = !nomsp;             /* headless: pass a customization file if one sits next to setup.exe */
        run_op(op);
        if (g_rep) fclose(g_rep);
        return 0;
    }
    rc = run_gui(inst);
    if (g_rep) fclose(g_rep);
    return rc;
}
