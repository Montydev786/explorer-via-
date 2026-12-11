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
/* window                                                               */
/* ------------------------------------------------------------------ */

static void set_fonts( HWND parent )
{
    HWND child;
    HFONT font = (HFONT)GetStockObject( DEFAULT_GUI_FONT );

    for (child = GetWindow( parent, GW_CHILD ); child; child = GetWindow( child, GW_HWNDNEXT ))
        SendMessageW( child, WM_SETFONT, (WPARAM)font, TRUE );
}

static void show_summary(void)
{
    WCHAR ver[64], text[400];
    DWORD s32 = 0, s64 = 0, f32 = 0, f64 = 0;

    get_resource( IDR_EXPLORER32, &s32 );
    get_resource( IDR_EXPLORER64, &s64 );
    get_resource( IDR_FM32, &f32 );
    get_resource( IDR_FM64, &f64 );
    if (running_on_wine( ver, ARRAYSIZE(ver) ))
        wsprintfW( text, L"Wine %s detected.  Explorer: 32-bit %lu KB, 64-bit %lu KB.  Files: 32-bit %lu KB, 64-bit %lu KB.\r\n"
                         L"Originals are saved as explorer.exe.orig and can be restored at any time.",
                   ver, s32 / 1024, s64 / 1024, f32 / 1024, f64 / 1024 );
    else
        lstrcpyW( text, L"Wine was NOT detected - setup will refuse to change anything." );
    SetDlgItemTextW( g_wnd, ID_INFO, text );
}

static void run_action( int id )
{
    if (id == ID_INSTALL)
    {
        collect_targets();
        {
            WCHAR msg[300];

            wsprintfW( msg, L"This replaces explorer.exe in %d place(s).\n"
                            L"Each original is backed up as explorer.exe.orig first.\n\nContinue?", g_ntargets );
            if (MessageBoxW( g_wnd, msg, L"Install custom explorer", MB_YESNO | MB_ICONQUESTION ) != IDYES) return;
        }
        if (do_install() == 0)
            MessageBoxW( g_wnd, L"Installed. Restart the Winlator container to load the new explorer.",
                         L"Install custom explorer", MB_OK | MB_ICONINFORMATION );
    }
    else if (id == ID_RESTORE)
    {
        if (MessageBoxW( g_wnd, L"Put the original explorer.exe files back?", L"Restore",
                         MB_YESNO | MB_ICONQUESTION ) != IDYES) return;
        do_restore();
    }
    else if (id == ID_RESET)
    {
        if (MessageBoxW( g_wnd, L"Delete all saved taskbar / Start panel settings and pins?", L"Reset settings",
                         MB_YESNO | MB_ICONQUESTION ) != IDYES) return;
        do_reset();
    }
}

static LRESULT CALLBACK setup_proc( HWND hwnd, UINT msg, WPARAM wp, LPARAM lp )
{
    switch (msg)
    {
    case WM_CREATE:
        g_wnd = hwnd;
        CreateWindowExW( 0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT, 12, 10, 516, 44, hwnd,
                         (HMENU)ID_INFO, NULL, NULL );
        CreateWindowExW( 0, L"BUTTON", L"Install custom explorer", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                         12, 62, 160, 32, hwnd, (HMENU)ID_INSTALL, NULL, NULL );
        CreateWindowExW( 0, L"BUTTON", L"Restore original", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                         180, 62, 120, 32, hwnd, (HMENU)ID_RESTORE, NULL, NULL );
        CreateWindowExW( 0, L"BUTTON", L"Reset settings", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                         308, 62, 110, 32, hwnd, (HMENU)ID_RESET, NULL, NULL );
        CreateWindowExW( 0, L"BUTTON", L"Close", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                         426, 62, 102, 32, hwnd, (HMENU)ID_CLOSE, NULL, NULL );
        g_log = CreateWindowExW( WS_EX_CLIENTEDGE, L"EDIT", L"",
                                 WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
                                 12, 104, 516, 270, hwnd, (HMENU)ID_LOG, NULL, NULL );
        set_fonts( hwnd );
        show_summary();
        return 0;
    case WM_COMMAND:
        switch (LOWORD( wp ))
        {
        case ID_INSTALL: case ID_RESTORE: case ID_RESET: run_action( LOWORD( wp ) ); break;
        case ID_CLOSE: DestroyWindow( hwnd ); break;
        }
        return 0;
    case WM_CLOSE:
        DestroyWindow( hwnd );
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
    RECT rc = { 0, 0, 540, 386 };

    disable_fs_redirection();
    init_logfile();

    lstrcpynW( low, cmdline ? cmdline : L"", ARRAYSIZE(low) );
    CharLowerBuffW( low, lstrlenW( low ) );
    if (wcsstr( low, L"/install" ) || wcsstr( low, L"/restore" ) || wcsstr( low, L"/reset" ))
    {
        g_silent = TRUE;
        if (wcsstr( low, L"/install" )) return do_install() ? 1 : 0;
        if (wcsstr( low, L"/restore" )) return do_restore() ? 1 : 0;
        return do_reset();
    }

    memset( &wc, 0, sizeof(wc) );
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = setup_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW( NULL, (LPCWSTR)IDC_ARROW );
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"WineExplorerSetup";
    if (!RegisterClassExW( &wc )) return 1;

    AdjustWindowRect( &rc, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE );
    wnd = CreateWindowExW( 0, wc.lpszClassName, L"Custom explorer.exe setup",
                           WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                           CW_USEDEFAULT, CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top,
                           NULL, NULL, inst, NULL );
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
