/*
 * Office 2010 Winlator Helper
 *
 * A small pure-Win32 program (no .NET, no external DLLs) meant to be run INSIDE
 * a Winlator / Wine container. It:
 *   1. writes an environment report (Wine version, Windows version, key DLLs,
 *      DLL overrides, leftovers from earlier failed installs, free disk space)
 *   2. applies a small, documented, fully reversible set of per-application
 *      Wine registry tweaks (HKCU only)
 *   3. finds your Office 2010 media and launches setup.exe
 *   4. collects every log Setup wrote and explains the outcome
 *   5. optionally applies first-run tweaks after a successful install
 *
 * It does NOT contain or download any Microsoft files, product keys, or
 * activation tools. Bring your own legitimately licensed media and key.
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
#define APP_VER   "1.0.0"
#define STATE_DIR "C:\\OfficeHelper"
#define UNDO_FILE STATE_DIR "\\undo.ini"

/* ------------------------------------------------------------------ state */
static FILE *g_rep = NULL;           /* report.txt                           */
static char  g_outdir[MAX_PATH];     /* where report.txt + logs\ are written */
static int   g_yes = 0;              /* --yes : never show a question        */

/* ---------------------------------------------------------------- helpers */
static void say(const char *fmt, ...)
{
    char buf[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (g_rep) {
        fputs(buf, g_rep);
        fputc('\n', g_rep);
        fflush(g_rep);
    }
}

static int ask(const char *text)
{
    say("QUESTION: %s", text);
    if (g_yes) return 1;
    return MessageBoxA(NULL, text, APP_NAME, MB_YESNO | MB_ICONQUESTION) == IDYES;
}

static void notify(const char *text, UINT icon)
{
    say("%s", text);
    if (!g_yes) MessageBoxA(NULL, text, APP_NAME, MB_OK | icon);
}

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

/* create every missing directory of an absolute path like C:\a\b\c */
static void make_dirs(const char *path)
{
    char tmp[MAX_PATH];
    size_t i;
    snprintf(tmp, sizeof tmp, "%s", path);
    for (i = 3; tmp[i]; i++) {
        if (tmp[i] == '\\') {
            tmp[i] = '\0';
            CreateDirectoryA(tmp, NULL);
            tmp[i] = '\\';
        }
    }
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

static int contains(const unsigned char *buf, size_t n, const char *needle)
{
    size_t m = strlen(needle), i;
    if (m > n) return 0;
    for (i = 0; i + m <= n; i++)
        if (memcmp(buf + i, needle, m) == 0) return 1;
    return 0;
}

/* split a command line in place (spaces separate, double quotes group) */
static int split_args(char *cmd, char **argv, int max)
{
    int argc = 0;
    char *p = cmd;
    while (*p && argc < max) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        if (*p == '"') {
            argv[argc++] = ++p;
            while (*p && *p != '"') p++;
        } else {
            argv[argc++] = p;
            while (*p && *p != ' ' && *p != '\t') p++;
        }
        if (*p) *p++ = '\0';
    }
    return argc;
}

/* ------------------------------------------------------------ report dir */
static void choose_outdir(void)
{
    char exe[MAX_PATH], probe[MAX_PATH];

    /* Prefer the folder the helper lives in: if that is on D: (Android storage)
       you can open report.txt without root. Fall back to inside the container. */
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
/*
 * Everything below is HKEY_CURRENT_USER only, so it is not subject to the
 * 32/64-bit registry views, and every value is recorded in undo.ini before it
 * is touched so "--undo" can put things back exactly.
 */
typedef struct {
    char        key[160];   /* under HKCU                                   */
    const char *name;
    DWORD       type;       /* REG_SZ or REG_DWORD                          */
    const char *sval;
    DWORD       dval;
    int         phase;      /* 0 = before Setup, 1 = after a successful run */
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

    /* phase 0 ---------------------------------------------------------- */
    /* Run Office 2010 programs in "Windows 7" mode. Per-executable, so the
       rest of the container keeps whatever version it already uses.        */
    for (i = 0; exes[i]; i++) {
        snprintf(key, sizeof key, "Software\\Wine\\AppDefaults\\%s", exes[i]);
        add_sz(key, "Version", "win7", 0);
    }
    /* Stop Wine from building Linux menu entries / file associations while
       Office registers hundreds of file types (slow and pointless on Android). */
    add_sz("Software\\Wine\\DllOverrides", "winemenubuilder.exe", "", 0);

    /* phase 1 ---------------------------------------------------------- */
    add_dw("Software\\Microsoft\\Office\\14.0\\Registration", "AcceptAllEulas", 1, 1);
    add_dw("Software\\Microsoft\\Office\\14.0\\Common\\General", "ShownFirstRunOptin", 1, 1);
    add_dw("Software\\Microsoft\\Office\\14.0\\Common\\Graphics", "DisableHardwareAcceleration", 1, 1);
}

static void record_original(int i)
{
    const Tweak *t = &g_tw[i];
    char sec[16], probe[8], old[520] = "";
    HKEY h;
    DWORD type = 0, sz;
    BYTE buf[512];
    int existed = 0;

    snprintf(sec, sizeof sec, "t%d", i);
    /* keep the FIRST recorded original; re-running must not overwrite it */
    if (GetPrivateProfileStringA(sec, "key", "", probe, sizeof probe, UNDO_FILE) > 0)
        return;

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
    {
        char num[16];
        WritePrivateProfileStringA(sec, "key", t->key, UNDO_FILE);
        WritePrivateProfileStringA(sec, "name", t->name, UNDO_FILE);
        snprintf(num, sizeof num, "%d", existed);
        WritePrivateProfileStringA(sec, "existed", num, UNDO_FILE);
        snprintf(num, sizeof num, "%lu", (unsigned long)type);
        WritePrivateProfileStringA(sec, "type", num, UNDO_FILE);
        WritePrivateProfileStringA(sec, "old", old, UNDO_FILE);
    }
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
        if (rc != ERROR_SUCCESS) {
            say("  [FAIL] cannot open HKCU\\%s (error %ld)", t->key, (long)rc);
            bad++;
            continue;
        }
        if (t->type == REG_SZ)
            rc = RegSetValueExA(h, t->name, 0, REG_SZ, (const BYTE *)t->sval, (DWORD)strlen(t->sval) + 1);
        else
            rc = RegSetValueExA(h, t->name, 0, REG_DWORD, (const BYTE *)&t->dval, sizeof t->dval);
        RegCloseKey(h);
        if (rc == ERROR_SUCCESS) {
            ok++;
            say("  [ OK ] HKCU\\%s  %s", t->key, t->name);
        } else {
            bad++;
            say("  [FAIL] HKCU\\%s  %s (error %ld)", t->key, t->name, (long)rc);
        }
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
        if (!existed) {
            rc = RegDeleteValueA(h, name);
        } else if (type == REG_SZ) {
            rc = RegSetValueExA(h, name, 0, REG_SZ, (const BYTE *)old, (DWORD)strlen(old) + 1);
        } else if (type == REG_DWORD) {
            DWORD d = (DWORD)strtoul(old, NULL, 10);
            rc = RegSetValueExA(h, name, 0, REG_DWORD, (const BYTE *)&d, sizeof d);
        } else {
            say("  [skip] HKCU\\%s  %s had an unsupported type; left as is", key, name);
            RegCloseKey(h);
            continue;
        }
        RegCloseKey(h);
        say("  [%s] restored HKCU\\%s  %s", rc == ERROR_SUCCESS ? " OK " : "FAIL", key, name);
        n++;
    }
    DeleteFileA(UNDO_FILE);
    say("  %d value(s) processed", n);
}

/* --------------------------------------------------- folders Office uses */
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
        if (is_dir(dirs[i])) {
            say("  [exists ] %s", dirs[i]);
        } else {
            make_dirs(dirs[i]);
            say("  [%s] %s", is_dir(dirs[i]) ? "created" : " FAIL ", dirs[i]);
        }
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
    if (RegOpenKeyExA(root, key, 0, KEY_QUERY_VALUE | view, &h) == ERROR_SUCCESS) {
        RegCloseKey(h);
        return 1;
    }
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
    do {
        if (strcmp(fd.cFileName, ".") && strcmp(fd.cFileName, "..")) n++;
    } while (FindNextFileA(h, &fd));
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
    say("NOTE: 32-bit build - Wine redirects system32 to syswow64 for this process.");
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
        if (RegQueryValueExA(h, "Version", NULL, NULL, (BYTE *)val, &sz) == ERROR_SUCCESS) {
            val[sz] = '\0';
            say("  %s", val);
        } else {
            say("  (not set - Wine default)");
        }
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
    } else {
        say("  (none)");
    }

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

static int pick_with_dialog(char *out, size_t cap)
{
    OPENFILENAMEA ofn;
    char file[MAX_PATH] = "setup.exe";
    memset(&ofn, 0, sizeof ofn);
    ofn.lStructSize = sizeof ofn;
    ofn.lpstrFilter = "Office setup (setup.exe)\0setup.exe\0All files\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = sizeof file;
    ofn.lpstrTitle = "Select setup.exe of your Office 2010 media";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameA(&ofn)) return 0;
    snprintf(out, cap, "%s", file);
    return 1;
}

static int find_setup(const char *given, char *out, size_t cap)
{
    DWORD drives = GetLogicalDrives(), deadline = GetTickCount() + 20000;
    char root[8];
    int i;

    if (given && *given) {
        if (is_file(given)) { snprintf(out, cap, "%s", given); return 1; }
        say("--setup path does not exist: %s", given);
    }
    say("Searching drives D: to Y: (3 folder levels, max 20 s) for setup.exe + ProPlus.WW ...");
    for (i = 3; i < 25; i++) {            /* D .. Y ; C is the container, Z is the Linux root */
        if (!(drives & (1u << i))) continue;
        snprintf(root, sizeof root, "%c:", 'A' + i);
        if (scan_dir(root, 3, deadline, out, cap)) return 1;
        if (GetTickCount() > deadline) break;
    }
    say("Not found automatically - opening a file picker.");
    return pick_with_dialog(out, cap);
}

static void validate_media(const char *setup)
{
    char dir[MAX_PATH], p[MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    static const char *must[] = { "ProPlus.WW", "ProPlus.WW\\ProPlusWW.msi", "ProPlus.WW\\Office64WW.msi", NULL };
    int i;

    dir_of(setup, dir, sizeof dir);
    say("Office media folder: %s", dir);
    for (i = 0; must[i]; i++) {
        snprintf(p, sizeof p, "%s\\%s", dir, must[i]);
        say("  %-32s %s", must[i], (is_file(p) || is_dir(p)) ? "found" : "NOT FOUND (repacked media may differ - not fatal)");
    }
    snprintf(p, sizeof p, "%s\\*.msp", dir);
    h = FindFirstFileA(p, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do say("  customization file: %s", fd.cFileName); while (FindNextFileA(h, &fd));
        FindClose(h);
    }
}

static int first_msp(const char *setup, char *out, size_t cap)
{
    char dir[MAX_PATH], p[MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    dir_of(setup, dir, sizeof dir);
    snprintf(p, sizeof p, "%s\\*.msp", dir);
    h = FindFirstFileA(p, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    snprintf(out, cap, "%s", fd.cFileName);
    FindClose(h);
    return 1;
}

/* ------------------------------------------------------------ run + logs */
static DWORD run_setup(const char *setup, const char *extra, FILETIME *started)
{
    char dir[MAX_PATH], cmd[1024];
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    DWORD code = (DWORD)-1, secs = 0;

    dir_of(setup, dir, sizeof dir);
    if (extra && *extra) snprintf(cmd, sizeof cmd, "\"%s\" %s", setup, extra);
    else                 snprintf(cmd, sizeof cmd, "\"%s\"", setup);
    say("Launching: %s", cmd);

    GetSystemTimeAsFileTime(started);
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, dir, &si, &pi)) {
        say("CreateProcess failed (error %lu)", (unsigned long)GetLastError());
        return code;
    }
    while (WaitForSingleObject(pi.hProcess, 30000) == WAIT_TIMEOUT) {
        secs += 30;
        if (secs % 300 == 0) say("  setup still running (%lu min)", (unsigned long)(secs / 60));
    }
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    say("setup.exe exited with code %lu", (unsigned long)code);
    return code;
}

static int has_ext(const char *name, const char *ext)
{
    size_t a = strlen(name), b = strlen(ext);
    return a > b && _stricmp(name + a - b, ext) == 0;
}

/* Copy a text log while blanking product keys. Returns 1 = copied+redacted,
   2 = copied as-is (binary/UTF-16, could not redact), 0 = failed. */
static int copy_redacted(const char *src, const char *dst)
{
    static char line[16384];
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
    while (fgets(line, sizeof line, in)) {
        redact_product_keys(line);
        fputs(line, out);
    }
    fclose(in);
    fclose(out);
    return 1;
}

/* copy every .log/.txt written to %TEMP% since `since`; return newest SetupExe log */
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
                rc == 2 ? "  [binary/UTF-16: NOT redacted - remove any product key before sharing]" : "  [product keys blanked]");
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

/* ------------------------------------------------------------------ main */
static void usage(void)
{
    MessageBoxA(NULL,
        "Office 2010 Winlator Helper\n\n"
        "No options: guided mode (asks before each step).\n\n"
        "--yes            never ask, assume yes\n"
        "--setup \"PATH\"   full path to setup.exe\n"
        "--args \"TEXT\"    extra arguments for setup.exe (e.g. /adminfile my.MSP)\n"
        "--report-only    only write the environment report\n"
        "--tweaks-only    apply the Wine tweaks, do not run setup\n"
        "--post-install   apply first-run tweaks after Office is installed\n"
        "--undo           restore every registry value this tool changed\n",
        APP_NAME, MB_OK | MB_ICONINFORMATION);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmdline, int show)
{
    char  cmd[2048], setup[MAX_PATH] = "", given[MAX_PATH] = "", extra[512] = "", msp[MAX_PATH];
    char  setup_log[MAX_PATH] = "", summary[3072] = "", msg[3600];
    char *av[32];
    int   ac, i;
    int   report_only = 0, tweaks_only = 0, post_only = 0, undo = 0;
    DWORD code = (DWORD)-1;
    int   ran = 0;
    FILETIME started;
    (void)inst; (void)prev; (void)show;

    snprintf(cmd, sizeof cmd, "%s", cmdline ? cmdline : "");
    ac = split_args(cmd, av, 32);
    for (i = 0; i < ac; i++) {
        if      (!strcmp(av[i], "--yes"))          g_yes = 1;
        else if (!strcmp(av[i], "--report-only"))  report_only = 1;
        else if (!strcmp(av[i], "--tweaks-only"))  tweaks_only = 1;
        else if (!strcmp(av[i], "--post-install")) post_only = 1;
        else if (!strcmp(av[i], "--undo"))         undo = 1;
        else if (!strcmp(av[i], "--setup") && i + 1 < ac) snprintf(given, sizeof given, "%s", av[++i]);
        else if (!strcmp(av[i], "--args")  && i + 1 < ac) snprintf(extra, sizeof extra, "%s", av[++i]);
        else if (!strcmp(av[i], "--help") || !strcmp(av[i], "-h") || !strcmp(av[i], "/?")) { usage(); return 0; }
    }

    choose_outdir();
    build_tweaks();
    say("Report folder: %s\n", g_outdir);

    if (undo) {
        do_undo();
        notify("Tweaks restored. Details are in report.txt.", MB_ICONINFORMATION);
        return 0;
    }

    report_environment();
    if (report_only) {
        snprintf(msg, sizeof msg, "Environment report written to:\n%s\\report.txt", g_outdir);
        notify(msg, MB_ICONINFORMATION);
        return 0;
    }

    if (post_only) {
        say("Applying first-run tweaks:");
        apply_phase(1);
        notify("First-run tweaks applied (EULA/opt-in prompts pre-answered, hardware graphics acceleration off).", MB_ICONINFORMATION);
        return 0;
    }

    if (ask("Apply the small Wine registry tweaks for Office 2010?\n"
            "(per-application Windows 7 mode + disable winemenubuilder; fully reversible with --undo)")) {
        say("Wine tweaks:");
        apply_phase(0);
        say("Folders:");
        ensure_dirs();
    }
    if (tweaks_only) {
        notify("Tweaks applied. Details are in report.txt.", MB_ICONINFORMATION);
        return 0;
    }

    if (!find_setup(given, setup, sizeof setup)) {
        notify("No Office setup.exe was selected. Run again with  --setup \"D:\\path\\to\\setup.exe\"", MB_ICONWARNING);
        return 1;
    }
    validate_media(setup);

    if (!extra[0] && first_msp(setup, msp, sizeof msp)) {
        snprintf(msg, sizeof msg, "Found the customization file \"%s\" next to setup.exe.\nPass it to Setup with /adminfile?", msp);
        if (ask(msg)) snprintf(extra, sizeof extra, "/adminfile %s", msp);
    }

    snprintf(msg, sizeof msg, "Start Office Setup now?\n\n%s %s\n\nThe install can take 10-30 minutes under emulation. Do not close Winlator.", setup, extra);
    if (ask(msg)) {
        say("\nRunning Office Setup:");
        code = run_setup(setup, extra, &started);
        ran = 1;
        say("\nCollecting logs from TEMP:");
        if (collect_logs(&started, setup_log, sizeof setup_log)) {
            SetupLogSummary s;
            analyze_setup_log(setup_log, &s);
            format_summary(&s, summary, sizeof summary);
            say("\n=== Analysis of %s ===\n%s", setup_log, summary);
        } else {
            snprintf(summary, sizeof summary, "No SetupExe log was found in TEMP (exit code %lu).", (unsigned long)code);
            say("%s", summary);
        }
    }

    if (ran) {
        snprintf(msg, sizeof msg, "%s\n\nFull report: %s\\report.txt\nCollected logs: %s\\logs", summary, g_outdir, g_outdir);
        notify(msg, code == 0 || code == 3010 ? MB_ICONINFORMATION : MB_ICONWARNING);
        if ((code == 0 || code == 3010) && ask("Office installed. Apply first-run tweaks now?")) {
            say("\nFirst-run tweaks:");
            apply_phase(1);
        }
    }
    if (g_rep) fclose(g_rep);
    return ran && code != 0 && code != 3010 ? 2 : 0;
}
