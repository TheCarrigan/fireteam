/*
 * Maxwell Simple Installer - one file that installs, updates or removes Fireteam.
 * Run it from anywhere (Downloads is fine). It finds Zombies Aren't Real
 * through Steam's own library list, or asks for the folder if it can't.
 *
 * Install / update does what install.bat does:
 *   - backs up steam_cloud once (steam_cloud_backup_fireteam)
 *   - keeps the real Steam DLL as steam_api64_o.dll (first time only)
 *   - puts the Fireteam DLL in as steam_api64.dll
 *   - writes fireteam.ini only if there isn't one (your settings stay)
 *   - puts README.txt, fireteam.ini (defaults) and uninstall.bat in a Fireteam folder
 * Uninstall does what uninstall.bat does, for any Fireteam version.
 * It opens with buttons: Install / Update, Uninstall, Cancel.
 */
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <wchar.h>
#include <stdio.h>
#include <commctrl.h>
#include "payload.h"   /* zar_dll, zar_ini, zar_readme, zar_uninstall, zar_notices (+ _len) */

#define TITLE L"Maxwell Simple Installer - Fireteam " ZAR_VERSION_W
#define GAME_EXE L"zombies-arent-real.exe"
#define APPID "5185890"

static wchar_t game[MAX_PATH];

static int exists(const wchar_t *p) { return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }

static void join(wchar_t *out, const wchar_t *a, const wchar_t *b)
{
    _snwprintf(out, MAX_PATH, L"%s\\%s", a, b);
    out[MAX_PATH - 1] = 0;
}

static int is_game_dir(const wchar_t *dir)
{
    wchar_t p[MAX_PATH];
    join(p, dir, GAME_EXE);
    return exists(p);
}

/* Read a whole small text file. */
static char *slurp(const wchar_t *path, DWORD *n)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    DWORD sz, got = 0;
    char *b;
    if (h == INVALID_HANDLE_VALUE) return NULL;
    sz = GetFileSize(h, NULL);
    if (sz == INVALID_FILE_SIZE || sz > (64u << 20)) { CloseHandle(h); return NULL; }
    b = (char *)malloc(sz + 1);
    if (b && !ReadFile(h, b, sz, &got, NULL)) got = 0;
    CloseHandle(h);
    if (!b) return NULL;
    b[got] = 0;
    if (n) *n = got;
    return b;
}

/* The next "quoted" value after key in a Valve .vdf/.acf, unescaping \\ . */
static const char *vdf_value(const char *s, const char *key, char *out, size_t cap)
{
    char k[64];
    const char *p;
    size_t o = 0;
    _snprintf(k, sizeof k, "\"%s\"", key);
    p = strstr(s, k);
    if (!p) return NULL;
    p += strlen(k);
    while (*p && *p != '"') p++;
    if (*p != '"') return NULL;
    p++;
    while (*p && *p != '"' && o + 1 < cap) {
        if (*p == '\\' && p[1]) p++;
        out[o++] = *p++;
    }
    out[o] = 0;
    return *p ? p + 1 : p;
}

/* A Steam library folder: is the game in it? */
static int try_library(const wchar_t *lib)
{
    wchar_t man[MAX_PATH], dir[MAX_PATH], common[MAX_PATH];
    char *acf, name[MAX_PATH];
    join(man, lib, L"steamapps\\appmanifest_" APPID ".acf");
    acf = slurp(man, NULL);
    if (acf) {
        if (vdf_value(acf, "installdir", name, sizeof name)) {
            wchar_t wname[MAX_PATH];
            MultiByteToWideChar(CP_UTF8, 0, name, -1, wname, MAX_PATH);
            join(common, lib, L"steamapps\\common");
            join(dir, common, wname);
            if (is_game_dir(dir)) { wcscpy(game, dir); free(acf); return 1; }
        }
        free(acf);
    }
    join(dir, lib, L"steamapps\\common\\Zombies-Arent-Real");
    if (is_game_dir(dir)) { wcscpy(game, dir); return 1; }
    return 0;
}

static int find_via_steam(void)
{
    wchar_t steam[MAX_PATH] = L"", vdfp[MAX_PATH];
    DWORD sz = sizeof steam;
    char *vdf;
    const char *p;
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", 0, KEY_READ, &k) == ERROR_SUCCESS) {
        if (RegQueryValueExW(k, L"SteamPath", NULL, NULL, (BYTE *)steam, &sz) != ERROR_SUCCESS) steam[0] = 0;
        RegCloseKey(k);
    }
    if (!steam[0]) {
        sz = sizeof steam;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Valve\\Steam", 0, KEY_READ, &k) == ERROR_SUCCESS) {
            if (RegQueryValueExW(k, L"InstallPath", NULL, NULL, (BYTE *)steam, &sz) != ERROR_SUCCESS) steam[0] = 0;
            RegCloseKey(k);
        }
    }
    if (!steam[0]) return 0;
    for (wchar_t *c = steam; *c; c++) if (*c == L'/') *c = L'\\';
    if (try_library(steam)) return 1;
    join(vdfp, steam, L"steamapps\\libraryfolders.vdf");
    vdf = slurp(vdfp, NULL);
    if (!vdf) return 0;
    p = vdf;
    for (;;) {
        char path[MAX_PATH];
        wchar_t wpath[MAX_PATH];
        p = vdf_value(p, "path", path, sizeof path);
        if (!p) break;
        MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, MAX_PATH);
        if (try_library(wpath)) { free(vdf); return 1; }
    }
    free(vdf);
    return 0;
}

static int find_near_me(void)
{
    wchar_t me[MAX_PATH], *s;
    int up;
    GetModuleFileNameW(NULL, me, MAX_PATH);
    for (up = 0; up < 3; up++) {
        s = wcsrchr(me, L'\\');
        if (!s) return 0;
        *s = 0;
        if (is_game_dir(me)) { wcscpy(game, me); return 1; }
    }
    return 0;
}

static int ask_for_folder(void)
{
    BROWSEINFOW bi;
    PIDLIST_ABSOLUTE id;
    wchar_t p[MAX_PATH];
    for (;;) {
        memset(&bi, 0, sizeof bi);
        bi.lpszTitle = L"Fireteam couldn't find Zombies Aren't Real. Pick the game folder "
                       L"(the one with zombies-arent-real.exe in it). In Steam: right-click the game > "
                       L"Manage > Browse local files shows where it is.";
        bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
        id = SHBrowseForFolderW(&bi);
        if (!id) return 0;
        if (SHGetPathFromIDListW(id, p) && is_game_dir(p)) { wcscpy(game, p); CoTaskMemFree(id); return 1; }
        CoTaskMemFree(id);
        if (MessageBoxW(NULL, L"That folder doesn't have zombies-arent-real.exe in it. Try again?", TITLE,
                        MB_RETRYCANCEL | MB_ICONWARNING) != IDRETRY) return 0;
    }
}

static int game_running(void)
{
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W e;
    int found = 0;
    if (s == INVALID_HANDLE_VALUE) return 0;
    e.dwSize = sizeof e;
    if (Process32FirstW(s, &e)) do { if (!_wcsicmp(e.szExeFile, GAME_EXE)) found = 1; } while (!found && Process32NextW(s, &e));
    CloseHandle(s);
    return found;
}

static int write_file(const wchar_t *path, const unsigned char *d, unsigned n)
{
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD w = 0;
    BOOL ok;
    if (h == INVALID_HANDLE_VALUE) return 0;
    ok = WriteFile(h, d, n, &w, NULL) && w == n;
    CloseHandle(h);
    return ok;
}

/* Does this file contain the text? (Spots a Fireteam DLL, or a zarmod one from before the rename.) */
static int file_has(const wchar_t *path, const char *needle)
{
    DWORD n = 0, i, k = (DWORD)strlen(needle);
    char *b = slurp(path, &n);
    int found = 0;
    if (!b) return 0;
    for (i = 0; i + k <= n && !found; i++) if (!memcmp(b + i, needle, k)) found = 1;
    free(b);
    return found;
}

static int delete_tree(const wchar_t *path);
static int is_mod_dll(const wchar_t *p) { return file_has(p, "Fireteam %s") || file_has(p, "zarmod"); }

/* Before 0.7 the mod was called zarmod: carry its settings and owners file over, drop its folder. */
static void migrate_old_names(void)
{
    wchar_t a[MAX_PATH], b[MAX_PATH];
    join(a, game, L"zarmod.ini");        join(b, game, L"fireteam.ini");
    if (exists(a) && !exists(b)) MoveFileW(a, b); else if (exists(a)) DeleteFileW(a);
    join(a, game, L"zarmod_owners.txt"); join(b, game, L"fireteam_owners.txt");
    if (exists(a) && !exists(b)) MoveFileW(a, b); else if (exists(a)) DeleteFileW(a);
    join(a, game, L"zarmod");
    if (exists(a)) delete_tree(a);
}

static int copy_tree(const wchar_t *from, const wchar_t *to)
{
    wchar_t f[MAX_PATH + 2] = { 0 }, t[MAX_PATH + 2] = { 0 };
    SHFILEOPSTRUCTW op;
    wcsncpy(f, from, MAX_PATH);
    wcsncpy(t, to, MAX_PATH);
    memset(&op, 0, sizeof op);
    op.wFunc = FO_COPY;
    op.pFrom = f;
    op.pTo = t;
    op.fFlags = FOF_SILENT | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_NOCONFIRMMKDIR;
    return SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted;
}

static int delete_tree(const wchar_t *path)
{
    wchar_t f[MAX_PATH + 2] = { 0 };
    SHFILEOPSTRUCTW op;
    wcsncpy(f, path, MAX_PATH);
    memset(&op, 0, sizeof op);
    op.wFunc = FO_DELETE;
    op.pFrom = f;
    op.fFlags = FOF_SILENT | FOF_NOCONFIRMATION | FOF_NOERRORUI;
    return SHFileOperationW(&op) == 0;
}

static void fail(const wchar_t *what)
{
    wchar_t m[1024];
    DWORD e = GetLastError();
    _snwprintf(m, 1024, L"%s\n\nNothing else was changed after this step. Make sure the game is closed and try again.%s",
               what, e == ERROR_ACCESS_DENIED ? L"\n\n(Windows said access denied: try right-click > Run as administrator.)" : L"");
    MessageBoxW(NULL, m, TITLE, MB_OK | MB_ICONERROR);
}

static int install(void)
{
    wchar_t dll[MAX_PATH], orig[MAX_PATH], ini[MAX_PATH], cloud[MAX_PATH], backup[MAX_PATH], dir[MAX_PATH], p[MAX_PATH];
    wchar_t done[1024];
    int had_ini, updating;
    join(dll, game, L"steam_api64.dll");
    join(orig, game, L"steam_api64_o.dll");
    join(ini, game, L"fireteam.ini");
    join(cloud, game, L"steam_cloud");
    join(backup, game, L"steam_cloud_backup_fireteam");
    join(dir, game, L"Fireteam");
    updating = exists(orig);
    migrate_old_names();

    /* 1. saves, once */
    join(p, game, L"steam_cloud_backup_zarmod");               /* the backup from zarmod days counts */
    if (!exists(backup) && !exists(p) && exists(cloud) && !copy_tree(cloud, backup)) { fail(L"Couldn't back up your saves (steam_cloud)."); return 0; }

    /* 2. keep the real Steam DLL, first time only */
    if (!exists(orig)) {
        if (!exists(dll)) { SetLastError(0); fail(L"steam_api64.dll is missing from the game folder. In Steam: right-click the game > Properties > Installed Files > Verify integrity, then run this again."); return 0; }
        if (is_mod_dll(dll)) { SetLastError(0); fail(L"The game's steam_api64.dll is already a Fireteam DLL but the original copy is missing. In Steam: Verify integrity of game files, then run this again."); return 0; }
        if (!MoveFileW(dll, orig)) { fail(L"Couldn't rename steam_api64.dll to steam_api64_o.dll."); return 0; }
    }

    /* 3. the mod */
    if (!write_file(dll, zar_dll, zar_dll_len)) { fail(L"Couldn't write the Fireteam DLL."); return 0; }

    /* 4. settings: keep yours */
    had_ini = exists(ini);
    if (!had_ini && !write_file(ini, zar_ini, zar_ini_len)) { fail(L"Couldn't write fireteam.ini."); return 0; }

    /* 5. the Fireteam folder: readme, default settings, uninstaller */
    CreateDirectoryW(dir, NULL);
    join(p, dir, L"README.txt");     write_file(p, zar_readme, zar_readme_len);
    join(p, dir, L"fireteam.ini");     write_file(p, zar_ini, zar_ini_len);
    join(p, dir, L"uninstall.bat");  write_file(p, zar_uninstall, zar_uninstall_len);
    join(p, dir, L"THIRD_PARTY_NOTICES.txt"); write_file(p, zar_notices, zar_notices_len);
    join(p, dir, L"install.bat");    DeleteFileW(p);          /* old installers: this replaces them */
    join(p, dir, L"steam_api64.dll"); DeleteFileW(p);
    join(p, dir, L"test-host.bat");  DeleteFileW(p);
    join(p, dir, L"test-join.bat");  DeleteFileW(p);

    _snwprintf(done, 1024,
               L"Fireteam %s is %s.\n\nGame folder:\n%s\n\n%s\n\nStart the game: the main menu should say \"Fireteam %s loaded\". "
               L"Everyone in the session needs this same version.",
               ZAR_VERSION_W, updating ? L"updated" : L"installed", game,
               had_ini ? L"Your fireteam.ini settings were kept." : L"Settings are in fireteam.ini in the game folder.",
               ZAR_VERSION_W);
    MessageBoxW(NULL, done, TITLE, MB_OK | MB_ICONINFORMATION);
    return 1;
}

static int uninstall(void)
{
    wchar_t dll[MAX_PATH], orig[MAX_PATH], p[MAX_PATH], logs[MAX_PATH], pat[MAX_PATH], cloud[MAX_PATH], backup[MAX_PATH];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    join(dll, game, L"steam_api64.dll");
    join(orig, game, L"steam_api64_o.dll");
    if (exists(orig)) {
        if (exists(dll) && !DeleteFileW(dll)) { fail(L"Couldn't remove the Fireteam DLL."); return 0; }
        if (!MoveFileW(orig, dll)) { fail(L"Couldn't put the original steam_api64.dll back. In Steam: Verify integrity of game files."); return 0; }
    }
    static const wchar_t *const names[2] = { L"fireteam", L"zarmod" };   /* zarmod: the name before 0.7 */
    int k;
    join(logs, game, L"logs");
    for (k = 0; k < 2; k++) {
        wchar_t nm[64];
        _snwprintf(nm, 64, L"%s.ini", names[k]);           join(p, game, nm); DeleteFileW(p);
        _snwprintf(nm, 64, L"%s_owners.txt", names[k]);    join(p, game, nm); DeleteFileW(p);
        _snwprintf(nm, 64, L"%s-*.txt", names[k]);         join(pat, logs, nm);
        h = FindFirstFileW(pat, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do { join(p, logs, fd.cFileName); DeleteFileW(p); } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        _snwprintf(nm, 64, L"%s-v*.zip", names[k]);        join(pat, game, nm);
        h = FindFirstFileW(pat, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do { join(p, game, fd.cFileName); DeleteFileW(p); } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        join(p, game, k ? L"zarmod" : L"Fireteam");
        if (exists(p)) delete_tree(p);
    }
    join(cloud, game, L"steam_cloud");
    join(backup, game, L"steam_cloud_backup_fireteam");
    if (!exists(backup)) join(backup, game, L"steam_cloud_backup_zarmod");
    if (exists(backup)) {
        if (!exists(cloud))
            MessageBoxW(NULL, L"Kept your save backup (steam_cloud_backup_...): your steam_cloud folder is missing, so the backup may be your only copy of your saves.", TITLE, MB_OK | MB_ICONWARNING);
        else if (MessageBoxW(NULL, L"The save backup folder (steam_cloud_backup_...) is a copy of your saves from before the mod was installed.\n\nDelete it?", TITLE,
                             MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES)
            delete_tree(backup);
    }
    MessageBoxW(NULL, L"Fireteam removed. The game is back to normal; its own files, saves and logs weren't touched.", TITLE, MB_OK | MB_ICONINFORMATION);
    return 1;
}

enum { BTN_INSTALL = 100, BTN_UNINSTALL = 101 };

static int choose(int installed, int broken)
{
    TASKDIALOGCONFIG tc;
    TASKDIALOG_BUTTON b[2];
    wchar_t main[128], content[1024], inst[256];
    int pressed = IDCANCEL;
    _snwprintf(main, 128, installed ? L"Fireteam is installed" : L"Fireteam isn't installed yet");
    _snwprintf(content, 1024, L"Game folder:\n%s%s", game,
               broken ? L"\n\nThe game's steam_api64.dll is a Fireteam DLL but the original copy is missing. "
                        L"In Steam: right-click the game > Properties > Installed Files > Verify integrity, then come back." : L"");
    _snwprintf(inst, 256, installed ? L"Update to Fireteam %s\nKeeps your settings. Everyone in the session needs the same version."
                                    : L"Install Fireteam %s\n3-4 player co-op. Your saves are backed up first.", ZAR_VERSION_W);
    b[0].nButtonID = BTN_INSTALL;   b[0].pszButtonText = inst;
    b[1].nButtonID = BTN_UNINSTALL; b[1].pszButtonText = L"Uninstall Fireteam\nPuts the original Steam file back and deletes Fireteam's settings, logs and folder. Your saves aren't touched.";
    memset(&tc, 0, sizeof tc);
    tc.cbSize = sizeof tc;
    tc.dwFlags = TDF_USE_COMMAND_LINKS | TDF_ALLOW_DIALOG_CANCELLATION;
    tc.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    tc.pszWindowTitle = TITLE;
    tc.pszMainIcon = TD_INFORMATION_ICON;
    tc.pszMainInstruction = main;
    tc.pszContent = content;
    tc.pButtons = broken ? b + 1 : b;
    tc.cButtons = broken ? 1 : 2;
    tc.nDefaultButton = broken ? BTN_UNINSTALL : BTN_INSTALL;
    if (FAILED(TaskDialogIndirect(&tc, &pressed, NULL, NULL))) {
        /* very old Windows: plain boxes */
        wchar_t m[1024];
        _snwprintf(m, 1024, L"%s\n\nYes = %s Fireteam %s\nNo = uninstall Fireteam\nCancel = do nothing", content,
                   installed ? L"update to" : L"install", ZAR_VERSION_W);
        pressed = MessageBoxW(NULL, m, TITLE, MB_YESNOCANCEL | MB_ICONQUESTION);
        pressed = pressed == IDYES ? BTN_INSTALL : pressed == IDNO ? BTN_UNINSTALL : IDCANCEL;
    }
    return pressed;
}

int WINAPI wWinMain(HINSTANCE hi, HINSTANCE hp, PWSTR cmd, int show)
{
    wchar_t orig[MAX_PATH], dll[MAX_PATH], ini[MAX_PATH], dir[MAX_PATH];
    INITCOMMONCONTROLSEX icc = { sizeof icc, ICC_STANDARD_CLASSES };
    int installed, broken, leftovers, pick;
    (void)hi; (void)hp; (void)cmd; (void)show;
    InitCommonControlsEx(&icc);
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (!find_near_me() && !find_via_steam() && !ask_for_folder()) return 1;
    join(orig, game, L"steam_api64_o.dll");
    join(dll, game, L"steam_api64.dll");
    join(ini, game, L"fireteam.ini");
    join(dir, game, L"Fireteam");
    installed = exists(orig);
    broken = !installed && is_mod_dll(dll);
    {
        wchar_t o1[MAX_PATH], o2[MAX_PATH];
        join(o1, game, L"zarmod.ini"); join(o2, game, L"zarmod");
        leftovers = exists(ini) || exists(dir) || exists(o1) || exists(o2);
    }
    pick = choose(installed || broken, broken);
    if (pick != BTN_INSTALL && pick != BTN_UNINSTALL) return 0;
    if (pick == BTN_UNINSTALL && !installed && !broken && !leftovers) {
        MessageBoxW(NULL, L"Fireteam isn't installed here, so there's nothing to remove.", TITLE, MB_OK | MB_ICONINFORMATION);
        return 0;
    }
    while (game_running())
        if (MessageBoxW(NULL, L"Zombies Aren't Real is running. Close the game, then press Retry.", TITLE,
                        MB_RETRYCANCEL | MB_ICONWARNING) != IDRETRY) return 1;
    return pick == BTN_INSTALL ? !install() : !uninstall();
}
