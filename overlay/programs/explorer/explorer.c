/*
 * explorer.exe
 *
 * Copyright 2004 CodeWeavers, Mike Hearn
 * Copyright 2005,2006 CodeWeavers, Aric Stewart
 * Copyright 2011 Jay Yang
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#define COBJMACROS

#include "wine/debug.h"
#include "explorer_private.h"
#include "resource.h"

#include <initguid.h>
#include <windows.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <commoncontrols.h>
#include <commctrl.h>

WINE_DEFAULT_DEBUG_CHANNEL(explorer);

#define EXPLORER_INFO_INDEX 0

#define NAV_TOOLBAR_HEIGHT 34
#define PATHBOX_HEIGHT 24
static int nav_toolbar_height;
static int pathbox_height;

#define DEFAULT_WIDTH 900
#define DEFAULT_HEIGHT 560
static int default_width;
static int default_height;


HINSTANCE explorer_hInstance;

typedef struct parametersTAG {
    BOOL    explorer_mode;
    WCHAR   root[MAX_PATH];
    WCHAR   selection[MAX_PATH];
} parameters_struct;

typedef struct
{
    IExplorerBrowser *browser;
    HWND main_window,path_box;
    INT rebar_height;
    LPITEMIDLIST pidl;
    IImageList *icon_list;
    DWORD advise_cookie;

    IShellWindows *sw;
    LONG sw_cookie;

    /* Windows 10 style additions (all optional: NULL / 0 when creation failed) */
    HWND status;
    int status_height;
    WCHAR last_status[96];
} explorer_info;

enum
{
    BACK_BUTTON,FORWARD_BUTTON,UP_BUTTON,
    REFRESH_BUTTON,NEWFOLDER_BUTTON,VIEWS_BUTTON,
    /* keyboard accelerators (never 0, so they can't be confused with a button) */
    ACCEL_BACK = 200,ACCEL_FORWARD,ACCEL_UP,ACCEL_REFRESH,ACCEL_NEWFOLDER,
    VIEW_MENU_BASE = 300
};

#define STATUS_TIMER_ID 1
#define STATUS_TIMER_MS 350

static void variant_from_pidl(VARIANT *var, const ITEMIDLIST *pidl)
{
    V_VT(var) = VT_ARRAY | VT_UI1;
    V_ARRAY(var) = SafeArrayCreateVector(VT_UI1, 0, ILGetSize(pidl));
    memcpy(V_ARRAY(var)->pvData, pidl, ILGetSize(pidl));
}

typedef struct
{
    IExplorerBrowserEvents IExplorerBrowserEvents_iface;
    explorer_info* info;
    LONG ref;
} IExplorerBrowserEventsImpl;

static IExplorerBrowserEventsImpl *impl_from_IExplorerBrowserEvents(IExplorerBrowserEvents *iface)
{
    return CONTAINING_RECORD(iface, IExplorerBrowserEventsImpl, IExplorerBrowserEvents_iface);
}

static HRESULT WINAPI IExplorerBrowserEventsImpl_fnQueryInterface(IExplorerBrowserEvents *iface, REFIID riid, void **ppvObject)
{
    return E_NOINTERFACE;
}

static ULONG WINAPI IExplorerBrowserEventsImpl_fnAddRef(IExplorerBrowserEvents *iface)
{
    IExplorerBrowserEventsImpl *This = impl_from_IExplorerBrowserEvents(iface);
    return InterlockedIncrement(&This->ref);
}

static ULONG WINAPI IExplorerBrowserEventsImpl_fnRelease(IExplorerBrowserEvents *iface)
{
    IExplorerBrowserEventsImpl *This = impl_from_IExplorerBrowserEvents(iface);
    ULONG ref = InterlockedDecrement(&This->ref);
    if(!ref) free(This);
    return ref;
}

static BOOL create_combobox_item(IShellFolder *folder, LPCITEMIDLIST child_pidl, IImageList *icon_list, COMBOBOXEXITEMW *item)
{
    STRRET strret;
    HRESULT hres;
    PIDLIST_ABSOLUTE parent_pidl, pidl;
    SHFILEINFOW info;
    IImageList *list;

    strret.uType=STRRET_WSTR;
    hres = IShellFolder_GetDisplayNameOf( folder, child_pidl, SHGDN_FORADDRESSBAR, &strret );
    if(SUCCEEDED(hres))
        hres = StrRetToStrW(&strret, child_pidl, &item->pszText);
    if(FAILED(hres))
    {
        WARN( "Could not get name for pidl\n" );
        return FALSE;
    }

    item->mask &= ~CBEIF_IMAGE;
    hres = SHGetIDListFromObject( (IUnknown *)folder, &parent_pidl );
    if (FAILED(hres)) return FALSE;

    pidl = ILCombine( parent_pidl, child_pidl );
    if (pidl)
    {
        list = (IImageList *)SHGetFileInfoW( (WCHAR *)pidl, 0, &info, sizeof(info),
                                             SHGFI_PIDL | SHGFI_SMALLICON | SHGFI_SYSICONINDEX );
        if (list)
        {
            IImageList_Release( list );
            item->iImage = info.iIcon;
            item->mask |= CBEIF_IMAGE;
        }
        ILFree( pidl );
    }
    ILFree( parent_pidl );

    return TRUE;
}

static void update_path_box(explorer_info *info)
{
    COMBOBOXEXITEMW item;
    COMBOBOXEXITEMW main_item;
    IShellFolder *desktop;
    IPersistFolder2 *persist;
    LPITEMIDLIST desktop_pidl;
    IEnumIDList *ids;

    SendMessageW(info->path_box,CB_RESETCONTENT,0,0);
    SHGetDesktopFolder(&desktop);
    IShellFolder_QueryInterface(desktop,&IID_IPersistFolder2,(void**)&persist);
    IPersistFolder2_GetCurFolder(persist,&desktop_pidl);
    IPersistFolder2_Release(persist);
    persist = NULL;
    /*Add Desktop*/
    item.iItem = -1;
    item.mask = CBEIF_TEXT | CBEIF_INDENT | CBEIF_LPARAM;
    item.iIndent = 0;
    create_combobox_item(desktop,desktop_pidl,info->icon_list,&item);
    item.lParam = (LPARAM)desktop_pidl;
    SendMessageW(info->path_box,CBEM_INSERTITEMW,0,(LPARAM)&item);
    if(ILIsEqual(info->pidl,desktop_pidl))
        main_item = item;
    else
        CoTaskMemFree(item.pszText);
    /*Add all direct subfolders of Desktop*/
    if(SUCCEEDED(IShellFolder_EnumObjects(desktop,NULL,SHCONTF_FOLDERS,&ids))
       && ids!=NULL)
    {
        LPITEMIDLIST curr_pidl=NULL;
        HRESULT hres;

        item.iIndent = 1;
        while(1)
        {
            ILFree(curr_pidl);
            curr_pidl=NULL;
            hres = IEnumIDList_Next(ids,1,&curr_pidl,NULL);
            if(FAILED(hres) || hres == S_FALSE)
                break;
            if (!create_combobox_item( desktop, curr_pidl, info->icon_list, &item ))
                WARN( "Could not create a combobox item\n" );
            else
            {
                LPITEMIDLIST full_pidl = ILCombine(desktop_pidl,curr_pidl);
                item.lParam = (LPARAM)full_pidl;
                SendMessageW(info->path_box,CBEM_INSERTITEMW,0,(LPARAM)&item);
                if(ILIsEqual(full_pidl,info->pidl))
                    main_item = item;
                else if(ILIsParent(full_pidl,info->pidl,FALSE))
                {
                    /*add all parents of the pidl passed in*/
                    LPITEMIDLIST next_pidl = ILFindChild(full_pidl,info->pidl);
                    IShellFolder *curr_folder = NULL, *temp;
                    hres = IShellFolder_BindToObject(desktop,curr_pidl,NULL,
                                                     &IID_IShellFolder,
                                                     (void**)&curr_folder);
                    if (FAILED(hres)) WARN( "Could not get an IShellFolder\n" );
                    while(!ILIsEmpty(next_pidl))
                    {
                        LPITEMIDLIST first = ILCloneFirst(next_pidl);
                        CoTaskMemFree(item.pszText);
                        if(!create_combobox_item(curr_folder,first,
                                                 info->icon_list,&item))
                        {
                            WARN( "Could not create a combobox item\n" );
                            break;
                        }
                        ++item.iIndent;
                        full_pidl = ILCombine(full_pidl,first);
                        item.lParam = (LPARAM)full_pidl;
                        SendMessageW(info->path_box,CBEM_INSERTITEMW,0,(LPARAM)&item);
                        temp=NULL;
                        hres = IShellFolder_BindToObject(curr_folder,first,NULL,
                                                         &IID_IShellFolder,
                                                         (void**)&temp);
                        if(FAILED(hres))
                        {
                            WARN( "Could not get an IShellFolder\n" );
                            break;
                        }
                        IShellFolder_Release(curr_folder);
                        curr_folder = temp;

                        ILFree(first);
                        next_pidl = ILGetNext(next_pidl);
                    }
                    memcpy(&main_item,&item,sizeof(item));
                    if(curr_folder)
                        IShellFolder_Release(curr_folder);
                    item.iIndent = 1;
                }
                else
                    CoTaskMemFree(item.pszText);
            }
        }
        ILFree(curr_pidl);
        IEnumIDList_Release(ids);
    }
    else WARN( "Could not enumerate the desktop\n" );
    SendMessageW(info->path_box,CBEM_SETITEMW,0,(LPARAM)&main_item);
    CoTaskMemFree(main_item.pszText);
}

static HRESULT WINAPI IExplorerBrowserEventsImpl_fnOnNavigationComplete(IExplorerBrowserEvents *iface, PCIDLIST_ABSOLUTE pidl)
{
    IExplorerBrowserEventsImpl *This = impl_from_IExplorerBrowserEvents(iface);
    IShellFolder *parent;
    PCUITEMID_CHILD child_pidl;
    HRESULT hres;
    STRRET strret;
    WCHAR *name;

    if (This->info->sw)
    {
        VARIANT var;

        variant_from_pidl(&var, pidl);
        IShellWindows_OnNavigate(This->info->sw, This->info->sw_cookie, &var);
        VariantClear(&var);
    }

    ILFree(This->info->pidl);
    This->info->pidl = ILClone(pidl);
    update_path_box(This->info);

    hres = SHBindToParent(pidl, &IID_IShellFolder, (void **)&parent, &child_pidl);
    if (SUCCEEDED(hres))
    {
        hres = IShellFolder_GetDisplayNameOf(parent, child_pidl, SHGDN_FORADDRESSBAR, &strret);
        if (SUCCEEDED(hres))
            hres = StrRetToStrW(&strret, child_pidl, &name);
        if (SUCCEEDED(hres))
        {
            SetWindowTextW(This->info->main_window, name);
            CoTaskMemFree(name);
        }

        IShellFolder_Release(parent);
    }

    return hres;
}

static HRESULT WINAPI IExplorerBrowserEventsImpl_fnOnNavigationFailed(IExplorerBrowserEvents *iface, PCIDLIST_ABSOLUTE pidl)
{
    return S_OK;
}

static HRESULT WINAPI IExplorerBrowserEventsImpl_fnOnNavigationPending(IExplorerBrowserEvents *iface, PCIDLIST_ABSOLUTE pidl)
{
    return S_OK;
}

static HRESULT WINAPI IExplorerBrowserEventsImpl_fnOnViewCreated(IExplorerBrowserEvents *iface, IShellView *psv)
{
    return S_OK;
}

static IExplorerBrowserEventsVtbl vt_IExplorerBrowserEvents =
{
    IExplorerBrowserEventsImpl_fnQueryInterface,
    IExplorerBrowserEventsImpl_fnAddRef,
    IExplorerBrowserEventsImpl_fnRelease,
    IExplorerBrowserEventsImpl_fnOnNavigationPending,
    IExplorerBrowserEventsImpl_fnOnViewCreated,
    IExplorerBrowserEventsImpl_fnOnNavigationComplete,
    IExplorerBrowserEventsImpl_fnOnNavigationFailed
};

static IExplorerBrowserEvents *make_explorer_events(explorer_info *info)
{
    IExplorerBrowserEventsImpl *ret = malloc( sizeof(IExplorerBrowserEventsImpl) );
    ret->IExplorerBrowserEvents_iface.lpVtbl = &vt_IExplorerBrowserEvents;
    ret->info = info;
    ret->ref = 1;
    SHGetImageList(SHIL_SMALL,&IID_IImageList,(void**)&(ret->info->icon_list));
    SendMessageW(info->path_box,CBEM_SETIMAGELIST,0,(LPARAM)ret->info->icon_list);
    return &ret->IExplorerBrowserEvents_iface;
}

static IShellFolder *get_starting_shell_folder(WCHAR *path)
{
    IShellFolder* desktop,*folder;
    LPITEMIDLIST root_pidl;
    HRESULT hres;

    SHGetDesktopFolder(&desktop);

    if (!path)
        return desktop;

    hres = IShellFolder_ParseDisplayName(desktop, NULL, NULL, path, NULL, &root_pidl, NULL);
    if(FAILED(hres))
    {
        return desktop;
    }
    hres = IShellFolder_BindToObject(desktop,root_pidl,NULL,
                                     &IID_IShellFolder,
                                     (void**)&folder);
    ILFree(root_pidl);
    if(FAILED(hres))
    {
        return desktop;
    }
    IShellFolder_Release(desktop);
    return folder;
}

/* ---- helpers for the Windows 10 style command row / status bar ---- */

static IShellView *get_current_view(explorer_info *info)
{
    IShellView *sv = NULL;

    if (FAILED(IExplorerBrowser_GetCurrentView(info->browser, &IID_IShellView, (void **)&sv))) return NULL;
    return sv;
}

static HWND find_listview(explorer_info *info)
{
    IShellView *sv = get_current_view(info);
    HWND view = NULL, list = NULL;

    if (!sv) return NULL;
    if (SUCCEEDED(IShellView_GetWindow(sv, &view)) && view)
        list = FindWindowExW(view, NULL, L"SysListView32", NULL);
    IShellView_Release(sv);
    return list;
}

static void update_status(explorer_info *info)
{
    WCHAR text[96];
    HWND list;
    int total, sel;

    if (!info->status) return;
    text[0] = 0;
    if ((list = find_listview(info)))
    {
        total = (int)SendMessageW(list, LVM_GETITEMCOUNT, 0, 0);
        sel = (int)SendMessageW(list, LVM_GETSELECTEDCOUNT, 0, 0);
        if (sel > 0)
            wsprintfW(text, L"%d item%s     %d item%s selected", total, total == 1 ? L"" : L"s",
                      sel, sel == 1 ? L"" : L"s");
        else
            wsprintfW(text, L"%d item%s", total, total == 1 ? L"" : L"s");
    }
    if (lstrcmpW(text, info->last_status))
    {
        lstrcpyW(info->last_status, text);
        SendMessageW(info->status, SB_SETTEXTW, 0, (LPARAM)text);
    }
}

static void refresh_view(explorer_info *info)
{
    IShellView *sv = get_current_view(info);

    if (!sv) return;
    IShellView_Refresh(sv);
    IShellView_Release(sv);
}

static void set_view_mode(explorer_info *info, UINT mode)
{
    IShellView *sv = get_current_view(info);
    IFolderView *fv = NULL;

    if (!sv) return;
    if (SUCCEEDED(IShellView_QueryInterface(sv, &IID_IFolderView, (void **)&fv)) && fv)
    {
        IFolderView_SetCurrentViewMode(fv, mode);
        IFolderView_Release(fv);
    }
    IShellView_Release(sv);
}

static void new_folder(explorer_info *info)
{
    WCHAR dir[MAX_PATH], path[MAX_PATH];
    ITEMIDLIST *pidl;
    IShellView *sv;
    int n;

    /* only real file-system folders can hold a new folder */
    if (!info->pidl || !SHGetPathFromIDListW(info->pidl, dir)) return;

    for (n = 1; n < 100; n++)
    {
        if (n == 1) wsprintfW(path, L"%s\\New folder", dir);
        else wsprintfW(path, L"%s\\New folder (%d)", dir, n);
        if (CreateDirectoryW(path, NULL)) break;
        if (GetLastError() != ERROR_ALREADY_EXISTS) return;
    }
    if (n >= 100) return;

    refresh_view(info);
    if ((pidl = ILCreateFromPathW(path)))
    {
        if ((sv = get_current_view(info)))
        {
            IShellView_SelectItem(sv, ILFindLastID(pidl), SVSI_EDIT | SVSI_SELECT | SVSI_ENSUREVISIBLE |
                                  SVSI_FOCUSED | SVSI_DESELECTOTHERS);
            IShellView_Release(sv);
        }
        ILFree(pidl);
    }
}

static void show_view_menu(explorer_info *info, int x, int y)
{
    HMENU menu = CreatePopupMenu();
    int cmd;

    AppendMenuW(menu, MF_STRING, VIEW_MENU_BASE + FVM_ICON,      L"Large icons");
    AppendMenuW(menu, MF_STRING, VIEW_MENU_BASE + FVM_SMALLICON, L"Small icons");
    AppendMenuW(menu, MF_STRING, VIEW_MENU_BASE + FVM_LIST,      L"List");
    AppendMenuW(menu, MF_STRING, VIEW_MENU_BASE + FVM_DETAILS,   L"Details");
    cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, x, y, 0, info->main_window, NULL);
    DestroyMenu(menu);
    if (cmd > VIEW_MENU_BASE) set_view_mode(info, cmd - VIEW_MENU_BASE);
}

static void set_window_icons(HWND hwnd)
{
    SHFILEINFOW sfi;

    memset(&sfi, 0, sizeof(sfi));
    if (SHGetFileInfoW(L"folder", FILE_ATTRIBUTE_DIRECTORY, &sfi, sizeof(sfi),
                       SHGFI_ICON | SHGFI_SMALLICON | SHGFI_USEFILEATTRIBUTES))
        SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)sfi.hIcon);
    memset(&sfi, 0, sizeof(sfi));
    if (SHGetFileInfoW(L"folder", FILE_ATTRIBUTE_DIRECTORY, &sfi, sizeof(sfi),
                       SHGFI_ICON | SHGFI_LARGEICON | SHGFI_USEFILEATTRIBUTES))
        SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)sfi.hIcon);
}

static void make_explorer_window(parameters_struct *params)
{
    RECT rect;
    HWND rebar,nav_toolbar;
    FOLDERSETTINGS fs;
    IExplorerBrowserEvents *events;
    explorer_info *info;
    HRESULT hres;
    WCHAR explorer_title[100];
    WCHAR pathbox_label[50];
    TBADDBITMAP bitmap_info;
    TBBUTTON nav_buttons[8];
    HACCEL accel;
    HWND accel_target;
    HFONT ui_font;
    ACCEL accel_keys[5];
    int hist_offset,view_offset;
    REBARBANDINFOW band_info;
    VARIANT var, empty_var;
    IShellFolder *folder;
    IDispatch *dispatch;
    WCHAR *path = NULL;
    IShellWindows *sw;
    ITEMIDLIST *pidl;
    UINT dpix, dpiy;
    DWORD size;
    LONG hwnd;
    HDC hdc;
    MSG msg;

    CoCreateInstance(&CLSID_ShellWindows, NULL, CLSCTX_LOCAL_SERVER,
            &IID_IShellWindows, (void **)&sw);

    if (params->root[0])
    {
        size = GetFullPathNameW(params->root, 0, NULL, NULL);
        path = malloc( size * sizeof(WCHAR) );
        GetFullPathNameW(params->root, size, path, NULL);
    }

    if (sw && path)
    {
        if (!(pidl = ILCreateFromPathW(path)))
        {
            ERR("Failed to create PIDL for %s.\n", debugstr_w(path));
            IShellWindows_Release(sw);
            free(path);
            return;
        }

        variant_from_pidl(&var, pidl);
        V_VT(&empty_var) = VT_EMPTY;
        hres = IShellWindows_FindWindowSW(sw, &var, &empty_var, SWC_EXPLORER, &hwnd, 0, &dispatch);
        VariantClear(&var);
        ILFree(pidl);
        if (hres == S_OK)
        {
            TRACE("Found window %#lx already browsing path %s.\n", hwnd, debugstr_w(path));
            SetForegroundWindow((HWND)(LONG_PTR)hwnd);
            IShellWindows_Release(sw);
            free(path);
            return;
        }
    }

    memset(nav_buttons,0,sizeof(nav_buttons));

    LoadStringW(explorer_hInstance,IDS_EXPLORER_TITLE,explorer_title, ARRAY_SIZE( explorer_title ));
    LoadStringW(explorer_hInstance,IDS_PATHBOX_LABEL,pathbox_label, ARRAY_SIZE( pathbox_label ));

    hdc = GetDC(0);
    dpix = GetDeviceCaps(hdc, LOGPIXELSX);
    dpiy = GetDeviceCaps(hdc, LOGPIXELSY);
    ReleaseDC(0, hdc);
    nav_toolbar_height = MulDiv(NAV_TOOLBAR_HEIGHT, dpiy, USER_DEFAULT_SCREEN_DPI);
    pathbox_height = MulDiv(PATHBOX_HEIGHT, dpiy, USER_DEFAULT_SCREEN_DPI);
    default_width = MulDiv(DEFAULT_WIDTH, dpix, USER_DEFAULT_SCREEN_DPI);
    default_height = MulDiv(DEFAULT_HEIGHT, dpiy, USER_DEFAULT_SCREEN_DPI);
    if (default_width > GetSystemMetrics(SM_CXSCREEN) * 9 / 10) default_width = GetSystemMetrics(SM_CXSCREEN) * 9 / 10;
    if (default_height > GetSystemMetrics(SM_CYSCREEN) * 85 / 100) default_height = GetSystemMetrics(SM_CYSCREEN) * 85 / 100;
    ui_font = ui_create_font(MulDiv(13, dpiy, USER_DEFAULT_SCREEN_DPI), FW_NORMAL);

    info = calloc( 1, sizeof(explorer_info) );
    if(!info)
    {
        ERR( "Could not allocate an explorer_info struct\n" );
        IShellWindows_Release(sw);
        free(path);
        return;
    }
    hres = CoCreateInstance(&CLSID_ExplorerBrowser,NULL,CLSCTX_INPROC_SERVER,
                            &IID_IExplorerBrowser,(LPVOID*)&info->browser);
    if(FAILED(hres))
    {
        ERR( "Could not obtain an instance of IExplorerBrowser\n" );
        free(info);
        IShellWindows_Release(sw);
        free(path);
        return;
    }
    info->rebar_height=0;
    info->main_window
        = CreateWindowW(L"ExplorerWClass",explorer_title,WS_OVERLAPPEDWINDOW,
                        CW_USEDEFAULT,CW_USEDEFAULT,default_width,
                        default_height,NULL,NULL,explorer_hInstance,NULL);

    if (sw)
    {
        IShellWindows_Register(sw, NULL, (LONG_PTR)info->main_window, SWC_EXPLORER, &info->sw_cookie);
        info->sw = sw;
    }

    fs.ViewMode = FVM_DETAILS;
    fs.fFlags = FWF_AUTOARRANGE;

    SetRect(&rect, 0, 0, default_width, default_height);
    IExplorerBrowser_Initialize(info->browser,info->main_window,&rect,&fs);
    IExplorerBrowser_SetOptions(info->browser,EBO_SHOWFRAMES);
    SetWindowLongPtrW(info->main_window,EXPLORER_INFO_INDEX,(LONG_PTR)info);

    /*setup navbar*/
    rebar = CreateWindowExW(WS_EX_TOOLWINDOW,REBARCLASSNAMEW,NULL,
                            WS_CHILD|WS_VISIBLE|RBS_VARHEIGHT|CCS_TOP|CCS_NODIVIDER,
                            0,0,0,0,info->main_window,NULL,explorer_hInstance,NULL);
    nav_toolbar
        = CreateWindowExW(0,TOOLBARCLASSNAMEW,NULL,
                          WS_CHILD|WS_VISIBLE|TBSTYLE_FLAT|TBSTYLE_LIST,0,0,0,0,rebar,NULL,
                          explorer_hInstance,NULL);
    SendMessageW(nav_toolbar,TB_SETEXTENDEDSTYLE,0,TBSTYLE_EX_MIXEDBUTTONS|TBSTYLE_EX_DRAWDDARROWS);
    if (ui_font) SendMessageW(nav_toolbar,WM_SETFONT,(WPARAM)ui_font,TRUE);

    bitmap_info.hInst = HINST_COMMCTRL;
    bitmap_info.nID = IDB_HIST_LARGE_COLOR;
    hist_offset= SendMessageW(nav_toolbar,TB_ADDBITMAP,0,(LPARAM)&bitmap_info);
    bitmap_info.nID = IDB_VIEW_LARGE_COLOR;
    view_offset= SendMessageW(nav_toolbar,TB_ADDBITMAP,0,(LPARAM)&bitmap_info);

    nav_buttons[0].iBitmap=hist_offset+HIST_BACK;
    nav_buttons[0].idCommand=BACK_BUTTON;
    nav_buttons[0].fsState=TBSTATE_ENABLED;
    nav_buttons[0].fsStyle=BTNS_BUTTON|BTNS_AUTOSIZE|BTNS_SHOWTEXT;
    nav_buttons[0].iString=(INT_PTR)L"Back";
    nav_buttons[1].iBitmap=hist_offset+HIST_FORWARD;
    nav_buttons[1].idCommand=FORWARD_BUTTON;
    nav_buttons[1].fsState=TBSTATE_ENABLED;
    nav_buttons[1].fsStyle=BTNS_BUTTON|BTNS_AUTOSIZE|BTNS_SHOWTEXT;
    nav_buttons[1].iString=(INT_PTR)L"Forward";
    nav_buttons[2].iBitmap=view_offset+VIEW_PARENTFOLDER;
    nav_buttons[2].idCommand=UP_BUTTON;
    nav_buttons[2].fsState=TBSTATE_ENABLED;
    nav_buttons[2].fsStyle=BTNS_BUTTON|BTNS_AUTOSIZE|BTNS_SHOWTEXT;
    nav_buttons[2].iString=(INT_PTR)L"Up";
    nav_buttons[3].iBitmap=8;
    nav_buttons[3].fsStyle=BTNS_SEP;
    nav_buttons[4].iBitmap=I_IMAGENONE;
    nav_buttons[4].idCommand=REFRESH_BUTTON;
    nav_buttons[4].fsState=TBSTATE_ENABLED;
    nav_buttons[4].fsStyle=BTNS_BUTTON|BTNS_AUTOSIZE|BTNS_SHOWTEXT;
    nav_buttons[4].iString=(INT_PTR)L"Refresh";
    nav_buttons[5].iBitmap=view_offset+VIEW_NEWFOLDER;
    nav_buttons[5].idCommand=NEWFOLDER_BUTTON;
    nav_buttons[5].fsState=TBSTATE_ENABLED;
    nav_buttons[5].fsStyle=BTNS_BUTTON|BTNS_AUTOSIZE|BTNS_SHOWTEXT;
    nav_buttons[5].iString=(INT_PTR)L"New folder";
    nav_buttons[6].iBitmap=8;
    nav_buttons[6].fsStyle=BTNS_SEP;
    nav_buttons[7].iBitmap=view_offset+VIEW_LARGEICONS;
    nav_buttons[7].idCommand=VIEWS_BUTTON;
    nav_buttons[7].fsState=TBSTATE_ENABLED;
    nav_buttons[7].fsStyle=BTNS_WHOLEDROPDOWN|BTNS_AUTOSIZE|BTNS_SHOWTEXT;
    nav_buttons[7].iString=(INT_PTR)L"View";
    SendMessageW(nav_toolbar,TB_BUTTONSTRUCTSIZE,sizeof(TBBUTTON),0);
    SendMessageW(nav_toolbar,TB_ADDBUTTONSW,ARRAY_SIZE( nav_buttons ),(LPARAM)nav_buttons);

    band_info.cbSize = sizeof(band_info);
    band_info.fMask = RBBIM_STYLE|RBBIM_CHILD|RBBIM_CHILDSIZE|RBBIM_SIZE;
    band_info.hwndChild = nav_toolbar;
    band_info.fStyle=RBBS_NOGRIPPER;
    band_info.cyChild=nav_toolbar_height;
    band_info.cx=0;
    band_info.cyMinChild=nav_toolbar_height;
    band_info.cxMinChild=0;
    SendMessageW(rebar,RB_INSERTBANDW,-1,(LPARAM)&band_info);
    info->path_box = CreateWindowW(WC_COMBOBOXEXW,L"",
                                   WS_CHILD | WS_VISIBLE | CBS_DROPDOWN,
                                   0,0,default_width,pathbox_height,rebar,NULL,
                                   explorer_hInstance,NULL);
    if (ui_font) SendMessageW(info->path_box,WM_SETFONT,(WPARAM)ui_font,TRUE);
    GetWindowRect(info->path_box, &rect);
    band_info.cyChild = rect.bottom - rect.top;
    band_info.cx=0;
    band_info.cyMinChild = rect.bottom - rect.top;
    band_info.cxMinChild=0;
    band_info.fMask|=RBBIM_TEXT;
    band_info.lpText=pathbox_label;
    band_info.fStyle|=RBBS_BREAK;
    band_info.hwndChild=info->path_box;
    SendMessageW(rebar,RB_INSERTBANDW,-1,(LPARAM)&band_info);

    info->status = CreateWindowExW(0,STATUSCLASSNAMEW,NULL,WS_CHILD|WS_VISIBLE|SBARS_SIZEGRIP|CCS_BOTTOM,
                                   0,0,0,0,info->main_window,NULL,explorer_hInstance,NULL);
    if (info->status)
    {
        if (ui_font) SendMessageW(info->status,WM_SETFONT,(WPARAM)ui_font,TRUE);
        GetWindowRect(info->status,&rect);
        info->status_height = rect.bottom - rect.top;
        SetTimer(info->main_window,STATUS_TIMER_ID,STATUS_TIMER_MS,NULL);
    }
    set_window_icons(info->main_window);

    accel_keys[0].fVirt = FVIRTKEY|FALT;             accel_keys[0].key = VK_LEFT;  accel_keys[0].cmd = ACCEL_BACK;
    accel_keys[1].fVirt = FVIRTKEY|FALT;             accel_keys[1].key = VK_RIGHT; accel_keys[1].cmd = ACCEL_FORWARD;
    accel_keys[2].fVirt = FVIRTKEY|FALT;             accel_keys[2].key = VK_UP;    accel_keys[2].cmd = ACCEL_UP;
    accel_keys[3].fVirt = FVIRTKEY;                  accel_keys[3].key = VK_F5;    accel_keys[3].cmd = ACCEL_REFRESH;
    accel_keys[4].fVirt = FVIRTKEY|FCONTROL|FSHIFT;  accel_keys[4].key = 'N';      accel_keys[4].cmd = ACCEL_NEWFOLDER;
    accel = CreateAcceleratorTableW(accel_keys,ARRAY_SIZE(accel_keys));
    accel_target = info->main_window;

    events = make_explorer_events(info);
    IExplorerBrowser_Advise(info->browser,events,&info->advise_cookie);

    folder = get_starting_shell_folder(path);
    IExplorerBrowser_BrowseToObject(info->browser, (IUnknown *)folder, SBSP_ABSOLUTE);
    IShellFolder_Release(folder);
    free(path);

    ShowWindow(info->main_window,SW_SHOWDEFAULT);
    UpdateWindow(info->main_window);
    IExplorerBrowserEvents_Release(events);

    while (GetMessageW(&msg, NULL, 0, 0))
    {
        if (accel && accel_target && TranslateAcceleratorW(accel_target, accel, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

static void update_window_size(explorer_info *info, int height, int width)
{
    RECT new_rect, status_rect;

    if (!info) return;
    if (info->status)
    {
        SendMessageW(info->status, WM_SIZE, 0, 0);       /* the status bar docks itself to the bottom */
        if (GetWindowRect(info->status, &status_rect))
            info->status_height = status_rect.bottom - status_rect.top;
    }
    new_rect.left = 0;
    new_rect.top = info->rebar_height;
    new_rect.right = width;
    new_rect.bottom = max(height - info->status_height, new_rect.top);
    IExplorerBrowser_SetRect(info->browser,NULL,new_rect);
}

static void do_exit(int code)
{
    OleUninitialize();
    ExitProcess(code);
}

static LRESULT explorer_on_end_edit(explorer_info *info,NMCBEENDEDITW *edit_info)
{
    LPITEMIDLIST pidl = NULL;

    TRACE( "iWhy=%x\n", edit_info->iWhy );
    switch(edit_info->iWhy)
    {
    case CBENF_DROPDOWN:
        if(edit_info->iNewSelection!=CB_ERR)
            pidl = (LPITEMIDLIST)SendMessageW(edit_info->hdr.hwndFrom,
                                              CB_GETITEMDATA,
                                              edit_info->iNewSelection,0);
        break;
    case CBENF_RETURN:
        {
            WCHAR path[MAX_PATH];
            HWND edit_ctrl = (HWND)SendMessageW(edit_info->hdr.hwndFrom,
                                                CBEM_GETEDITCONTROL,0,0);
            *((WORD*)path)=MAX_PATH;
            SendMessageW(edit_ctrl,EM_GETLINE,0,(LPARAM)path);
            pidl = ILCreateFromPathW(path);
            break;
        }
    case CBENF_ESCAPE:
        /*make sure the that the path box resets*/
        update_path_box(info);
        return 0;
    default:
        return 0;
    }
    if(pidl)
        IExplorerBrowser_BrowseToIDList(info->browser,pidl,SBSP_ABSOLUTE);
    if(edit_info->iWhy==CBENF_RETURN)
        ILFree(pidl);
    return 0;
}

static LRESULT update_rebar_size(explorer_info* info,NMRBAUTOSIZE *size_info)
{
    RECT new_rect;
    RECT client_rect;
    info->rebar_height = size_info->rcTarget.bottom-size_info->rcTarget.top;
    GetClientRect(info->main_window,&client_rect);
    new_rect.left = 0;
    new_rect.top = info->rebar_height;
    new_rect.right = client_rect.right;
    new_rect.bottom = max(client_rect.bottom - info->status_height, new_rect.top);
    IExplorerBrowser_SetRect(info->browser,NULL,new_rect);
    return 0;
}

static LRESULT explorer_on_notify(explorer_info* info,NMHDR* notification)
{
    TRACE( "code=%i\n", notification->code );
    switch(notification->code)
    {
    case CBEN_BEGINEDIT:
        {
            WCHAR path[MAX_PATH];
            HWND edit_ctrl = (HWND)SendMessageW(notification->hwndFrom,
                                                CBEM_GETEDITCONTROL,0,0);
            SHGetPathFromIDListW(info->pidl,path);
            SetWindowTextW(edit_ctrl,path);
            break;
        }
    case CBEN_ENDEDITA:
        {
            NMCBEENDEDITA *edit_info_a = (NMCBEENDEDITA*)notification;
            NMCBEENDEDITW edit_info_w;
            edit_info_w.hdr = edit_info_a->hdr;
            edit_info_w.fChanged = edit_info_a->fChanged;
            edit_info_w.iNewSelection = edit_info_a->iNewSelection;
            MultiByteToWideChar(CP_ACP,0,edit_info_a->szText,-1,
                                edit_info_w.szText,CBEMAXSTRLEN);
            edit_info_w.iWhy = edit_info_a->iWhy;
            return explorer_on_end_edit(info,&edit_info_w);
        }
    case CBEN_ENDEDITW:
        return explorer_on_end_edit(info,(NMCBEENDEDITW*)notification);
    case CBEN_DELETEITEM:
        {
            NMCOMBOBOXEXW *entry = (NMCOMBOBOXEXW*)notification;
            if(entry->ceItem.lParam)
                ILFree((LPITEMIDLIST)entry->ceItem.lParam);
            break;
        }
    case TBN_DROPDOWN:
        {
            NMTOOLBARW *tb = (NMTOOLBARW*)notification;

            if (tb->iItem == VIEWS_BUTTON)
            {
                RECT button_rect;
                POINT pt;

                SendMessageW(tb->hdr.hwndFrom,TB_GETRECT,VIEWS_BUTTON,(LPARAM)&button_rect);
                pt.x = button_rect.left;
                pt.y = button_rect.bottom;
                ClientToScreen(tb->hdr.hwndFrom,&pt);
                show_view_menu(info,pt.x,pt.y);
            }
            return TBDDRET_DEFAULT;
        }
    case RBN_AUTOSIZE:
        return update_rebar_size(info,(NMRBAUTOSIZE*)notification);
    default:
        break;
    }
    return 0;
}

static BOOL handle_copydata(const explorer_info *info, const COPYDATASTRUCT *cds)
{
    static const unsigned int magic = 0xe32ee32e;
    unsigned int i, flags, count;
    const ITEMIDLIST *child;
    unsigned char *ptr;
    IShellView *sv;
    SVSIF sv_flags;

    TRACE("\n");

    /* For SHOpenFolderAndSelectItems() */
    if (cds->dwData != magic)
        return FALSE;

    ptr = cds->lpData;
    memcpy(&count, ptr, sizeof(count));
    ptr += sizeof(count);
    memcpy(&flags, ptr, sizeof(flags));
    ptr += sizeof(flags);

    sv_flags = flags & OFASI_EDIT ? SVSI_EDIT : SVSI_SELECT;

    IExplorerBrowser_GetCurrentView(info->browser, &IID_IShellView, (void **)&sv);
    for (i = 0; i < count; ++i)
    {
        child = (const ITEMIDLIST *)ptr;
        if (i == 0)
            IShellView_SelectItem(sv, child, sv_flags | SVSI_ENSUREVISIBLE | SVSI_FOCUSED | SVSI_DESELECTOTHERS);
        else
            IShellView_SelectItem(sv, child, sv_flags);
        ptr += ILGetSize(child);
    }
    IShellView_Release(sv);
    return TRUE;
}

static LRESULT CALLBACK explorer_wnd_proc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam)
{
    explorer_info *info
        = (explorer_info*)GetWindowLongPtrW(hwnd,EXPLORER_INFO_INDEX);
    IExplorerBrowser *browser = NULL;

    TRACE( "(hwnd=%p,uMsg=%u,wParam=%Ix,lParam=%Ix)\n", hwnd, uMsg, wParam, lParam );
    if(info)
        browser = info->browser;
    switch(uMsg)
    {
    case WM_DESTROY:
        KillTimer(hwnd,STATUS_TIMER_ID);
        if(info->sw)
        {
            IShellWindows_Revoke(info->sw, info->sw_cookie);
            IShellWindows_Release(info->sw);
        }

        IExplorerBrowser_Unadvise(browser,info->advise_cookie);
        IExplorerBrowser_Destroy(browser);
        IExplorerBrowser_Release(browser);
        ILFree(info->pidl);
        IImageList_Release(info->icon_list);
        free(info);
        SetWindowLongPtrW(hwnd,EXPLORER_INFO_INDEX,0);
        PostQuitMessage(0);
        break;
    case WM_QUIT:
        do_exit(wParam);
    case WM_NOTIFY:
        return explorer_on_notify(info,(NMHDR*)lParam);
    case WM_COMMAND:
        if(info && (HIWORD(wParam)==BN_CLICKED || (HIWORD(wParam)==1 && !lParam)))
        {
            switch(LOWORD(wParam))
            {
            case BACK_BUTTON:
            case ACCEL_BACK:
                IExplorerBrowser_BrowseToObject(browser,NULL,SBSP_NAVIGATEBACK);
                break;
            case FORWARD_BUTTON:
            case ACCEL_FORWARD:
                IExplorerBrowser_BrowseToObject(browser,NULL,SBSP_NAVIGATEFORWARD);
                break;
            case UP_BUTTON:
            case ACCEL_UP:
                IExplorerBrowser_BrowseToObject(browser,NULL,SBSP_PARENT);
                break;
            case REFRESH_BUTTON:
            case ACCEL_REFRESH:
                refresh_view(info);
                break;
            case NEWFOLDER_BUTTON:
            case ACCEL_NEWFOLDER:
                new_folder(info);
                break;
            }
        }
        break;
    case WM_TIMER:
        if(info && wParam==STATUS_TIMER_ID) update_status(info);
        break;
    case WM_APPCOMMAND:
        switch(GET_APPCOMMAND_LPARAM(lParam))
        {
            case APPCOMMAND_BROWSER_BACKWARD:
                IExplorerBrowser_BrowseToObject(browser,NULL,SBSP_NAVIGATEBACK);
                break;
            case APPCOMMAND_BROWSER_FORWARD:
                IExplorerBrowser_BrowseToObject(browser,NULL,SBSP_NAVIGATEFORWARD);
                break;
        }
        break;
    case WM_SIZE:
        update_window_size(info,HIWORD(lParam),LOWORD(lParam));
        break;
    case WM_COPYDATA:
        return handle_copydata(info, (const COPYDATASTRUCT *)lParam);
    default:
        return DefWindowProcW(hwnd,uMsg,wParam,lParam);
    }
    return 0;
}

static void register_explorer_window_class(void)
{
    WNDCLASSEXW window_class;
    window_class.cbSize = sizeof(WNDCLASSEXW);
    window_class.style = 0;
    window_class.cbClsExtra = 0;
    window_class.cbWndExtra = sizeof(LONG_PTR);
    window_class.lpfnWndProc = explorer_wnd_proc;
    window_class.hInstance = explorer_hInstance;
    window_class.hIcon = NULL;
    window_class.hCursor = NULL;
    window_class.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    window_class.lpszMenuName = NULL;
    window_class.lpszClassName = L"ExplorerWClass";
    window_class.hIconSm = NULL;
    RegisterClassExW(&window_class);
}

static WCHAR *copy_path_string(WCHAR *target, WCHAR *source)
{
    INT i = 0;

    while (iswspace(*source)) source++;

    if (*source == '\"')
    {
        source ++;
        while (*source && *source != '\"') target[i++] = *source++;
        target[i] = 0;
        if (*source) source++;
    }
    else
    {
        while (*source && *source != ',') target[i++] = *source++;
        target[i] = 0;
    }
    PathRemoveBackslashW(target);
    return source;
}


static void copy_path_root(LPWSTR root, LPWSTR path)
{
    LPWSTR p,p2;
    INT i = 0;

    p = path;
    while (*p!=0)
        p++;

    while (*p!='\\' && p > path)
        p--;

    if (p == path)
        return;

    p2 = path;
    while (p2 != p)
    {
        root[i] = *p2;
        i++;
        p2++;
    }
    root[i] = 0;
}

/*
 * Command Line parameters are:
 * [/n]  Opens in single-paned view for each selected items. This is default
 * [/e,] Uses Windows Explorer View
 * [/cd,object] Specifies the root level of the view
 * [/root,object] Specifies the root level of the view
 * [/select,object] parent folder is opened and specified object is selected
 */
static void parse_command_line(LPWSTR commandline,parameters_struct *parameters)
{
    static const WCHAR arg_n[] = L"/n";
    static const WCHAR arg_e[] = L"/e,";
    static const WCHAR arg_cd[] = L"/cd,";
    static const WCHAR arg_root[] = L"/root,";
    static const WCHAR arg_select[] = L"/select,";
    static const WCHAR arg_desktop[] = L"/desktop";
    static const WCHAR arg_desktop_quotes[] = L"\"/desktop";
    const size_t len_n = wcslen(arg_n);
    const size_t len_e = wcslen(arg_e);
    const size_t len_cd = wcslen(arg_cd);
    const size_t len_root = wcslen(arg_root);
    const size_t len_select = wcslen(arg_select);
    const size_t len_desktop = wcslen(arg_desktop);
    const size_t len_desktop_quotes = wcslen(arg_desktop_quotes);

    LPWSTR p = commandline;

    while (*p)
    {
        while (iswspace(*p)) p++;
        if (wcsncmp(p, arg_n, len_n )==0)
        {
            parameters->explorer_mode = FALSE;
            p += len_n;
        }
        else if (wcsncmp(p, arg_e, len_e )==0)
        {
            parameters->explorer_mode = TRUE;
            p += len_e;
        }
        else if (wcsncmp(p, arg_cd, len_cd )==0)
        {
            p += len_cd;
            p = copy_path_string(parameters->root,p);
        }
        else if (wcsncmp(p, arg_root, len_root )==0)
        {
            p += len_root;
            p = copy_path_string(parameters->root,p);
        }
        else if (wcsncmp(p, arg_select, len_select )==0)
        {
            p += len_select;
            p = copy_path_string(parameters->selection,p);
            if (!parameters->root[0])
                copy_path_root(parameters->root,
                               parameters->selection);
        }
        else if (wcsncmp(p, arg_desktop, len_desktop )==0)
        {
            p += len_desktop;
            manage_desktop( p );  /* the rest of the command line is handled by desktop mode */
        }
        /* workaround for Worms Armageddon that hardcodes a /desktop option with quotes */
        else if (wcsncmp(p, arg_desktop_quotes, len_desktop_quotes )==0)
        {
            p += len_desktop_quotes;
            manage_desktop( p );  /* the rest of the command line is handled by desktop mode */
        }
        else
        {
            /* left over command line is generally the path to be opened */
            copy_path_string(parameters->root,p);
            break;
        }
    }
}

/* ---------------------------------------------------------------------------
 * Files (WinShellFM) integration.
 *
 * When explorer.exe is started as a file manager (no /desktop option), the folder
 * window is shown by winshellfm.exe, a separate program installed next to explorer.exe
 * by setup_explorer.exe. explorer.exe forwards the folder (or the file to select) to it.
 * If winshellfm.exe is missing, the setting "BuiltinFileManager" is on, or it fails to
 * start, the built-in window below is used exactly as before - so a problem in the
 * file manager can never leave you without one.
 * ------------------------------------------------------------------------- */

#define FM_SETTINGS_KEY L"Software\\Wine\\Explorer\\Taskbar"

static BOOL fm_builtin_forced(WCHAR *override, DWORD cch)
{
    HKEY key;
    DWORD type, size, value = 0;
    BOOL forced = FALSE;

    override[0] = 0;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, FM_SETTINGS_KEY, 0, KEY_READ, &key)) return FALSE;

    size = sizeof(value);
    if (!RegQueryValueExW(key, L"BuiltinFileManager", NULL, &type, (BYTE *)&value, &size) && type == REG_DWORD)
        forced = value != 0;

    size = (cch - 1) * sizeof(WCHAR);
    if (!RegQueryValueExW(key, L"FileManagerPath", NULL, &type, (BYTE *)override, &size) && type == REG_SZ)
        override[size / sizeof(WCHAR)] = 0;
    else
        override[0] = 0;
    RegCloseKey(key);
    return forced;
}

static BOOL fm_try_file(const WCHAR *dir, const WCHAR *name, WCHAR *out)
{
    DWORD attr;

    if (lstrlenW(dir) + lstrlenW(name) + 2 >= MAX_PATH) return FALSE;
    wsprintfW(out, L"%s\\%s", dir, name);
    attr = GetFileAttributesW(out);
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

static BOOL fm_find_exe(const WCHAR *override, WCHAR *out)
{
    WCHAR self[MAX_PATH], dir[MAX_PATH], expanded[MAX_PATH];
    WCHAR *slash;

    if (override[0])
    {
        DWORD attr = GetFileAttributesW(override);
        if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY))
        {
            lstrcpynW(out, override, MAX_PATH);
            return TRUE;
        }
    }

    /* next to this explorer.exe (where setup_explorer.exe puts it) */
    if (GetModuleFileNameW(NULL, self, ARRAY_SIZE(self)) && (slash = wcsrchr(self, '\\')))
    {
        *slash = 0;
        if (fm_try_file(self, L"winshellfm.exe", out)) return TRUE;
    }
    if (GetSystemDirectoryW(dir, ARRAY_SIZE(dir)) && fm_try_file(dir, L"winshellfm.exe", out)) return TRUE;
    if (GetWindowsDirectoryW(dir, ARRAY_SIZE(dir)) && fm_try_file(dir, L"winshellfm.exe", out)) return TRUE;

    /* where the stand-alone Files installer puts it */
    if (ExpandEnvironmentStringsW(L"%ProgramFiles%\\Files (Winlator Wine)", expanded, ARRAY_SIZE(expanded)) &&
        fm_try_file(expanded, L"WinShellFM.exe", out))
        return TRUE;
    return FALSE;
}

/* appends "path" to cmd as one command-line argument (trailing backslashes doubled so they
 * cannot swallow the closing quote) */
static void fm_append_quoted(WCHAR *cmd, size_t cap, const WCHAR *path)
{
    size_t n = lstrlenW(cmd), len = lstrlenW(path), trailing = 0;

    while (trailing < len && path[len - 1 - trailing] == '\\') trailing++;
    if (n + len + trailing + 3 >= cap) return;
    cmd[n++] = '"';
    memcpy(cmd + n, path, len * sizeof(WCHAR));
    n += len;
    while (trailing--) cmd[n++] = '\\';
    cmd[n++] = '"';
    cmd[n] = 0;
}

static BOOL launch_file_manager(const parameters_struct *params)
{
    WCHAR override[MAX_PATH], exe[MAX_PATH], cmd[2 * MAX_PATH + 64];
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    DWORD code = 1;

    if (fm_builtin_forced(override, ARRAY_SIZE(override))) return FALSE;
    if (!fm_find_exe(override, exe)) return FALSE;

    cmd[0] = 0;
    fm_append_quoted(cmd, ARRAY_SIZE(cmd), exe);
    if (params->selection[0] && params->selection[0] != ':')
    {
        lstrcatW(cmd, L" --select ");
        fm_append_quoted(cmd, ARRAY_SIZE(cmd), params->selection);
    }
    else if (params->root[0] == ':')
    {
        /* shell-namespace folders other than "My Computer" are not understood by Files */
        if (!wcsstr(params->root, L"20D04FE0")) return FALSE;
        lstrcatW(cmd, L" --open ::pc");
    }
    else if (params->root[0])
    {
        lstrcatW(cmd, L" --open ");
        fm_append_quoted(cmd, ARRAY_SIZE(cmd), params->root);
    }

    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) return FALSE;

    /* Files either keeps running (its window is up) or hands the path to a copy that is
     * already open and exits with 0. Any other quick exit means it failed: use the built-in window. */
    if (WaitForSingleObject(pi.hProcess, 2500) == WAIT_OBJECT_0)
    {
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return code == 0;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return TRUE;
}

int WINAPI wWinMain(HINSTANCE hinstance,
                    HINSTANCE previnstance,
                    LPWSTR cmdline,
                    int cmdshow)
{

    parameters_struct   parameters;
    HRESULT hres;
    INITCOMMONCONTROLSEX init_info;

    memset(&parameters,0,sizeof(parameters));
    explorer_hInstance = hinstance;
    parse_command_line(cmdline,&parameters);
    hres = OleInitialize(NULL);
    if(FAILED(hres))
    {
        ERR( "Could not initialize COM\n" );
        ExitProcess(EXIT_FAILURE);
    }
    if(parameters.root[0] && !PathIsDirectoryW(parameters.root))
        if(ShellExecuteW(NULL,NULL,parameters.root,NULL,NULL,SW_SHOWDEFAULT) > (HINSTANCE)32)
            ExitProcess(EXIT_SUCCESS);
    if(launch_file_manager(&parameters))
        ExitProcess(EXIT_SUCCESS);
    init_info.dwSize = sizeof(INITCOMMONCONTROLSEX);
    init_info.dwICC = ICC_USEREX_CLASSES | ICC_BAR_CLASSES | ICC_COOL_CLASSES;
    if(!InitCommonControlsEx(&init_info))
    {
        ERR( "Could not initialize Comctl\n" );
        ExitProcess(EXIT_FAILURE);
    }
    register_explorer_window_class();
    make_explorer_window(&parameters);
    return 0;
}
