/*
 * setup_explorer.exe - installs / restores the custom Wine explorer.exe.
 *
 * Standalone Win32 program (built with mingw-w64 by the GitHub workflow, NOT
 * part of the Wine tree). Both explorer builds are embedded as resources, so
 * this one file is the whole installer.
 *
 *   setup_explorer.exe                GUI: Install / Restore / Reset settings
 *   setup_explorer.exe /install       no GUI, installs, exit code 0 = all OK
 *   setup_explorer.exe /restore       no GUI, puts the original files back
 *   setup_explorer.exe /reset         no GUI, resets the taskbar settings
 *
 * Safety rules (this is what keeps Wine from breaking):
 *   - refuses to run outside Wine (replacing the real Windows explorer would
 *     leave a machine without a shell);
 *   - checks that each embedded file is a PE of the right architecture before
 *     it writes anything;
 *   - backs every original up ONCE as explorer.exe.orig and refuses to touch a
 *     file whose backup failed;
 *   - writes explorer.exe.new first, then renames it over the target, so a
 *     running explorer never sees a half-written file;
 *   - verifies the size of what it wrote and logs everything to
 *     setup_explorer.log next to the program.
 *
 * License: LGPL 2.1 or later, like the rest of this project.
 */

#include <windows.h>
#include <commctrl.h>
#include <stdarg.h>
#include <wchar.h>
#include <string.h>

#define IDR_EXPLORER32   101
#define IDR_EXPLORER64   102
#define IDR_FM32         103      /* Files (WinShellFM) 32-bit, optional */
#define IDR_FM64         104      /* Files (WinShellFM) 64-bit, optional */

#define ID_INSTALL       201
#define ID_RESTORE       202
#define ID_RESET         203
#define ID_CLOSE         204
#define ID_LOG           205
#define ID_INFO          206

#define MAX_TARGETS      48
#define KEY_TASKBAR      L"Software\\Wine\\Explorer\\Taskbar"

struct target
{
    WCHAR path[MAX_PATH];
    int   bits;                 /* 32 or 64: which build belongs here */
    int   fm;                   /* 1: winshellfm.exe is installed next to it too */
};

static struct target g_targets[MAX_TARGETS];
static int   g_ntargets;
static HWND  g_wnd, g_log;
static WCHAR g_logfile[MAX_PATH];
static BOOL  g_silent;
static BOOL  g_wow64_prefix;
static BOOL  g_install_fm = TRUE;      /* also install the Files (WinShellFM) app */
static void  pump_messages(void);

/* ------------------------------------------------------------------ */
/* logging                                                              */
/* ------------------------------------------------------------------ */

static void say( const WCHAR *fmt, ... )
{
    WCHAR line[1100];
    WCHAR full[1110];
    va_list ap;
    char utf8[3400];
    int n;

    va_start( ap, fmt );
    wvsprintfW( line, fmt, ap );
    va_end( ap );
    lstrcpyW( full, line );
    lstrcatW( full, L"\r\n" );

    if (g_log)
    {
        int len = GetWindowTextLengthW( g_log );

        SendMessageW( g_log, EM_SETSEL, len, len );
        SendMessageW( g_log, EM_REPLACESEL, FALSE, (LPARAM)full );
        pump_messages();
    }
    if (g_logfile[0])
    {
        HANDLE f = CreateFileW( g_logfile, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, NULL );
        if (f != INVALID_HANDLE_VALUE)
        {
            DWORD written;

            n = WideCharToMultiByte( CP_UTF8, 0, full, -1, utf8, sizeof(utf8), NULL, NULL );
            if (n > 1) WriteFile( f, utf8, n - 1, &written, NULL );
            CloseHandle( f );
        }
    }
}

/* ------------------------------------------------------------------ */
/* environment checks                                                   */
/* ------------------------------------------------------------------ */

static BOOL running_on_wine( WCHAR *version, int len )
{
    HMODULE ntdll = GetModuleHandleW( L"ntdll.dll" );
    const char *(__cdecl *get_version)(void) = NULL;
    HKEY key;

    version[0] = 0;
    if (ntdll) get_version = (const char *(__cdecl *)(void))GetProcAddress( ntdll, "wine_get_version" );
    if (get_version)
    {
        MultiByteToWideChar( CP_ACP, 0, get_version(), -1, version, len );
        return TRUE;
    }
    if (!RegOpenKeyExW( HKEY_CURRENT_USER, L"Software\\Wine", 0, KEY_READ, &key ))
    {
        RegCloseKey( key );
        lstrcpynW( version, L"(unknown)", len );
        return TRUE;
    }
    return FALSE;
}

static BOOL dir_exists( const WCHAR *path )
{
    DWORD a = GetFileAttributesW( path );

    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static BOOL file_exists( const WCHAR *path )
{
    DWORD a = GetFileAttributesW( path );

    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static DWORD file_size( const WCHAR *path )
{
    WIN32_FILE_ATTRIBUTE_DATA d;

    if (!GetFileAttributesExW( path, GetFileExInfoStandard, &d )) return 0;
    return d.nFileSizeLow;
}

/* a 32-bit setup running inside a 64-bit prefix would otherwise see
 * system32 redirected to syswow64 */
static void disable_fs_redirection(void)
{
    BOOL (WINAPI *disable)( PVOID * );
    PVOID old = NULL;
    HMODULE k32 = GetModuleHandleW( L"kernel32.dll" );

    disable = k32 ? (BOOL (WINAPI *)( PVOID * ))GetProcAddress( k32, "Wow64DisableWow64FsRedirection" ) : NULL;
    if (disable) disable( &old );
}

/* ------------------------------------------------------------------ */
/* embedded builds                                                      */
/* ------------------------------------------------------------------ */

static const BYTE *get_resource( int id, DWORD *size )
{
    HRSRC res = FindResourceW( NULL, MAKEINTRESOURCEW( id ), RT_RCDATA );
    HGLOBAL mem;

    *size = 0;
    if (!res) return NULL;
    if (!(mem = LoadResource( NULL, res ))) return NULL;
    *size = SizeofResource( NULL, res );
    return LockResource( mem );
}

static BOOL check_pe( const BYTE *data, DWORD size, WORD machine )
{
    const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)data;
    DWORD off;

    if (!data || size < 0x1000 || dos->e_magic != IMAGE_DOS_SIGNATURE) return FALSE;
    off = (DWORD)dos->e_lfanew;
    if (off < sizeof(*dos) || off + 4 + sizeof(IMAGE_FILE_HEADER) > size) return FALSE;
    if (*(const DWORD *)(data + off) != IMAGE_NT_SIGNATURE) return FALSE;
    return ((const IMAGE_FILE_HEADER *)(data + off + 4))->Machine == machine;
}

/* ------------------------------------------------------------------ */
/* finding the files to replace                                         */
/* ------------------------------------------------------------------ */

static int add_target( const WCHAR *path, int bits )
{
    int i;

    for (i = 0; i < g_ntargets; i++)
        if (!lstrcmpiW( g_targets[i].path, path )) return i;
    if (g_ntargets >= MAX_TARGETS) return -1;
    lstrcpynW( g_targets[g_ntargets].path, path, MAX_PATH );
    g_targets[g_ntargets].bits = bits;
    g_targets[g_ntargets].fm = 0;
    return g_ntargets++;
}

static void add_windows_target( const WCHAR *path, int bits )
{
    int i = add_target( path, bits );

    if (i >= 0) g_targets[i].fm = 1;       /* the file manager lives next to these three only */
}

static void classify_and_add( const WCHAR *path )
{
    WCHAR low[MAX_PATH];

    lstrcpynW( low, path, MAX_PATH );
    CharLowerBuffW( low, lstrlenW( low ) );
    if (wcsstr( low, L"x86_64-windows" )) add_target( path, 64 );
    else if (wcsstr( low, L"i386-windows" )) add_target( path, 32 );
    else say( L"[skip] other architecture, no matching build embedded: %s", path );
}

static void scan_dir( const WCHAR *dir, int depth )
{
    WIN32_FIND_DATAW fd;
    WCHAR pattern[MAX_PATH], sub[MAX_PATH];
    HANDLE h;

    if (lstrlenW( dir ) + 3 >= MAX_PATH) return;
    wsprintfW( pattern, L"%s\\*", dir );
    if ((h = FindFirstFileW( pattern, &fd )) == INVALID_HANDLE_VALUE) return;

    do
    {
        if (fd.cFileName[0] == '.' && (!fd.cFileName[1] || (fd.cFileName[1] == '.' && !fd.cFileName[2])))
            continue;
        if (lstrlenW( dir ) + 1 + lstrlenW( fd.cFileName ) >= MAX_PATH) continue;
        wsprintfW( sub, L"%s\\%s", dir, fd.cFileName );

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && depth < 4)
                scan_dir( sub, depth + 1 );
        }
        else if (!lstrcmpiW( fd.cFileName, L"explorer.exe" )) classify_and_add( sub );
    }
    while (FindNextFileW( h, &fd ));
    FindClose( h );
}

static void collect_targets(void)
{
    static const WCHAR *const roots[] =
    {
        L"Z:\\opt\\wine\\lib", L"Z:\\opt\\wine\\lib64", L"Z:\\usr\\lib\\wine",
        L"Z:\\usr\\lib64\\wine", L"Z:\\usr\\lib32\\wine"
    };
    WCHAR windir[MAX_PATH], p[MAX_PATH];
    int sys_bits;
    unsigned int i;

    g_ntargets = 0;
    GetWindowsDirectoryW( windir, MAX_PATH );

    wsprintfW( p, L"%s\\syswow64", windir );
    g_wow64_prefix = dir_exists( p );
    sys_bits = g_wow64_prefix ? 64 : 32;

    wsprintfW( p, L"%s\\explorer.exe", windir );          add_windows_target( p, sys_bits );
    wsprintfW( p, L"%s\\system32\\explorer.exe", windir );
    if (dir_exists( windir )) add_windows_target( p, sys_bits );
    if (g_wow64_prefix)
    {
        wsprintfW( p, L"%s\\syswow64\\explorer.exe", windir );
        add_windows_target( p, 32 );
    }

    for (i = 0; i < sizeof(roots) / sizeof(roots[0]); i++)
        if (dir_exists( roots[i] )) scan_dir( roots[i], 0 );
}

/* ------------------------------------------------------------------ */
/* replacing one file                                                   */
/* ------------------------------------------------------------------ */

static BOOL write_new_file( const WCHAR *path, const BYTE *data, DWORD size )
{
    HANDLE f = CreateFileW( path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL );
    DWORD written = 0;
    BOOL ok;

    if (f == INVALID_HANDLE_VALUE) return FALSE;
    ok = WriteFile( f, data, size, &written, NULL ) && written == size;
    FlushFileBuffers( f );
    CloseHandle( f );
    return ok && file_size( path ) == size;
}

/* stage next to the target, then rename over it; direct overwrite as a fallback */
static BOOL swap_in( const WCHAR *target, const WCHAR *staged )
{
    if (MoveFileExW( staged, target, MOVEFILE_REPLACE_EXISTING )) return TRUE;
    if (CopyFileW( staged, target, FALSE ))
    {
        DeleteFileW( staged );
        return TRUE;
    }
    return FALSE;
}

static BOOL install_one( const struct target *t, const BYTE *data, DWORD size )
{
    WCHAR dir[MAX_PATH], orig[MAX_PATH], staged[MAX_PATH];
    WCHAR *slash;

    lstrcpynW( dir, t->path, MAX_PATH );
    if ((slash = wcsrchr( dir, '\\' ))) *slash = 0;
    if (!dir_exists( dir ))
    {
        say( L"[skip] folder does not exist: %s", dir );
        return TRUE;
    }

    wsprintfW( orig, L"%s.orig", t->path );
    wsprintfW( staged, L"%s.new", t->path );

    if (file_exists( t->path ) && !file_exists( orig ))
    {
        if (!CopyFileW( t->path, orig, TRUE ))
        {
            say( L"[FAIL] could not back up %s - NOT touching it", t->path );
            return FALSE;
        }
    }
    if (!write_new_file( staged, data, size ))
    {
        say( L"[FAIL] could not write %s", staged );
        DeleteFileW( staged );
        return FALSE;
    }
    if (!swap_in( t->path, staged ) || file_size( t->path ) != size)
    {
        say( L"[FAIL] could not replace %s (close the running desktop and try again)", t->path );
        DeleteFileW( staged );
        return FALSE;
    }
    say( L"[ OK ] %s  (%d-bit, %lu bytes)", t->path, t->bits, size );
    return TRUE;
}

static BOOL restore_one( const struct target *t )
{
    WCHAR orig[MAX_PATH], staged[MAX_PATH];

    wsprintfW( orig, L"%s.orig", t->path );
    wsprintfW( staged, L"%s.new", t->path );
    if (!file_exists( orig ))
    {
        say( L"[skip] no backup for %s", t->path );
        return TRUE;
    }
    if (!CopyFileW( orig, staged, FALSE ) || !swap_in( t->path, staged ))
    {
        say( L"[FAIL] could not restore %s", t->path );
        DeleteFileW( staged );
        return FALSE;
    }
    say( L"[ OK ] restored %s", t->path );
    return TRUE;
}

/* ------------------------------------------------------------------ */
/* actions                                                              */
/* ------------------------------------------------------------------ */

static void set_booting_flag( DWORD value )
{
    HKEY key;

    if (RegCreateKeyExW( HKEY_CURRENT_USER, KEY_TASKBAR, 0, NULL, 0, KEY_SET_VALUE, NULL, &key, NULL )) return;
    RegSetValueExW( key, L"Booting", 0, REG_DWORD, (const BYTE *)&value, sizeof(value) );
    RegCloseKey( key );
}


/* ------------------------------------------------------------------ */
/* Files (WinShellFM): the file manager window used by explorer.exe     */
/* ------------------------------------------------------------------ */

static void fm_path_for( const struct target *t, WCHAR *out )
{
    WCHAR *slash;

    lstrcpynW( out, t->path, MAX_PATH );
    if ((slash = wcsrchr( out, '\\' ))) *slash = 0;
    lstrcatW( out, L"\\winshellfm.exe" );
}

static int install_filemanager(void)
{
    DWORD s32 = 0, s64 = 0;
    const BYTE *f32 = get_resource( IDR_FM32, &s32 );
    const BYTE *f64 = get_resource( IDR_FM64, &s64 );
    BOOL ok32 = check_pe( f32, s32, IMAGE_FILE_MACHINE_I386 );
    BOOL ok64 = check_pe( f64, s64, IMAGE_FILE_MACHINE_AMD64 );
    int i, failed = 0;

    if (!g_install_fm)
    {
        say( L"[skip] the Files (winshellfm.exe) app was not selected." );
        return 0;
    }
    if (!ok32 && !ok64)
    {
        say( L"[skip] this setup does not contain Files (winshellfm.exe): explorer keeps its built-in file manager window." );
        return 0;
    }
    say( L"--- Files (winshellfm.exe), the file manager window ---" );
    for (i = 0; i < g_ntargets; i++)
    {
        WCHAR dest[MAX_PATH], staged[MAX_PATH];
        const BYTE *data = g_targets[i].bits == 64 ? f64 : f32;
        DWORD size = g_targets[i].bits == 64 ? s64 : s32;

        if (!g_targets[i].fm) continue;
        if (g_targets[i].bits == 64 ? !ok64 : !ok32)
        {
            say( L"[skip] no %d-bit Files build embedded for %s", g_targets[i].bits, g_targets[i].path );
            continue;
        }
        fm_path_for( &g_targets[i], dest );
        wsprintfW( staged, L"%s.new", dest );
        if (!write_new_file( staged, data, size ) || !swap_in( dest, staged ) || file_size( dest ) != size)
        {
            say( L"[FAIL] could not write %s", dest );
            DeleteFileW( staged );
            failed++;
            continue;
        }
        say( L"[ OK ] %s  (%d-bit, %lu bytes)", dest, g_targets[i].bits, size );
    }
    return failed;
}

static void remove_filemanager(void)
{
    int i;

    for (i = 0; i < g_ntargets; i++)
    {
        WCHAR dest[MAX_PATH];

        if (!g_targets[i].fm) continue;
        fm_path_for( &g_targets[i], dest );
        if (!file_exists( dest )) continue;
        if (DeleteFileW( dest )) say( L"[ OK ] removed %s", dest );
        else say( L"[skip] could not remove %s (in use? restart the container first)", dest );
    }
}

static BOOL environment_ok(void)
{
    WCHAR ver[64];

    if (!running_on_wine( ver, ARRAYSIZE(ver) ))
    {
        say( L"[STOP] This does not look like Wine. Replacing the real Windows explorer.exe could" );
        say( L"       leave the machine without a desktop, so setup refuses to run here." );
        return FALSE;
    }
    return TRUE;
}

static int do_install(void)
{
    DWORD size32, size64;
    const BYTE *exe32 = get_resource( IDR_EXPLORER32, &size32 );
    const BYTE *exe64 = get_resource( IDR_EXPLORER64, &size64 );
    int i, failed = 0;

    say( L"=== Install custom explorer ===" );
    say( L"The native File Explorer (ribbon window) is part of explorer.exe." );
    if (!environment_ok()) return 1;

    if (!check_pe( exe32, size32, IMAGE_FILE_MACHINE_I386 ) ||
        !check_pe( exe64, size64, IMAGE_FILE_MACHINE_AMD64 ))
    {
        say( L"[STOP] The embedded explorer files are missing or not valid 32/64-bit programs." );
        say( L"       Nothing was changed." );
        return 1;
    }

    collect_targets();
    say( L"Prefix: %s system32. %d file(s) to replace.", g_wow64_prefix ? L"64-bit" : L"32-bit", g_ntargets );

    for (i = 0; i < g_ntargets; i++)
        if (!install_one( &g_targets[i], g_targets[i].bits == 64 ? exe64 : exe32,
                          g_targets[i].bits == 64 ? size64 : size32 ))
            failed++;

    failed += install_filemanager();
    if (!failed) set_booting_flag( 0 );
    say( failed ? L"Finished with %d problem(s). See above." : L"Done. Restart the Winlator container now.", failed );
    return failed;
}

static int do_restore(void)
{
    int i, failed = 0;

    say( L"=== Restore original explorer ===" );
    if (!environment_ok()) return 1;
    collect_targets();
    for (i = 0; i < g_ntargets; i++)
        if (!restore_one( &g_targets[i] )) failed++;
    remove_filemanager();
    say( failed ? L"Finished with %d problem(s)." : L"Done. Restart the Winlator container now.", failed );
    return failed;
}

static int do_reset(void)
{
    say( L"=== Reset taskbar settings ===" );
    RegDeleteKeyW( HKEY_CURRENT_USER, KEY_TASKBAR L"\\Pinned" );
    RegDeleteKeyW( HKEY_CURRENT_USER, KEY_TASKBAR L"\\Tiles" );
    if (RegDeleteKeyW( HKEY_CURRENT_USER, KEY_TASKBAR ) == ERROR_SUCCESS)
        say( L"[ OK ] settings deleted; defaults are used at the next start." );
    else
        say( L"[skip] no saved settings found." );
    return 0;
}

/* ------------------------------------------------------------------ */
/* setup wizard window (looks like a Windows installer)                 */
/* ------------------------------------------------------------------ */

#define ID_BACK     301
#define ID_NEXT     302
#define ID_CANCEL   303
#define ID_TASK1    311
#define ID_TASK2    312
#define ID_TASK3    313
#define ID_OPT_FM   314
#define ID_ACCEPT   315
#define ID_PROGRESS 316
#define WM_RUN_TASK (WM_APP + 1)

#define WIN_W        620
#define WIN_H        460
#define BTN_BAR_H    52
#define BANNER_W     176
#define HEADER_H     64

enum { PG_WELCOME, PG_INFO, PG_TASK, PG_READY, PG_INSTALL, PG_FINISH, PG_COUNT };
enum { TASK_INSTALL, TASK_RESTORE, TASK_RESET };

#define MAX_PCTL 8
static HWND g_pctl[PG_COUNT][MAX_PCTL];
static int  g_pn[PG_COUNT];
static HWND g_bBack, g_bNext, g_bCancel, g_progress, g_status;
static HWND g_info_text, g_ready_text, g_finish_title, g_finish_text, g_accept, g_opt_fm, g_welcome_info;
static HFONT g_font, g_font_bold, g_font_title, g_font_big;
static HBRUSH g_white;
static int  g_page, g_task = TASK_INSTALL, g_result = 0, g_running;
static int  g_prog;

static void pump_messages(void)
{
    MSG m;

    if (!g_wnd) return;
    if (g_progress && g_running)
    {
        g_prog = g_prog < 92 ? g_prog + 4 : g_prog;
        SendMessageW( g_progress, PBM_SETPOS, g_prog, 0 );
    }
    while (PeekMessageW( &m, NULL, 0, 0, PM_REMOVE ))
    {
        TranslateMessage( &m );
        DispatchMessageW( &m );
    }
}

static HWND add_ctl( int page, const WCHAR *cls, const WCHAR *text, DWORD style, int x, int y, int w, int h, int id )
{
    HWND c = CreateWindowExW( 0, cls, text, WS_CHILD | style, x, y, w, h, g_wnd, (HMENU)(INT_PTR)id, NULL, NULL );

    SendMessageW( c, WM_SETFONT, (WPARAM)g_font, TRUE );
    if (page >= 0 && g_pn[page] < MAX_PCTL) g_pctl[page][g_pn[page]++] = c;
    return c;
}

static void detect_text( WCHAR *out )
{
    WCHAR ver[64];
    DWORD s32 = 0, s64 = 0, f32 = 0, f64 = 0;

    get_resource( IDR_EXPLORER32, &s32 );
    get_resource( IDR_EXPLORER64, &s64 );
    get_resource( IDR_FM32, &f32 );
    get_resource( IDR_FM64, &f64 );
    if (running_on_wine( ver, ARRAYSIZE(ver) ))
        wsprintfW( out, L"Wine %s was detected.\r\nExplorer: 32-bit %lu KB, 64-bit %lu KB.   Files app: 32-bit %lu KB, 64-bit %lu KB.",
                   ver, s32 / 1024, s64 / 1024, f32 / 1024, f64 / 1024 );
    else
        lstrcpyW( out, L"Wine was NOT detected. Setup will refuse to change anything outside Wine." );
}

static void set_buttons( void )
{
    const WCHAR *next = L"Next >";

    if (g_page == PG_READY) next = g_task == TASK_INSTALL ? L"Install" : (g_task == TASK_RESTORE ? L"Restore" : L"Reset");
    if (g_page == PG_FINISH) next = L"Finish";
    SetWindowTextW( g_bNext, next );
    EnableWindow( g_bBack, g_page > PG_WELCOME && g_page < PG_INSTALL );
    EnableWindow( g_bNext, !g_running && !(g_page == PG_INFO && SendMessageW( g_accept, BM_GETCHECK, 0, 0 ) != BST_CHECKED) );
    EnableWindow( g_bCancel, !g_running && g_page != PG_FINISH );
    ShowWindow( g_bCancel, g_page == PG_FINISH ? SW_HIDE : SW_SHOW );
    ShowWindow( g_bBack, g_page == PG_FINISH ? SW_HIDE : SW_SHOW );
}

static void prepare_ready_page( void )
{
    WCHAR t[700];

    collect_targets();
    if (g_task == TASK_INSTALL)
        wsprintfW( t, L"Setup is ready to install the custom explorer.\r\n\r\n"
                      L"   \x2022  explorer.exe will be replaced in %d place(s) (%d-bit prefix).\r\n"
                      L"   \x2022  Every original is saved once as explorer.exe.orig.\r\n"
                      L"   \x2022  The Files app (winshellfm.exe) will %s be installed.\r\n\r\n"
                      L"Click Install to continue, or Back to change your choices.",
                   g_ntargets, g_wow64_prefix ? 64 : 32, g_install_fm ? L"also" : L"not" );
    else if (g_task == TASK_RESTORE)
        wsprintfW( t, L"Setup will put the original explorer.exe back in %d place(s) and remove the Files app.\r\n\r\n"
                      L"Click Restore to continue, or Back to change your choices.", g_ntargets );
    else
        lstrcpyW( t, L"Setup will delete the saved taskbar, Start panel, pins and tiles settings.\r\n"
                     L"Defaults are used at the next start.\r\n\r\nClick Reset to continue, or Back to change your choices." );
    SetWindowTextW( g_ready_text, t );
}

static void show_page( int page )
{
    int p, i;

    g_page = page;
    for (p = 0; p < PG_COUNT; p++)
        for (i = 0; i < g_pn[p]; i++) ShowWindow( g_pctl[p][i], p == page ? SW_SHOW : SW_HIDE );
    if (page == PG_READY) prepare_ready_page();
    if (page == PG_INSTALL) { g_prog = 0; SendMessageW( g_progress, PBM_SETPOS, 0, 0 ); }
    set_buttons();
    InvalidateRect( g_wnd, NULL, TRUE );
    UpdateWindow( g_wnd );
}

static void run_task(void)
{
    g_running = 1;
    set_buttons();
    SetWindowTextW( g_status, g_task == TASK_INSTALL ? L"Installing the custom explorer..." :
                    (g_task == TASK_RESTORE ? L"Restoring the original explorer..." : L"Resetting settings...") );
    SetWindowTextW( g_log, L"" );
    if (g_task == TASK_INSTALL) g_result = do_install();
    else if (g_task == TASK_RESTORE) g_result = do_restore();
    else g_result = do_reset();
    g_running = 0;
    SendMessageW( g_progress, PBM_SETPOS, 100, 0 );

    if (g_result == 0)
    {
        SetWindowTextW( g_finish_title, g_task == TASK_INSTALL ? L"Setup has finished installing the custom explorer" :
                        (g_task == TASK_RESTORE ? L"The original explorer has been restored" : L"Settings were reset") );
        SetWindowTextW( g_finish_text,
                        g_task == TASK_RESET ? L"The saved settings were removed. Defaults are used at the next start."
                                             : L"Restart the Winlator container (or Wine) now to load the new files.\r\n\r\n"
                                               L"Click Finish to exit Setup." );
    }
    else
    {
        SetWindowTextW( g_finish_title, L"Setup did not complete" );
        SetWindowTextW( g_finish_text, L"One or more steps failed. Nothing is left half written: originals are kept as "
                                       L"explorer.exe.orig.\r\n\r\nThe details are in setup_explorer.log next to this program.\r\n\r\n"
                                       L"Click Finish to exit Setup." );
    }
    show_page( PG_FINISH );
}

static void go_next( void )
{
    switch (g_page)
    {
    case PG_WELCOME: show_page( PG_INFO ); break;
    case PG_INFO:    show_page( PG_TASK ); break;
    case PG_TASK:
        g_task = SendMessageW( g_pctl[PG_TASK][1], BM_GETCHECK, 0, 0 ) == BST_CHECKED ? TASK_RESTORE :
                 SendMessageW( g_pctl[PG_TASK][2], BM_GETCHECK, 0, 0 ) == BST_CHECKED ? TASK_RESET : TASK_INSTALL;
        g_install_fm = SendMessageW( g_opt_fm, BM_GETCHECK, 0, 0 ) == BST_CHECKED;
        show_page( PG_READY );
        break;
    case PG_READY:
        show_page( PG_INSTALL );
        PostMessageW( g_wnd, WM_RUN_TASK, 0, 0 );
        break;
    case PG_FINISH: DestroyWindow( g_wnd ); break;
    }
}

static void go_back( void )
{
    if (g_page == PG_INFO || g_page == PG_TASK || g_page == PG_READY) show_page( g_page - 1 );
}

static void ask_cancel( void )
{
    if (g_running) return;
    if (g_page == PG_FINISH ||
        MessageBoxW( g_wnd, L"Setup is not complete. If you exit now, nothing will be changed.\n\nExit Setup?",
                     L"Exit Setup", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2 ) == IDYES)
        DestroyWindow( g_wnd );
}

static void draw_logo( HDC dc, int x, int y, int s, COLORREF c )
{
    HBRUSH b = CreateSolidBrush( c );
    RECT r;
    int g = s / 14, q = (s - g) / 2;

    SetRect( &r, x, y, x + q, y + q ); FillRect( dc, &r, b );
    SetRect( &r, x + q + g, y, x + s, y + q ); FillRect( dc, &r, b );
    SetRect( &r, x, y + q + g, x + q, y + s ); FillRect( dc, &r, b );
    SetRect( &r, x + q + g, y + q + g, x + s, y + s ); FillRect( dc, &r, b );
    DeleteObject( b );
}

static void paint_wizard( HWND hwnd )
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint( hwnd, &ps );
    RECT cr, r;
    int top_h = WIN_H - BTN_BAR_H;
    HGDIOBJ old;

    GetClientRect( hwnd, &cr );
    SetRect( &r, 0, 0, cr.right, top_h );
    FillRect( dc, &r, g_white );

    /* button bar: face colour with an etched line on top */
    SetRect( &r, 0, top_h, cr.right, cr.bottom );
    FillRect( dc, &r, GetSysColorBrush( COLOR_BTNFACE ) );
    SetRect( &r, 0, top_h, cr.right, top_h + 1 );
    FillRect( dc, &r, GetSysColorBrush( COLOR_BTNSHADOW ) );
    SetRect( &r, 0, top_h + 1, cr.right, top_h + 2 );
    FillRect( dc, &r, GetSysColorBrush( COLOR_BTNHIGHLIGHT ) );

    SetBkMode( dc, TRANSPARENT );
    if (g_page == PG_WELCOME || g_page == PG_FINISH)
    {
        TRIVERTEX v[2] = { { 0, 0, 0x0000, 0x2800, 0x5800, 0 }, { BANNER_W, top_h, 0x0000, 0x7800, 0xD700, 0 } };
        GRADIENT_RECT gr = { 0, 1 };
        RECT t;

        GradientFill( dc, v, 2, &gr, 1, GRADIENT_FILL_RECT_V );
        draw_logo( dc, 36, 40, 96, RGB(255,255,255) );
        old = SelectObject( dc, g_font_big );
        SetTextColor( dc, RGB(255,255,255) );
        SetRect( &t, 14, 160, BANNER_W - 10, 260 );
        DrawTextW( dc, L"Custom\nexplorer", -1, &t, DT_LEFT | DT_WORDBREAK | DT_NOPREFIX );
        SelectObject( dc, g_font );
        SetTextColor( dc, RGB(205,225,245) );
        SetRect( &t, 14, 262, BANNER_W - 10, 330 );
        DrawTextW( dc, L"for Wine and Winlator\nFile Explorer, taskbar,\nStart panel, desktop", -1, &t, DT_LEFT | DT_NOPREFIX );
        SelectObject( dc, old );
    }
    else
    {
        static const WCHAR *const titles[] = { L"", L"Before you continue", L"What do you want to do?", L"Ready to continue",
                                                L"Please wait", L"" };
        static const WCHAR *const subs[] = { L"", L"Read this short summary of what Setup changes.", L"Choose the task and the options.",
                                              L"Setup has enough information to start.", L"Setup is working. This only takes a moment.", L"" };
        RECT t;

        SetRect( &r, 0, HEADER_H, cr.right, HEADER_H + 1 );
        FillRect( dc, &r, GetSysColorBrush( COLOR_BTNSHADOW ) );
        old = SelectObject( dc, g_font_bold );
        SetTextColor( dc, RGB(0,0,0) );
        SetRect( &t, 20, 12, cr.right - 90, 34 );
        DrawTextW( dc, titles[g_page], -1, &t, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX );
        SelectObject( dc, g_font );
        SetRect( &t, 38, 34, cr.right - 90, 58 );
        DrawTextW( dc, subs[g_page], -1, &t, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX );
        SelectObject( dc, old );
        draw_logo( dc, cr.right - 56, 12, 38, RGB(0,120,215) );
    }
    EndPaint( hwnd, &ps );
}

static const WCHAR info_text[] =
    L"What this setup does:\r\n\r\n"
    L"  \x2022  Replaces Wine's explorer.exe with the custom build: a Windows 10 style taskbar, Start panel, "
    L"desktop and a native File Explorer window (ribbon, navigation pane, details pane).\r\n"
    L"  \x2022  Keeps the original of every file once as explorer.exe.orig, so Restore can bring it back.\r\n"
    L"  \x2022  Optionally installs the Files app (winshellfm.exe) as a second file manager.\r\n"
    L"  \x2022  Only runs inside Wine. It refuses to touch a real Windows installation.\r\n\r\n"
    L"Close programs that use the desktop first. Restart the container afterwards so the new explorer is loaded.";

static void build_wizard( HWND hwnd )
{
    int cw = WIN_W, y0 = HEADER_H + 14, cx = BANNER_W + 22;
    WCHAR det[400];

    g_wnd = hwnd;
    g_white = CreateSolidBrush( RGB(255,255,255) );
    g_font = CreateFontW( -12, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI" );
    g_font_bold = CreateFontW( -13, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI" );
    g_font_title = CreateFontW( -20, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI" );
    g_font_big = CreateFontW( -26, 0, 0, 0, FW_LIGHT, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI" );

    /* welcome */
    { HWND h = add_ctl( PG_WELCOME, L"STATIC", L"Welcome to the Custom Explorer Setup Wizard", SS_LEFT, cx, 40, cw - cx - 20, 60, 0 );
      SendMessageW( h, WM_SETFONT, (WPARAM)g_font_title, TRUE ); }
    add_ctl( PG_WELCOME, L"STATIC",
             L"This wizard installs the custom explorer for Wine and Winlator: Windows 10 style taskbar, Start panel and desktop, "
             L"and a native File Explorer with ribbon, navigation pane and details pane.\r\n\r\n"
             L"It is recommended that you close other programs before you continue.\r\n\r\nClick Next to continue.",
             SS_LEFT, cx, 112, cw - cx - 24, 150, 0 );
    detect_text( det );
    g_welcome_info = add_ctl( PG_WELCOME, L"STATIC", det, SS_LEFT, cx, 290, cw - cx - 24, 50, 0 );

    /* information */
    g_info_text = add_ctl( PG_INFO, L"EDIT", info_text, WS_VSCROLL | WS_BORDER | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
                           24, y0, cw - 48, 224, 0 );
    g_accept = add_ctl( PG_INFO, L"BUTTON", L"I have read this and want to continue", BS_AUTOCHECKBOX | WS_TABSTOP, 24, y0 + 238, cw - 48, 22, ID_ACCEPT );

    /* task */
    add_ctl( PG_TASK, L"BUTTON", L"Install or update the custom explorer (recommended)", BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP, 30, y0 + 6, cw - 60, 22, ID_TASK1 );
    add_ctl( PG_TASK, L"BUTTON", L"Restore the original explorer.exe", BS_AUTORADIOBUTTON, 30, y0 + 40, cw - 60, 22, ID_TASK2 );
    add_ctl( PG_TASK, L"BUTTON", L"Reset the saved taskbar / Start panel settings only", BS_AUTORADIOBUTTON, 30, y0 + 74, cw - 60, 22, ID_TASK3 );
    g_opt_fm = add_ctl( PG_TASK, L"BUTTON", L"Also install the Files app (winshellfm.exe) as an alternative file manager",
                        BS_AUTOCHECKBOX | WS_TABSTOP, 30, y0 + 130, cw - 60, 22, ID_OPT_FM );
    add_ctl( PG_TASK, L"STATIC", L"The native File Explorer is always part of the custom explorer. The Files app can be chosen "
                                 L"later in Settings > Start.", SS_LEFT, 52, y0 + 156, cw - 84, 40, 0 );
    SendMessageW( g_pctl[PG_TASK][0], BM_SETCHECK, BST_CHECKED, 0 );
    SendMessageW( g_opt_fm, BM_SETCHECK, BST_CHECKED, 0 );

    /* ready */
    g_ready_text = add_ctl( PG_READY, L"STATIC", L"", SS_LEFT, 30, y0 + 6, cw - 60, 250, 0 );

    /* installing */
    g_status = add_ctl( PG_INSTALL, L"STATIC", L"", SS_LEFT, 24, y0, cw - 48, 20, 0 );
    g_progress = add_ctl( PG_INSTALL, PROGRESS_CLASSW, L"", PBS_SMOOTH, 24, y0 + 26, cw - 48, 18, ID_PROGRESS );
    SendMessageW( g_progress, PBM_SETRANGE, 0, MAKELPARAM( 0, 100 ) );
    g_log = add_ctl( PG_INSTALL, L"EDIT", L"", WS_VSCROLL | WS_BORDER | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
                     24, y0 + 56, cw - 48, 200, 0 );

    /* finish */
    g_finish_title = add_ctl( PG_FINISH, L"STATIC", L"", SS_LEFT, cx, 40, cw - cx - 20, 70, 0 );
    SendMessageW( g_finish_title, WM_SETFONT, (WPARAM)g_font_title, TRUE );
    g_finish_text = add_ctl( PG_FINISH, L"STATIC", L"", SS_LEFT, cx, 124, cw - cx - 24, 200, 0 );

    /* buttons */
    g_bBack = add_ctl( -1, L"BUTTON", L"< Back", BS_PUSHBUTTON | WS_TABSTOP | WS_VISIBLE, cw - 3 * 92 - 30, WIN_H - 38, 86, 26, ID_BACK );
    g_bNext = add_ctl( -1, L"BUTTON", L"Next >", BS_DEFPUSHBUTTON | WS_TABSTOP | WS_VISIBLE, cw - 2 * 92 - 22, WIN_H - 38, 86, 26, ID_NEXT );
    g_bCancel = add_ctl( -1, L"BUTTON", L"Cancel", BS_PUSHBUTTON | WS_TABSTOP | WS_VISIBLE, cw - 92 - 14, WIN_H - 38, 86, 26, ID_CANCEL );
    show_page( PG_WELCOME );
}

static LRESULT CALLBACK setup_proc( HWND hwnd, UINT msg, WPARAM wp, LPARAM lp )
{
    switch (msg)
    {
    case WM_CREATE:
        build_wizard( hwnd );
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: paint_wizard( hwnd ); return 0;
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
        SetBkMode( (HDC)wp, TRANSPARENT );
        SetBkColor( (HDC)wp, RGB(255,255,255) );
        return (LRESULT)g_white;
    case WM_CTLCOLOREDIT:
        SetBkColor( (HDC)wp, RGB(255,255,255) );
        return (LRESULT)g_white;
    case WM_COMMAND:
        switch (LOWORD( wp ))
        {
        case ID_NEXT: go_next(); break;
        case ID_BACK: go_back(); break;
        case ID_CANCEL: ask_cancel(); break;
        case ID_ACCEPT: set_buttons(); break;
        case IDCANCEL: ask_cancel(); break;
        }
        return 0;
    case WM_RUN_TASK:
        run_task();
        return 0;
    case WM_CLOSE:
        if (g_running) return 0;
        ask_cancel();
        return 0;
    case WM_DESTROY:
        PostQuitMessage( 0 );
        return 0;
    }
    return DefWindowProcW( hwnd, msg, wp, lp );
}

static void init_logfile(void)
{
    WCHAR *slash;

    if (!GetModuleFileNameW( NULL, g_logfile, MAX_PATH )) { g_logfile[0] = 0; return; }
    if ((slash = wcsrchr( g_logfile, '\\' ))) lstrcpyW( slash + 1, L"setup_explorer.log" );
    else g_logfile[0] = 0;
}

int WINAPI wWinMain( HINSTANCE inst, HINSTANCE prev, LPWSTR cmdline, int show )
{
    WNDCLASSEXW wc;
    HWND wnd;
    MSG msg;
    WCHAR low[256];
    RECT rc = { 0, 0, WIN_W, WIN_H };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES };

    disable_fs_redirection();
    init_logfile();

    lstrcpynW( low, cmdline ? cmdline : L"", ARRAYSIZE(low) );
    CharLowerBuffW( low, lstrlenW( low ) );
    if (wcsstr( low, L"/nofm" )) g_install_fm = FALSE;
    if (wcsstr( low, L"/install" ) || wcsstr( low, L"/restore" ) || wcsstr( low, L"/reset" ))
    {
        g_silent = TRUE;
        if (wcsstr( low, L"/install" )) return do_install() ? 1 : 0;
        if (wcsstr( low, L"/restore" )) return do_restore() ? 1 : 0;
        return do_reset();
    }

    InitCommonControlsEx( &icc );
    memset( &wc, 0, sizeof(wc) );
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = setup_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW( NULL, (LPCWSTR)IDC_ARROW );
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"WineExplorerSetup";
    if (!RegisterClassExW( &wc )) return 1;

    AdjustWindowRect( &rc, style, FALSE );
    wnd = CreateWindowExW( WS_EX_DLGMODALFRAME, wc.lpszClassName, L"Custom Explorer Setup", style,
                           (GetSystemMetrics( SM_CXSCREEN ) - (rc.right - rc.left)) / 2 > 0 ? (GetSystemMetrics( SM_CXSCREEN ) - (rc.right - rc.left)) / 2 : CW_USEDEFAULT,
                           (GetSystemMetrics( SM_CYSCREEN ) - (rc.bottom - rc.top)) / 2 > 0 ? (GetSystemMetrics( SM_CYSCREEN ) - (rc.bottom - rc.top)) / 2 : CW_USEDEFAULT,
                           rc.right - rc.left, rc.bottom - rc.top, NULL, NULL, inst, NULL );
    if (!wnd) return 1;
    ShowWindow( wnd, show ? show : SW_SHOWNORMAL );
    UpdateWindow( wnd );

    while (GetMessageW( &msg, NULL, 0, 0 ))
    {
        if (!IsDialogMessageW( wnd, &msg ))
        {
            TranslateMessage( &msg );
            DispatchMessageW( &msg );
        }
    }
    return (int)msg.wParam;
}
