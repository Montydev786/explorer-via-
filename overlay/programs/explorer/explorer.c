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

#include <stdlib.h>
#include <string.h>
#include <wchar.h>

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


/* ================================================================== */
/* Native File Explorer window (Windows 10 look)                        */
/* ================================================================== */
/*
 * Native File Explorer window of the custom Wine explorer.exe (Windows 10 look).
 *
 *  - ribbon with File / Home / Share / View tabs and a command strip (collapsible)
 *  - navigation row: Back / Forward / Up, clickable breadcrumb address bar, search box
 *  - navigation pane (Quick access, This PC, drives and folders)
 *  - file list: details, large icons, small icons, list, tiles; sort, rename, drag-select
 *  - details pane: big icon + properties of the selected item (no content preview)
 *  - copy / cut / paste, delete (Recycle Bin), new folder, shortcuts, properties, open with
 *  - status bar with item / selection counts and view buttons
 *
 * Ideas (settings kept between runs, layout switches, details pane, status bar, view
 * buttons, keyboard shortcuts) follow the Files (WinShellFM) application.
 */

#define S(x) ui_scale( x )

/* ------------------------------------------------------------------ */
/* colours (Windows 10 File Explorer)                                   */
/* ------------------------------------------------------------------ */
#define C_WHITE      RGB(255,255,255)
#define C_RIBBON     RGB(245,246,247)
#define C_RIBBON_LN  RGB(218,219,220)
#define C_ACCENT     RGB(25,121,202)
#define C_HOVER      RGB(213,225,242)
#define C_PRESS      RGB(163,189,227)
#define C_TEXT       RGB(0,0,0)
#define C_GRAY       RGB(109,109,109)
#define C_DISABLED   RGB(160,160,160)
#define C_ADDR_LN    RGB(217,217,217)
#define C_SPLIT      RGB(240,240,240)

/* ------------------------------------------------------------------ */
/* command ids                                                          */
/* ------------------------------------------------------------------ */
enum
{
    IDM_NONE = 0,
    IDM_BACK = 3000, IDM_FORWARD, IDM_UP, IDM_REFRESH,
    IDM_COPY, IDM_CUT, IDM_PASTE, IDM_PASTE_SHORTCUT, IDM_COPY_PATH, IDM_PIN,
    IDM_MOVETO, IDM_COPYTO, IDM_DELETE, IDM_DELETE_PERM, IDM_RENAME,
    IDM_NEWFOLDER, IDM_NEWITEM, IDM_NEW_TEXT, IDM_NEW_SHORTCUT,
    IDM_PROPERTIES, IDM_OPEN, IDM_OPENWITH,
    IDM_SELALL, IDM_SELNONE, IDM_SELINV,
    IDM_DESKTOP_SHORTCUT, IDM_NEWWINDOW, IDM_CMD, IDM_CLOSE, IDM_CLEAR_HISTORY,
    IDM_NAVPANE, IDM_DETAILSPANE, IDM_HIDDEN, IDM_EXTENSIONS, IDM_RIBBON_TOGGLE,
    IDM_VIEW_XLARGE, IDM_VIEW_LARGE, IDM_VIEW_SMALL, IDM_VIEW_LIST, IDM_VIEW_DETAILS, IDM_VIEW_TILES,
    IDM_SORT, IDM_SORT_NAME, IDM_SORT_DATE, IDM_SORT_TYPE, IDM_SORT_SIZE, IDM_SORT_ASC, IDM_SORT_DESC,
    IDM_ZIP, IDM_UNZIP, IDM_UNDO, IDM_AUTOSIZE, IDM_OPTIONS,
    IDM_FOCUS_ADDRESS, IDM_FOCUS_SEARCH, IDM_FILETAB, IDM_QA_BASE = 3200   /* + index */
};

enum { FMV_XLARGE, FMV_LARGE, FMV_SMALL, FMV_LIST, FMV_DETAILS, FMV_TILES };
enum { SORT_NAME, SORT_DATE, SORT_TYPE, SORT_SIZE };

/* own drawn command icons */
enum
{
    I_NONE, I_BACK, I_FWD, I_UP, I_REFRESH, I_COPY, I_CUT, I_PASTE, I_LINK, I_PIN, I_MOVE, I_COPYTO,
    I_DELETE, I_RENAME, I_NEWFOLDER, I_NEWITEM, I_PROPS, I_OPEN, I_SELALL, I_SELNONE, I_SELINV,
    I_DESKTOP, I_WINDOW, I_CMD, I_CLOSE, I_NAVPANE, I_DETPANE, I_HIDDEN, I_EXT, I_VIEW_XL, I_VIEW_L,
    I_VIEW_S, I_VIEW_LIST, I_VIEW_DET, I_VIEW_TILE, I_SORT, I_RIBBON, I_SEARCH, I_FOLDER, I_PC,
    I_STAR, I_DRIVE, I_OPENWITH, I_HISTORY, I_ZIP, I_UNZIP, I_UNDO, I_OPTIONS
};

/* ------------------------------------------------------------------ */
/* data                                                                 */
/* ------------------------------------------------------------------ */
struct item
{
    WCHAR     name[MAX_PATH];
    DWORD     attr;
    ULONGLONG size;
    FILETIME  mtime, ctime;
    int       icon;                /* system image list index, -1 = not loaded yet */
    BOOL      is_drive;
    ULONGLONG total, free_bytes;   /* drives */
    WCHAR     label[64];           /* drives: display name; files: type text */
};

struct rbtn
{
    int  id;
    const WCHAR *label;
    int  icon;
    BOOL big, drop, toggle;
};

#define MAX_BTN 12
struct rgroup { const WCHAR *name; struct rbtn btn[MAX_BTN]; int n; };

struct rrect { RECT rc; int id; int group; BOOL big, drop; };

#define MAX_RR 64
#define MAX_HIST 64

static HWND main_wnd, tree_wnd, list_wnd, details_wnd, addr_edit, search_edit;
static HINSTANCE fm_inst;
static HFONT font_ui, font_small, font_bold;
static HIMAGELIST img_small, img_large;

static WCHAR cur_path[MAX_PATH];                   /* "" = This PC */
static WCHAR history[MAX_HIST][MAX_PATH];
static int hist_count, hist_pos;

static struct item *items;
static int n_items, cap_items;
static int *order;                                  /* visible items, sorted */
static int n_order;
static WCHAR filter_text[128];

/* settings */
static int  view_mode = FMV_DETAILS, sort_col = SORT_NAME, sort_desc;
static BOOL show_nav = TRUE, show_details = TRUE, show_hidden, show_ext = TRUE, ribbon_collapsed;
static int  nav_w = 230, details_w = 270;

/* layout */
static int cur_tab;                                 /* 0 File, 1 Home, 2 Share, 3 View */
static const WCHAR *tab_names[] = { L"File", L"Home", L"Share", L"View" };
static RECT tab_rc[4];
static struct rrect rr[MAX_RR];
static int n_rr;
static int hot_rr = -1, press_rr = -1;
static RECT r_ribbon, r_navrow, r_body, r_status, r_back, r_fwd, r_up, r_addr, r_refresh, r_searchbox, r_collapse;
static RECT r_split_nav, r_split_det;
static RECT r_view_det, r_view_large;
static struct { RECT rc; WCHAR path[MAX_PATH]; } crumbs[24];
static int n_crumbs, hot_crumb = -1;
static BOOL editing_addr, dragging_split;
static int drag_which, drag_x0, drag_w0;
static int hot_nav = -1;                           /* 0 back 1 fwd 2 up 3 refresh */
static BOOL clip_cut_active;
static int sel_count;
static ULONGLONG sel_bytes;
static UINT cf_dropeffect;
static WCHAR status_text[160];

#define ID_TREE   101
#define ID_LIST   102
#define ID_ADDR   103
#define ID_SEARCH 104
#define TIMER_STATUS 1
#define TIMER_RELOAD 2

#define FM_KEY L"Software\\Wine\\Explorer\\FileManager"
#define WM_FM_ADDRDONE (WM_APP + 41)

static void do_command( int id );
static void navigate( const WCHAR *path, BOOL record );
static void relayout( void );
static void update_selection_info( void );
static void rebuild_order( void );
static BOOL selected_is_zip( void );
static int  hit_crumb( int x, int y );
static int  undo_count;
static void undo_rename( const WCHAR *new_path, const WCHAR *old_path );
static void undo_create( const WCHAR *path );
static BOOL transfer_clean( const WCHAR *list, const WCHAR *dest );
static void undo_transfer( BOOL move, const WCHAR *list, const WCHAR *dest );

/* ------------------------------------------------------------------ */
/* small helpers                                                        */
/* ------------------------------------------------------------------ */
static DWORD reg_get( const WCHAR *name, DWORD def )
{
    HKEY k;
    DWORD v = def, type, size = sizeof(v);

    if (RegOpenKeyExW( HKEY_CURRENT_USER, FM_KEY, 0, KEY_READ, &k )) return def;
    if (RegQueryValueExW( k, name, NULL, &type, (BYTE *)&v, &size ) || type != REG_DWORD) v = def;
    RegCloseKey( k );
    return v;
}

static void reg_set( const WCHAR *name, DWORD v )
{
    HKEY k;

    if (RegCreateKeyExW( HKEY_CURRENT_USER, FM_KEY, 0, NULL, 0, KEY_WRITE, NULL, &k, NULL )) return;
    RegSetValueExW( k, name, 0, REG_DWORD, (const BYTE *)&v, sizeof(v) );
    RegCloseKey( k );
}

static void load_prefs( void )
{
    view_mode      = min( (int)reg_get( L"View", FMV_DETAILS ), FMV_TILES );
    sort_col       = min( (int)reg_get( L"SortColumn", SORT_NAME ), SORT_SIZE );
    sort_desc      = reg_get( L"SortDescending", 0 ) != 0;
    show_nav       = reg_get( L"NavPane", 1 ) != 0;
    show_details   = reg_get( L"DetailsPane", 1 ) != 0;
    show_hidden    = reg_get( L"ShowHidden", 0 ) != 0;
    show_ext       = reg_get( L"ShowExtensions", 1 ) != 0;
    ribbon_collapsed = reg_get( L"RibbonCollapsed", 0 ) != 0;
    nav_w          = max( 120, min( 500, (int)reg_get( L"NavWidth", 230 ) ));
    details_w      = max( 160, min( 600, (int)reg_get( L"DetailsWidth", 270 ) ));
}

static void save_prefs( void )
{
    reg_set( L"View", view_mode );
    reg_set( L"SortColumn", sort_col );
    reg_set( L"SortDescending", sort_desc );
    reg_set( L"NavPane", show_nav );
    reg_set( L"DetailsPane", show_details );
    reg_set( L"ShowHidden", show_hidden );
    reg_set( L"ShowExtensions", show_ext );
    reg_set( L"RibbonCollapsed", ribbon_collapsed );
    reg_set( L"NavWidth", nav_w );
    reg_set( L"DetailsWidth", details_w );
}

static void fmt_size_nice( ULONGLONG b, WCHAR *out )
{
    static const WCHAR *const unit[] = { L"bytes", L"KB", L"MB", L"GB", L"TB" };
    double v = (double)b;
    int u = 0, whole, tenth;

    if (b < 1024) { wsprintfW( out, L"%u bytes", (UINT)b ); return; }
    while (v >= 1024.0 && u < 4) { v /= 1024.0; u++; }
    whole = (int)v;
    tenth = (int)((v - whole) * 10);
    if (v >= 100) wsprintfW( out, L"%d %s", whole, unit[u] );
    else wsprintfW( out, L"%d.%d %s", whole, tenth, unit[u] );
}

static void fmt_time( const FILETIME *ft, WCHAR *out, int len )
{
    FILETIME lt;
    SYSTEMTIME st;
    WCHAR d[40], t[40];

    out[0] = 0;
    if (!ft->dwHighDateTime && !ft->dwLowDateTime) return;
    if (!FileTimeToLocalFileTime( ft, &lt ) || !FileTimeToSystemTime( &lt, &st )) return;
    GetDateFormatW( LOCALE_USER_DEFAULT, DATE_SHORTDATE, &st, NULL, d, ARRAY_SIZE(d) );
    GetTimeFormatW( LOCALE_USER_DEFAULT, TIME_NOSECONDS, &st, NULL, t, ARRAY_SIZE(t) );
    wsprintfW( out, L"%s %s", d, t );
    (void)len;
}

static BOOL is_root_path( const WCHAR *p ) { return p[0] && p[1] == ':' && (!p[2] || (p[2] == '\\' && !p[3])); }

static void path_join( WCHAR *out, const WCHAR *dir, const WCHAR *name )
{
    int n = lstrlenW( dir );

    lstrcpynW( out, dir, MAX_PATH );
    if (n && out[n - 1] != '\\' && n + 1 < MAX_PATH) { out[n++] = '\\'; out[n] = 0; }
    lstrcpynW( out + n, name, MAX_PATH - n );
}

static BOOL is_digit( WCHAR c ) { return c >= '0' && c <= '9'; }

static WCHAR lower( WCHAR c )
{
    if (c >= 'A' && c <= 'Z') return c + 32;
    if (c < 128) return c;
    CharLowerBuffW( &c, 1 );
    return c;
}

static int natural_cmp( const WCHAR *a, const WCHAR *b )
{
    while (*a && *b)
    {
        if (is_digit( *a ) && is_digit( *b ))
        {
            const WCHAR *ea = a, *eb = b;
            int la, lb;

            while (*a == '0') a++;
            while (*b == '0') b++;
            ea = a; eb = b;
            while (is_digit( *ea )) ea++;
            while (is_digit( *eb )) eb++;
            la = (int)(ea - a); lb = (int)(eb - b);
            if (la != lb) return la < lb ? -1 : 1;
            for (; a < ea; a++, b++) if (*a != *b) return *a < *b ? -1 : 1;
        }
        else
        {
            WCHAR ca = lower( *a ), cb = lower( *b );

            if (ca != cb) return ca < cb ? -1 : 1;
            a++; b++;
        }
    }
    return *a ? 1 : (*b ? -1 : 0);
}

/* ------------------------------------------------------------------ */
/* own command icons                                                    */
/* ------------------------------------------------------------------ */
static void line( HDC dc, int x1, int y1, int x2, int y2 ) { MoveToEx( dc, x1, y1, NULL ); LineTo( dc, x2, y2 ); }

static void draw_folder_shape( HDC dc, int x, int y, int s, COLORREF fill, COLORREF edge )
{
    HBRUSH b = CreateSolidBrush( fill ), ob;
    HPEN p = CreatePen( PS_SOLID, 1, edge ), op;

    ob = SelectObject( dc, b ); op = SelectObject( dc, p );
    Rectangle( dc, x, y + s / 6, x + s * 2 / 5, y + s / 3 );
    Rectangle( dc, x, y + s / 4, x + s, y + s * 5 / 6 );
    SelectObject( dc, ob ); SelectObject( dc, op );
    DeleteObject( b ); DeleteObject( p );
}

static void arrow_head( HDC dc, int x, int y, int dir, int sz )   /* dir: 0 left 1 right 2 up 3 down */
{
    switch (dir)
    {
    case 0: line( dc, x + sz, y - sz, x, y ); line( dc, x, y, x + sz, y + sz ); break;
    case 1: line( dc, x - sz, y - sz, x, y ); line( dc, x, y, x - sz, y + sz ); break;
    case 2: line( dc, x - sz, y + sz, x, y ); line( dc, x, y, x + sz, y - sz ); break;
    default: line( dc, x - sz, y - sz, x, y ); line( dc, x, y, x + sz, y - sz ); break;
    }
}

static void draw_cmd_icon( HDC dc, int id, int x, int y, int s, BOOL enabled )
{
    COLORREF blue = enabled ? RGB(25,110,190) : C_DISABLED;
    COLORREF dark = enabled ? RGB(70,70,70) : C_DISABLED;
    COLORREF yellow = enabled ? RGB(255,205,80) : RGB(225,225,225);
    COLORREF red = enabled ? RGB(214,60,50) : C_DISABLED;
    COLORREF green = enabled ? RGB(60,160,70) : C_DISABLED;
    HPEN pen = CreatePen( PS_SOLID, max( 1, s / 14 ), dark ), open;
    HBRUSH white = CreateSolidBrush( C_WHITE ), none = GetStockObject( NULL_BRUSH ), ob;
    int m = s / 2, q = s / 4;

    open = SelectObject( dc, pen );
    ob = SelectObject( dc, none );
    switch (id)
    {
    case I_BACK: case I_FWD: case I_UP:
    {
        HPEN p2 = CreatePen( PS_SOLID, max( 2, s / 10 ), dark );

        SelectObject( dc, p2 );
        if (id == I_BACK) { line( dc, x + s - q, y + m, x + q, y + m ); arrow_head( dc, x + q, y + m, 0, q ); }
        else if (id == I_FWD) { line( dc, x + q, y + m, x + s - q, y + m ); arrow_head( dc, x + s - q, y + m, 1, q ); }
        else { line( dc, x + m, y + s - q, x + m, y + q ); arrow_head( dc, x + m, y + q, 2, q ); }
        SelectObject( dc, pen ); DeleteObject( p2 );
        break;
    }
    case I_REFRESH:
    {
        HPEN p2 = CreatePen( PS_SOLID, max( 2, s / 10 ), green );

        SelectObject( dc, p2 );
        Arc( dc, x + q / 2, y + q / 2, x + s - q / 2, y + s - q / 2, x + s - q / 2, y + m, x + m, y + q / 2 );
        line( dc, x + m, y + q / 2 - 1, x + m + q, y + q / 2 + 1 );
        line( dc, x + m, y + q / 2 - 1, x + m + q / 2, y + q + 2 );
        SelectObject( dc, pen ); DeleteObject( p2 );
        break;
    }
    case I_COPY:
        SelectObject( dc, white );
        Rectangle( dc, x + q / 2, y + q / 2, x + s * 2 / 3, y + s * 3 / 4 );
        Rectangle( dc, x + s / 3, y + s / 4 + q / 2, x + s - q / 2, y + s - q / 3 );
        break;
    case I_CUT:
        line( dc, x + q, y + q / 2, x + m + 1, y + s * 2 / 3 );
        line( dc, x + s - q, y + q / 2, x + m - 1, y + s * 2 / 3 );
        Ellipse( dc, x + q / 2, y + s * 2 / 3, x + m - 1, y + s - 1 );
        Ellipse( dc, x + m + 1, y + s * 2 / 3, x + s - q / 2, y + s - 1 );
        break;
    case I_PASTE:
    {
        HBRUSH b = CreateSolidBrush( enabled ? RGB(200,160,90) : RGB(225,225,225) );

        SelectObject( dc, b );
        Rectangle( dc, x + q / 2, y + q / 2, x + s - q / 2, y + s - 1 );
        SelectObject( dc, white );
        Rectangle( dc, x + q, y + q + 2, x + s - q, y + s - q / 2 );
        SelectObject( dc, none ); DeleteObject( b );
        Rectangle( dc, x + m - q / 2, y, x + m + q / 2, y + q );
        break;
    }
    case I_LINK:
        Ellipse( dc, x + 1, y + q, x + m + q / 2, y + s - q );
        Ellipse( dc, x + m - q / 2, y + q, x + s - 1, y + s - q );
        break;
    case I_PIN:
    {
        HBRUSH b = CreateSolidBrush( red );
        SelectObject( dc, b );
        Ellipse( dc, x + q, y + 1, x + s - q, y + m );
        SelectObject( dc, none ); DeleteObject( b );
        line( dc, x + m, y + m, x + m, y + s - 1 );
        break;
    }
    case I_MOVE: case I_COPYTO:
        draw_folder_shape( dc, x, y + q / 2, s * 3 / 4, yellow, dark );
        line( dc, x + q, y + s - q / 2, x + s - 1, y + s - q / 2 );
        arrow_head( dc, x + s - 1, y + s - q / 2, 1, q / 2 + 1 );
        if (id == I_COPYTO) line( dc, x + s - q, y + m - 1, x + s - q, y + m + q / 2 );
        break;
    case I_DELETE:
    {
        HPEN p2 = CreatePen( PS_SOLID, max( 2, s / 8 ), red );
        SelectObject( dc, p2 );
        line( dc, x + q / 2, y + q / 2, x + s - q / 2, y + s - q / 2 );
        line( dc, x + s - q / 2, y + q / 2, x + q / 2, y + s - q / 2 );
        SelectObject( dc, pen ); DeleteObject( p2 );
        break;
    }
    case I_RENAME:
        SelectObject( dc, white );
        Rectangle( dc, x, y + q, x + s - 1, y + s - q );
        line( dc, x + q, y + q + 2, x + q, y + s - q - 2 );
        line( dc, x + q - 2, y + q + 2, x + q + 3, y + q + 2 );
        line( dc, x + q - 2, y + s - q - 2, x + q + 3, y + s - q - 2 );
        break;
    case I_NEWFOLDER:
    {
        HPEN p2 = CreatePen( PS_SOLID, max( 2, s / 8 ), green );
        draw_folder_shape( dc, x, y + q / 2, s * 3 / 4, yellow, dark );
        SelectObject( dc, p2 );
        line( dc, x + s - q, y + 1, x + s - q, y + q + 4 );
        line( dc, x + s - q - 3, y + q / 2 + 1, x + s - q + 3, y + q / 2 + 1 );
        SelectObject( dc, pen ); DeleteObject( p2 );
        break;
    }
    case I_NEWITEM:
        SelectObject( dc, white );
        Rectangle( dc, x + q, y, x + s - q / 2, y + s - 1 );
        line( dc, x + q + 3, y + q, x + s - q - 1, y + q );
        line( dc, x + q + 3, y + m, x + s - q - 1, y + m );
        break;
    case I_PROPS:
    {
        HBRUSH b = CreateSolidBrush( enabled ? RGB(40,140,210) : RGB(225,225,225) );

        SelectObject( dc, white );
        Rectangle( dc, x + q / 2, y, x + s - q / 2, y + s - 1 );
        line( dc, x + q, y + q, x + s - q, y + q );
        line( dc, x + q, y + m, x + s - q, y + m );
        SelectObject( dc, b );
        Ellipse( dc, x + m - q, y + s * 2 / 3 - 1, x + m + q, y + s - 1 );
        SelectObject( dc, none ); DeleteObject( b );
        break;
    }
    case I_OPEN: case I_OPENWITH:
        draw_folder_shape( dc, x, y + q / 2, s * 7 / 8, yellow, dark );
        if (id == I_OPENWITH) arrow_head( dc, x + s - q, y + s - q, 3, q / 2 + 1 );
        break;
    case I_SELALL: case I_SELNONE: case I_SELINV:
    {
        HBRUSH b = CreateSolidBrush( blue );
        HPEN p2 = CreatePen( PS_DOT, 1, blue );

        SelectObject( dc, p2 );
        Rectangle( dc, x + 1, y + 1, x + s - 1, y + s - 1 );
        if (id != I_SELNONE)
        {
            SelectObject( dc, b );
            Rectangle( dc, x + q, y + q, id == I_SELALL ? x + s - q : x + m, y + s - q );
        }
        SelectObject( dc, none ); SelectObject( dc, pen ); DeleteObject( b ); DeleteObject( p2 );
        break;
    }
    case I_DESKTOP:
        Rectangle( dc, x, y + q / 2, x + s, y + s - q );
        line( dc, x + m, y + s - q, x + m, y + s - 2 );
        line( dc, x + q, y + s - 2, x + s - q, y + s - 2 );
        arrow_head( dc, x + m, y + m + q / 2, 1, q / 2 );
        break;
    case I_WINDOW:
        SelectObject( dc, white );
        Rectangle( dc, x, y + q / 2, x + s, y + s - q / 2 );
        line( dc, x, y + q + 2, x + s, y + q + 2 );
        break;
    case I_CMD:
    {
        HBRUSH b = CreateSolidBrush( RGB(30,30,30) );
        SelectObject( dc, b );
        Rectangle( dc, x, y + q / 2, x + s, y + s - q / 2 );
        SelectObject( dc, none ); DeleteObject( b );
        { HPEN p2 = CreatePen( PS_SOLID, 1, RGB(230,230,230) ); SelectObject( dc, p2 );
          arrow_head( dc, x + q + 2, y + m, 1, 3 ); line( dc, x + m, y + s - q - 2, x + s - q, y + s - q - 2 );
          SelectObject( dc, pen ); DeleteObject( p2 ); }
        break;
    }
    case I_CLOSE:
    {
        HPEN p2 = CreatePen( PS_SOLID, max( 2, s / 8 ), red );
        SelectObject( dc, p2 );
        line( dc, x + q, y + q, x + s - q, y + s - q );
        line( dc, x + s - q, y + q, x + q, y + s - q );
        SelectObject( dc, pen ); DeleteObject( p2 );
        break;
    }
    case I_NAVPANE: case I_DETPANE:
    {
        HBRUSH b = CreateSolidBrush( blue );
        Rectangle( dc, x, y + q / 2, x + s, y + s - q / 2 );
        SelectObject( dc, b );
        if (id == I_NAVPANE) Rectangle( dc, x, y + q / 2, x + m - q / 2, y + s - q / 2 );
        else Rectangle( dc, x + m + q / 2, y + q / 2, x + s, y + s - q / 2 );
        SelectObject( dc, none ); DeleteObject( b );
        break;
    }
    case I_HIDDEN:
        Ellipse( dc, x, y + q, x + s, y + s - q );
        { HBRUSH b = CreateSolidBrush( dark ); SelectObject( dc, b ); Ellipse( dc, x + m - q / 2, y + m - q / 2, x + m + q / 2, y + m + q / 2 ); SelectObject( dc, none ); DeleteObject( b ); }
        break;
    case I_EXT:
        SelectObject( dc, white );
        Rectangle( dc, x + 1, y + q / 2, x + s - 1, y + s - q / 2 );
        line( dc, x + q, y + m, x + m - 1, y + m );
        Rectangle( dc, x + m + 1, y + m - 2, x + m + 4, y + m + 2 );
        break;
    case I_VIEW_XL: case I_VIEW_L:
        Rectangle( dc, x, y, x + m - 1, y + m - 1 ); Rectangle( dc, x + m + 1, y, x + s, y + m - 1 );
        Rectangle( dc, x, y + m + 1, x + m - 1, y + s ); Rectangle( dc, x + m + 1, y + m + 1, x + s, y + s );
        break;
    case I_VIEW_S:
    {
        int i, j;
        for (i = 0; i < 3; i++) for (j = 0; j < 3; j++)
            Rectangle( dc, x + i * (s / 3) + 1, y + j * (s / 3) + 1, x + i * (s / 3) + s / 3 - 1, y + j * (s / 3) + s / 3 - 1 );
        break;
    }
    case I_VIEW_LIST:
    {
        int i;
        for (i = 0; i < 3; i++) { Rectangle( dc, x, y + i * (s / 3) + 1, x + 3, y + i * (s / 3) + 4 ); line( dc, x + 5, y + i * (s / 3) + 2, x + s / 2 - 1, y + i * (s / 3) + 2 );
                                   Rectangle( dc, x + m + 1, y + i * (s / 3) + 1, x + m + 4, y + i * (s / 3) + 4 ); line( dc, x + m + 6, y + i * (s / 3) + 2, x + s, y + i * (s / 3) + 2 ); }
        break;
    }
    case I_VIEW_DET:
    {
        int i;
        for (i = 0; i < 4; i++) { Rectangle( dc, x, y + i * (s / 4) + 1, x + 3, y + i * (s / 4) + 3 ); line( dc, x + 5, y + i * (s / 4) + 2, x + s, y + i * (s / 4) + 2 ); }
        break;
    }
    case I_VIEW_TILE:
        Rectangle( dc, x, y + 1, x + 5, y + m - 1 ); line( dc, x + 7, y + 3, x + s, y + 3 ); line( dc, x + 7, y + m - 3, x + s, y + m - 3 );
        Rectangle( dc, x, y + m + 1, x + 5, y + s - 1 ); line( dc, x + 7, y + m + 3, x + s, y + m + 3 ); line( dc, x + 7, y + s - 3, x + s, y + s - 3 );
        break;
    case I_SORT:
        line( dc, x + q, y + 1, x + q, y + s - 2 ); arrow_head( dc, x + q, y + s - 2, 3, q / 2 + 1 );
        line( dc, x + m, y + q, x + s - 1, y + q ); line( dc, x + m, y + m, x + s - q, y + m ); line( dc, x + m, y + s - q, x + s - q * 2, y + s - q );
        break;
    case I_RIBBON:
        arrow_head( dc, x + m, y + m, 2, q );
        break;
    case I_SEARCH:
        Ellipse( dc, x, y, x + m + q / 2, y + m + q / 2 );
        { HPEN p2 = CreatePen( PS_SOLID, max( 2, s / 8 ), dark ); SelectObject( dc, p2 ); line( dc, x + m, y + m, x + s - 1, y + s - 1 ); SelectObject( dc, pen ); DeleteObject( p2 ); }
        break;
    case I_FOLDER:
        draw_folder_shape( dc, x, y, s, yellow, enabled ? RGB(200,150,40) : C_DISABLED );
        break;
    case I_PC:
        Rectangle( dc, x, y + 1, x + s, y + s * 2 / 3 );
        line( dc, x + m, y + s * 2 / 3, x + m, y + s - 3 ); line( dc, x + q, y + s - 2, x + s - q, y + s - 2 );
        break;
    case I_STAR:
    {
        static const int unit[10][2] = { {0,-1000},{224,-309},{951,-309},{363,118},{588,809},{0,382},{-588,809},{-363,118},{-951,-309},{-224,-309} };
        POINT p[10];
        int i;
        HBRUSH b = CreateSolidBrush( RGB(255,196,40) );
        for (i = 0; i < 10; i++)
        {
            p[i].x = x + m + unit[i][0] * (s / 2 - 1) / 1000;
            p[i].y = y + m + unit[i][1] * (s / 2 - 1) / 1000;
        }
        SelectObject( dc, b ); Polygon( dc, p, 10 ); SelectObject( dc, none ); DeleteObject( b );
        break;
    }
    case I_DRIVE:
        SelectObject( dc, white );
        Rectangle( dc, x, y + q, x + s, y + s - q );
        { HBRUSH b = CreateSolidBrush( green ); SelectObject( dc, b ); Rectangle( dc, x + s - q - 2, y + m + 1, x + s - q + 1, y + m + 4 ); SelectObject( dc, none ); DeleteObject( b ); }
        break;
    case I_ZIP: case I_UNZIP:
    {
        int k;

        draw_folder_shape( dc, x, y + q / 2, s * 7 / 8, yellow, dark );
        for (k = 0; k < 4; k++) Rectangle( dc, x + m - 2, y + q + k * (s / 6), x + m + 2, y + q + k * (s / 6) + s / 10 );
        if (id == I_UNZIP) { line( dc, x + s - q, y + m, x + s - q, y + s - 2 ); arrow_head( dc, x + s - q, y + s - 2, 3, q / 2 + 1 ); }
        break;
    }
    case I_UNDO:
    {
        HPEN p2 = CreatePen( PS_SOLID, max( 2, s / 10 ), blue );

        SelectObject( dc, p2 );
        Arc( dc, x + q / 2, y + q / 2, x + s - q / 2, y + s - q / 2, x + m, y + q / 2, x + s - q / 2, y + m );
        line( dc, x + m, y + q / 2 - 1, x + m - q, y + q / 2 + 1 );
        line( dc, x + m, y + q / 2 - 1, x + m - q / 2, y + q + 2 );
        SelectObject( dc, pen ); DeleteObject( p2 );
        break;
    }
    case I_OPTIONS:
    {
        int k;

        Ellipse( dc, x + q, y + q, x + s - q, y + s - q );
        for (k = 0; k < 4; k++)
        {
            static const int dx[4] = { 1, 0, -1, 0 }, dy[4] = { 0, 1, 0, -1 };
            line( dc, x + m + dx[k] * (m - q), y + m + dy[k] * (m - q), x + m + dx[k] * (m - 1), y + m + dy[k] * (m - 1) );
        }
        break;
    }
    case I_HISTORY:
        Ellipse( dc, x, y, x + s, y + s );
        line( dc, x + m, y + m, x + m, y + q ); line( dc, x + m, y + m, x + m + q, y + m );
        break;
    default: break;
    }
    SelectObject( dc, open );
    SelectObject( dc, ob );
    DeleteObject( pen );
    DeleteObject( white );
}

/* ------------------------------------------------------------------ */
/* ribbon definition                                                    */
/* ------------------------------------------------------------------ */
static struct rgroup grp_home[] =
{
    { L"Clipboard", {
        { IDM_PIN, L"Pin to Quick access", I_PIN, TRUE },
        { IDM_COPY, L"Copy", I_COPY, TRUE },
        { IDM_PASTE, L"Paste", I_PASTE, TRUE },
        { IDM_CUT, L"Cut", I_CUT },
        { IDM_COPY_PATH, L"Copy path", I_LINK },
        { IDM_PASTE_SHORTCUT, L"Paste shortcut", I_LINK } }, 6 },
    { L"Organize", {
        { IDM_MOVETO, L"Move to", I_MOVE, TRUE, TRUE },
        { IDM_COPYTO, L"Copy to", I_COPYTO, TRUE, TRUE },
        { IDM_DELETE, L"Delete", I_DELETE, TRUE, TRUE },
        { IDM_RENAME, L"Rename", I_RENAME, TRUE } }, 4 },
    { L"New", {
        { IDM_NEWFOLDER, L"New folder", I_NEWFOLDER, TRUE },
        { IDM_NEWITEM, L"New item", I_NEWITEM, FALSE, TRUE } }, 2 },
    { L"Open", {
        { IDM_PROPERTIES, L"Properties", I_PROPS, TRUE },
        { IDM_OPEN, L"Open", I_OPEN },
        { IDM_OPENWITH, L"Open with", I_OPENWITH },
        { IDM_UNDO, L"Undo", I_UNDO } }, 4 },
    { L"Select", {
        { IDM_SELALL, L"Select all", I_SELALL },
        { IDM_SELNONE, L"Select none", I_SELNONE },
        { IDM_SELINV, L"Invert selection", I_SELINV } }, 3 },
};

static struct rgroup grp_share[] =
{
    { L"Send", {
        { IDM_NEW_SHORTCUT, L"Create shortcut", I_LINK, TRUE },
        { IDM_DESKTOP_SHORTCUT, L"Desktop shortcut", I_DESKTOP, TRUE },
        { IDM_COPY_PATH, L"Copy path", I_LINK, TRUE } }, 3 },
    { L"Compress", {
        { IDM_ZIP, L"Zip", I_ZIP, TRUE },
        { IDM_UNZIP, L"Extract all", I_UNZIP, TRUE } }, 2 },
    { L"Window", {
        { IDM_NEWWINDOW, L"New window", I_WINDOW, TRUE },
        { IDM_CMD, L"Command prompt", I_CMD, TRUE } }, 2 },
};

static struct rgroup grp_view[] =
{
    { L"Panes", {
        { IDM_NAVPANE, L"Navigation pane", I_NAVPANE, TRUE, FALSE, TRUE },
        { IDM_DETAILSPANE, L"Details pane", I_DETPANE, TRUE, FALSE, TRUE } }, 2 },
    { L"Layout", {
        { IDM_VIEW_LARGE, L"Large icons", I_VIEW_L, FALSE, FALSE, TRUE },
        { IDM_VIEW_SMALL, L"Small icons", I_VIEW_S, FALSE, FALSE, TRUE },
        { IDM_VIEW_LIST, L"List", I_VIEW_LIST, FALSE, FALSE, TRUE },
        { IDM_VIEW_DETAILS, L"Details", I_VIEW_DET, FALSE, FALSE, TRUE },
        { IDM_VIEW_TILES, L"Tiles", I_VIEW_TILE, FALSE, FALSE, TRUE },
        { IDM_VIEW_XLARGE, L"Extra large", I_VIEW_XL, FALSE, FALSE, TRUE } }, 6 },
    { L"Current view", {
        { IDM_SORT, L"Sort by", I_SORT, TRUE, TRUE },
        { IDM_AUTOSIZE, L"Size all columns", I_VIEW_DET } }, 2 },
    { L"Show/hide", {
        { IDM_EXTENSIONS, L"File name extensions", I_EXT, FALSE, FALSE, TRUE },
        { IDM_HIDDEN, L"Hidden items", I_HIDDEN, FALSE, FALSE, TRUE },
        { IDM_RIBBON_TOGGLE, L"Collapse the ribbon", I_RIBBON },
        { IDM_OPTIONS, L"Options", I_OPTIONS } }, 4 },
};

static struct rgroup *tab_groups( int tab, int *count )
{
    switch (tab)
    {
    case 1: *count = ARRAY_SIZE(grp_home);  return grp_home;
    case 2: *count = ARRAY_SIZE(grp_share); return grp_share;
    case 3: *count = ARRAY_SIZE(grp_view);  return grp_view;
    }
    *count = 0;
    return NULL;
}

static HDC measure_dc;

static int text_w( const WCHAR *t, HFONT f )
{
    SIZE sz;
    HDC dc = measure_dc ? measure_dc : GetDC( main_wnd );
    HGDIOBJ old = SelectObject( dc, f );

    GetTextExtentPoint32W( dc, t, lstrlenW( t ), &sz );
    SelectObject( dc, old );
    if (!measure_dc) ReleaseDC( main_wnd, dc );
    return sz.cx;
}

/* a long caption of a big button is split in two lines at its first space */
static void split_caption( const WCHAR *label, WCHAR *l1, WCHAR *l2 )
{
    const WCHAR *sp = wcschr( label, ' ' );

    l1[0] = l2[0] = 0;
    if (sp && lstrlenW( label ) > 8)
    {
        lstrcpynW( l1, label, (int)(sp - label) + 1 );
        lstrcpyW( l2, sp + 1 );
    }
    else lstrcpyW( l1, label );
}

static int tab_height( void ) { return S(27); }
static int panel_height( void ) { return S(92); }
static int navrow_height( void ) { return S(40); }
static int status_height( void ) { return S(24); }

static void layout_rr( void )
{
    int count, g, i, x = S(6), top, ph, big_h, small_h;
    struct rgroup *grp;

    n_rr = 0;
    if (cur_tab == 0 || ribbon_collapsed || !main_wnd) return;
    if (!(grp = tab_groups( cur_tab, &count ))) return;

    measure_dc = GetDC( main_wnd );
    top = tab_height() + S(3);
    ph = panel_height() - S(6);
    big_h = ph - S(18);
    small_h = big_h / 3;

    for (g = 0; g < count; g++)
    {
        int gx0 = x, col_count = 0, col_w = 0, col_x = 0;
        BOOL in_col = FALSE;

        for (i = 0; i < grp[g].n; i++)
        {
            struct rbtn *b = &grp[g].btn[i];

            if (n_rr >= MAX_RR) break;
            if (b->big)
            {
                WCHAR l1[64], l2[64];
                int w;

                if (in_col) { x = col_x + col_w + S(2); in_col = FALSE; col_count = 0; }
                split_caption( b->label, l1, l2 );
                w = max( text_w( l1, font_ui ), text_w( l2, font_ui ) ) + S(14);
                w = max( w, S(50) );
                SetRect( &rr[n_rr].rc, x, top, x + w, top + big_h );
                rr[n_rr].id = b->id; rr[n_rr].group = g; rr[n_rr].big = TRUE; rr[n_rr].drop = b->drop;
                n_rr++;
                x += w + S(2);
            }
            else
            {
                int w = S(26) + text_w( b->label, font_ui ) + S(10) + (b->drop ? S(12) : 0);

                if (!in_col) { in_col = TRUE; col_count = 0; col_x = x; col_w = 0; }
                col_w = max( col_w, w );
                SetRect( &rr[n_rr].rc, col_x, top + col_count * small_h, col_x + w, top + (col_count + 1) * small_h );
                rr[n_rr].id = b->id; rr[n_rr].group = g; rr[n_rr].big = FALSE; rr[n_rr].drop = b->drop;
                n_rr++;
                col_count++;
                if (col_count == 3)
                {
                    int k;
                    for (k = n_rr - 3; k < n_rr; k++) rr[k].rc.right = col_x + col_w;
                    x = col_x + col_w + S(2);
                    in_col = FALSE; col_count = 0;
                }
            }
        }
        if (in_col)
        {
            int k;
            for (k = n_rr - col_count; k < n_rr; k++) rr[k].rc.right = col_x + col_w;
            x = col_x + col_w + S(2);
            in_col = FALSE;
        }
        /* remember the group's horizontal span in the first rect after the last button */
        if (n_rr < MAX_RR)
        {
            SetRect( &rr[n_rr].rc, gx0, 0, x, 0 );
            rr[n_rr].id = -1; rr[n_rr].group = g;
            n_rr++;
        }
        x += S(10);
    }
    ReleaseDC( main_wnd, measure_dc );
    measure_dc = NULL;
}

/* ------------------------------------------------------------------ */
/* state of commands                                                    */
/* ------------------------------------------------------------------ */
static BOOL clipboard_has_files( void )
{
    return IsClipboardFormatAvailable( CF_HDROP );
}

static BOOL cmd_enabled( int id )
{
    BOOL folder = cur_path[0] != 0;

    switch (id)
    {
    case IDM_COPY: case IDM_CUT: case IDM_DELETE: case IDM_MOVETO: case IDM_COPYTO:
        return sel_count > 0 && folder;
    case IDM_RENAME: return sel_count == 1 && folder;
    case IDM_OPEN: case IDM_OPENWITH: return sel_count == 1;
    case IDM_ZIP: return sel_count > 0 && folder && !in_search_results;
    case IDM_UNZIP: return sel_count == 1 && folder && selected_is_zip();
    case IDM_UNDO: return undo_count > 0;
    case IDM_PASTE: case IDM_PASTE_SHORTCUT: return folder && clipboard_has_files();
    case IDM_NEWFOLDER: case IDM_NEWITEM: return folder;
    case IDM_NEW_SHORTCUT: case IDM_DESKTOP_SHORTCUT: return sel_count > 0 || folder;
    case IDM_PIN: return folder || sel_count == 1;
    case IDM_UP: return folder;
    case IDM_BACK: return hist_pos > 0;
    case IDM_FORWARD: return hist_pos < hist_count - 1;
    }
    return TRUE;
}

static BOOL cmd_checked( int id )
{
    switch (id)
    {
    case IDM_NAVPANE: return show_nav;
    case IDM_DETAILSPANE: return show_details;
    case IDM_HIDDEN: return show_hidden;
    case IDM_EXTENSIONS: return show_ext;
    case IDM_VIEW_XLARGE: return view_mode == FMV_XLARGE;
    case IDM_VIEW_LARGE: return view_mode == FMV_LARGE;
    case IDM_VIEW_SMALL: return view_mode == FMV_SMALL;
    case IDM_VIEW_LIST: return view_mode == FMV_LIST;
    case IDM_VIEW_DETAILS: return view_mode == FMV_DETAILS;
    case IDM_VIEW_TILES: return view_mode == FMV_TILES;
    }
    return FALSE;
}

/* ------------------------------------------------------------------ */
/* painting                                                             */
/* ------------------------------------------------------------------ */
static void fill( HDC dc, const RECT *rc, COLORREF c )
{
    HBRUSH b = CreateSolidBrush( c );

    FillRect( dc, rc, b );
    DeleteObject( b );
}

static void frame( HDC dc, const RECT *rc, COLORREF c )
{
    HBRUSH b = CreateSolidBrush( c );

    FrameRect( dc, rc, b );
    DeleteObject( b );
}

static void text_out( HDC dc, const WCHAR *t, RECT *rc, UINT fmt, COLORREF c, HFONT f )
{
    HGDIOBJ old = SelectObject( dc, f );

    SetTextColor( dc, c );
    SetBkMode( dc, TRANSPARENT );
    DrawTextW( dc, t, -1, rc, fmt | DT_NOPREFIX );
    SelectObject( dc, old );
}

static const WCHAR *label_of( int id )
{
    int count, g, i;
    struct rgroup *grp;
    int t;

    for (t = 1; t <= 3; t++)
    {
        grp = tab_groups( t, &count );
        for (g = 0; g < count; g++)
            for (i = 0; i < grp[g].n; i++)
                if (grp[g].btn[i].id == id) return grp[g].btn[i].label;
    }
    return L"";
}

static int icon_of( int id )
{
    int count, g, i, t;
    struct rgroup *grp;

    for (t = 1; t <= 3; t++)
    {
        grp = tab_groups( t, &count );
        for (g = 0; g < count; g++)
            for (i = 0; i < grp[g].n; i++)
                if (grp[g].btn[i].id == id) return grp[g].btn[i].icon;
    }
    return I_NONE;
}

static void paint_ribbon( HDC dc )
{
    RECT rc;
    int i, count, th = tab_height();
    struct rgroup *grp = tab_groups( cur_tab, &count );

    fill( dc, &r_ribbon, C_WHITE );

    /* tab row */
    for (i = 0; i < 4; i++)
    {
        BOOL sel = (i == cur_tab) && !(i == 0);
        COLORREF fg = C_TEXT;
        rc = tab_rc[i];
        if (i == 0)
        {
            fill( dc, &rc, hot_rr == 1000 ? RGB(20,100,170) : C_ACCENT );
            fg = C_WHITE;
        }
        else if (sel && !ribbon_collapsed)
        {
            RECT t = rc;
            fill( dc, &t, C_RIBBON );
            { HPEN p = CreatePen( PS_SOLID, 1, C_RIBBON_LN ), o = SelectObject( dc, p );
              line( dc, t.left, t.bottom - 1, t.left, t.top ); line( dc, t.left, t.top, t.right - 1, t.top );
              line( dc, t.right - 1, t.top, t.right - 1, t.bottom );
              SelectObject( dc, o ); DeleteObject( p ); }
        }
        else if (hot_rr == 1000 + i) fill( dc, &rc, C_HOVER );
        text_out( dc, tab_names[i], &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE, fg, font_ui );
    }
    /* collapse chevron on the right */
    r_collapse.left = r_ribbon.right - S(28); r_collapse.right = r_ribbon.right - S(4);
    r_collapse.top = S(2); r_collapse.bottom = th - S(2);
    if (hot_rr == 2000) fill( dc, &r_collapse, C_HOVER );
    draw_cmd_icon( dc, I_RIBBON, r_collapse.left + S(6), r_collapse.top + S(3), S(12), TRUE );

    if (ribbon_collapsed) { SetRect( &rc, 0, th, r_ribbon.right, th + 1 ); fill( dc, &rc, C_RIBBON_LN ); return; }

    /* command strip */
    SetRect( &rc, 0, th, r_ribbon.right, r_ribbon.bottom - 1 );
    fill( dc, &rc, C_RIBBON );
    SetRect( &rc, 0, th - 1, r_ribbon.right, th );
    fill( dc, &rc, C_RIBBON_LN );
    SetRect( &rc, 0, r_ribbon.bottom - 1, r_ribbon.right, r_ribbon.bottom );
    fill( dc, &rc, C_RIBBON_LN );

    if (cur_tab == 0 || !grp) return;

    for (i = 0; i < n_rr; i++)
    {
        const struct rrect *r = &rr[i];

        if (r->id == -1)      /* group caption + separator */
        {
            RECT cap;
            HPEN p = CreatePen( PS_SOLID, 1, C_RIBBON_LN ), o;

            SetRect( &cap, r->rc.left, r_ribbon.bottom - S(21), r->rc.right, r_ribbon.bottom - S(3) );
            text_out( dc, grp[r->group].name, &cap, DT_CENTER | DT_VCENTER | DT_SINGLELINE, C_GRAY, font_small );
            o = SelectObject( dc, p );
            line( dc, r->rc.right + S(4), th + S(6), r->rc.right + S(4), r_ribbon.bottom - S(5) );
            SelectObject( dc, o ); DeleteObject( p );
        }
        else
        {
            BOOL en = cmd_enabled( r->id ), chk = cmd_checked( r->id );
            BOOL hot = hot_rr == i, down = press_rr == i && hot;
            const WCHAR *label = label_of( r->id );
            int ic = icon_of( r->id );
            RECT b = r->rc;

            if (down) fill( dc, &b, C_PRESS );
            else if (chk) { fill( dc, &b, C_HOVER ); frame( dc, &b, RGB(150,175,215) ); }
            else if (hot && en) fill( dc, &b, C_HOVER );

            if (r->big)
            {
                WCHAR l1[64], l2[64];
                RECT t;
                int isz = S(32);

                draw_cmd_icon( dc, ic, (b.left + b.right - isz) / 2, b.top + S(5), isz, en );
                split_caption( label, l1, l2 );
                SetRect( &t, b.left, b.top + S(5) + isz + S(2), b.right, b.top + S(5) + isz + S(2) + S(15) );
                text_out( dc, l1, &t, DT_CENTER | DT_SINGLELINE | DT_VCENTER, en ? C_TEXT : C_DISABLED, font_ui );
                OffsetRect( &t, 0, S(14) );
                if (l2[0]) text_out( dc, l2, &t, DT_CENTER | DT_SINGLELINE | DT_VCENTER, en ? C_TEXT : C_DISABLED, font_ui );
                if (r->drop)
                {
                    HPEN p = CreatePen( PS_SOLID, 1, en ? C_TEXT : C_DISABLED ), o = SelectObject( dc, p );
                    int ax = (b.left + b.right) / 2 + (l2[0] ? text_w( l2, font_ui ) / 2 + S(7) : 0);

                    arrow_head( dc, ax, t.top + S(6), 3, S(3) );
                    SelectObject( dc, o ); DeleteObject( p );
                }
            }
            else
            {
                RECT t;
                int isz = S(16);

                draw_cmd_icon( dc, ic, b.left + S(5), (b.top + b.bottom - isz) / 2, isz, en );
                SetRect( &t, b.left + S(26), b.top, b.right - (r->drop ? S(12) : S(2)), b.bottom );
                text_out( dc, label, &t, DT_LEFT | DT_SINGLELINE | DT_VCENTER, en ? C_TEXT : C_DISABLED, font_ui );
                if (r->drop)
                {
                    HPEN p = CreatePen( PS_SOLID, 1, en ? C_TEXT : C_DISABLED ), o = SelectObject( dc, p );
                    arrow_head( dc, b.right - S(9), (b.top + b.bottom) / 2 - S(1), 3, S(3) );
                    SelectObject( dc, o ); DeleteObject( p );
                }
            }
        }
    }
}

static void nav_button( HDC dc, const RECT *rc, int icon, BOOL en, BOOL hot )
{
    if (hot && en) fill( dc, rc, C_HOVER );
    draw_cmd_icon( dc, icon, (rc->left + rc->right) / 2 - S(8), (rc->top + rc->bottom) / 2 - S(8), S(16), en );
}

static void build_crumbs( void )
{
    WCHAR acc[MAX_PATH], tmp[MAX_PATH];
    const WCHAR *p = cur_path;
    int n = 0;

    n_crumbs = 0;
    lstrcpyW( crumbs[0].path, L"" );
    n = 1;
    if (cur_path[0])
    {
        acc[0] = 0;
        while (*p && n < (int)ARRAY_SIZE(crumbs))
        {
            const WCHAR *e = p;
            int len;

            while (*e && *e != '\\') e++;
            len = (int)(e - p);
            if (len)
            {
                lstrcpynW( tmp, p, min( len + 1, MAX_PATH ) );
                if (acc[0]) { lstrcatW( acc, L"\\" ); lstrcatW( acc, tmp ); }
                else lstrcpyW( acc, tmp );
                lstrcpyW( crumbs[n].path, acc );
                if (is_root_path( acc )) lstrcatW( crumbs[n].path, L"\\" );
                n++;
            }
            p = *e ? e + 1 : e;
        }
    }
    n_crumbs = n;
}

static const WCHAR *crumb_label( int i, WCHAR *buf )
{
    const WCHAR *p;

    if (i == 0) return L"This PC";
    p = wcsrchr( crumbs[i].path, '\\' );
    if (is_root_path( crumbs[i].path ))
    {
        lstrcpynW( buf, crumbs[i].path, 3 );
        return buf;
    }
    return p ? p + 1 : crumbs[i].path;
}

static void paint_navrow( HDC dc )
{
    RECT rc;
    int i, x, avail, w[24], total = 0, first = 0;
    WCHAR buf[MAX_PATH];

    fill( dc, &r_navrow, C_WHITE );
    nav_button( dc, &r_back, I_BACK, cmd_enabled( IDM_BACK ), hot_nav == 0 );
    nav_button( dc, &r_fwd, I_FWD, cmd_enabled( IDM_FORWARD ), hot_nav == 1 );
    nav_button( dc, &r_up, I_UP, cmd_enabled( IDM_UP ), hot_nav == 2 );

    /* address box */
    frame( dc, &r_addr, C_ADDR_LN );
    rc = r_addr; InflateRect( &rc, -1, -1 ); fill( dc, &rc, C_WHITE );
    nav_button( dc, &r_refresh, I_REFRESH, TRUE, hot_nav == 3 );
    { RECT ic = { r_addr.left + S(4), r_addr.top, r_addr.left + S(26), r_addr.bottom };
      draw_cmd_icon( dc, cur_path[0] ? I_FOLDER : I_PC, ic.left + S(3), (ic.top + ic.bottom) / 2 - S(8), S(16), TRUE ); }

    if (!editing_addr)
    {
        HGDIOBJ old = SelectObject( dc, font_ui );

        for (i = 0; i < n_crumbs; i++)
        {
            SIZE sz;
            const WCHAR *t = crumb_label( i, buf );

            GetTextExtentPoint32W( dc, t, lstrlenW( t ), &sz );
            w[i] = sz.cx + S(14) + S(14);       /* text + padding + chevron */
            total += w[i];
        }
        avail = (r_addr.right - r_addr.left) - S(26) - S(34);
        while (total > avail && first < n_crumbs - 1) total -= w[first++];

        x = r_addr.left + S(28);
        for (i = 0; i < 24; i++) SetRectEmpty( &crumbs[i].rc );
        for (i = first; i < n_crumbs; i++)
        {
            const WCHAR *t = crumb_label( i, buf );
            RECT tr;

            SetRect( &crumbs[i].rc, x, r_addr.top + 2, x + w[i], r_addr.bottom - 2 );
            if (hot_crumb == i) fill( dc, &crumbs[i].rc, C_HOVER );
            SetRect( &tr, x + S(5), r_addr.top, x + w[i] - S(14), r_addr.bottom );
            text_out( dc, t, &tr, DT_LEFT | DT_SINGLELINE | DT_VCENTER, C_TEXT, font_ui );
            { HPEN p = CreatePen( PS_SOLID, 1, C_GRAY ), o = SelectObject( dc, p );
              arrow_head( dc, x + w[i] - S(6), (r_addr.top + r_addr.bottom) / 2, 1, S(3) );
              SelectObject( dc, o ); DeleteObject( p ); }
            x += w[i];
        }
        SelectObject( dc, old );
    }

    /* search box frame */
    frame( dc, &r_searchbox, C_ADDR_LN );
    draw_cmd_icon( dc, I_SEARCH, r_searchbox.right - S(22), (r_searchbox.top + r_searchbox.bottom) / 2 - S(7), S(14), TRUE );
}

static void paint_status( HDC dc )
{
    RECT rc = r_status, t;

    fill( dc, &rc, C_WHITE );
    t = rc; t.bottom = t.top + 1;
    fill( dc, &t, C_SPLIT );
    t = rc; t.left += S(10); t.right = r_view_det.left - S(8);
    text_out( dc, status_text, &t, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS, C_GRAY, font_ui );

    if (view_mode == FMV_DETAILS) fill( dc, &r_view_det, RGB(205,232,255) );
    else if (hot_rr == 3001) fill( dc, &r_view_det, C_HOVER );
    if (view_mode == FMV_LARGE) fill( dc, &r_view_large, RGB(205,232,255) );
    else if (hot_rr == 3002) fill( dc, &r_view_large, C_HOVER );
    draw_cmd_icon( dc, I_VIEW_DET, r_view_det.left + S(4), r_view_det.top + S(4), S(14), TRUE );
    draw_cmd_icon( dc, I_VIEW_L, r_view_large.left + S(4), r_view_large.top + S(4), S(14), TRUE );
}

static void paint_main( HWND hwnd )
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint( hwnd, &ps ), mem;
    RECT cr;
    HBITMAP bmp, old;

    GetClientRect( hwnd, &cr );
    mem = CreateCompatibleDC( dc );
    bmp = CreateCompatibleBitmap( dc, cr.right, cr.bottom );
    old = SelectObject( mem, bmp );

    fill( mem, &cr, C_WHITE );
    paint_ribbon( mem );
    paint_navrow( mem );
    if (show_nav) fill( mem, &r_split_nav, C_WHITE );
    paint_status( mem );
    BitBlt( dc, 0, 0, cr.right, cr.bottom, mem, 0, 0, SRCCOPY );

    SelectObject( mem, old );
    DeleteObject( bmp );
    DeleteDC( mem );
    EndPaint( hwnd, &ps );
}

/* ------------------------------------------------------------------ */
/* folder contents                                                      */
/* ------------------------------------------------------------------ */
static BOOL in_search_results;
static WCHAR pending_select[MAX_PATH];

static void free_items( void )
{
    if (list_wnd) SendMessageW( list_wnd, LVM_SETITEMCOUNT, 0, 0 );      /* the list must not ask for freed rows */
    free( items ); free( order );
    items = NULL; order = NULL;
    n_items = cap_items = n_order = 0;
}

static struct item *add_item( void )
{
    struct item *it;

    if (n_items == cap_items)
    {
        int cap = cap_items ? cap_items * 2 : 256;
        struct item *tmp = realloc( items, cap * sizeof(*tmp) );

        if (!tmp) return NULL;
        items = tmp; cap_items = cap;
    }
    it = &items[n_items++];
    memset( it, 0, sizeof(*it) );
    it->icon = -1;
    return it;
}

static void type_text( struct item *it )
{
    const WCHAR *ext;

    if (it->attr & FILE_ATTRIBUTE_DIRECTORY) { lstrcpyW( it->label, L"File folder" ); return; }
    ext = PathFindExtensionW( it->name );
    if (!lstrcmpiW( ext, L".lnk" )) lstrcpyW( it->label, L"Shortcut" );
    else if (ext[0] && lstrlenW( ext ) < 12)
    {
        WCHAR e[16];
        lstrcpyW( e, ext + 1 );
        CharUpperW( e );
        wsprintfW( it->label, L"%s File", e );
    }
    else lstrcpyW( it->label, L"File" );
}

static void load_drives( void )
{
    DWORD mask = GetLogicalDrives();
    UINT old_mode = SetErrorMode( SEM_FAILCRITICALERRORS );
    int i;

    for (i = 0; i < 26; i++)
    {
        WCHAR root[4] = { 'A' + i, ':', '\\', 0 }, vol[64];
        UINT type;
        struct item *it;
        ULARGE_INTEGER avail, total, freeb;

        if (!(mask & (1u << i))) continue;
        if (!(it = add_item())) break;
        type = GetDriveTypeW( root );
        it->is_drive = TRUE;
        it->attr = FILE_ATTRIBUTE_DIRECTORY;
        lstrcpyW( it->name, root );
        vol[0] = 0;
        GetVolumeInformationW( root, vol, ARRAY_SIZE(vol), NULL, NULL, NULL, NULL, 0 );
        if (!vol[0])
            lstrcpyW( vol, type == DRIVE_CDROM ? L"CD Drive" : type == DRIVE_REMOTE ? L"Network Drive" :
                      type == DRIVE_REMOVABLE ? L"Removable Disk" : L"Local Disk" );
        wsprintfW( it->label, L"%s (%c:)", vol, 'A' + i );
        if (GetDiskFreeSpaceExW( root, &avail, &total, &freeb ))
        {
            it->total = total.QuadPart;
            it->free_bytes = freeb.QuadPart;
        }
    }
    SetErrorMode( old_mode );
}

static BOOL name_matches( const WCHAR *name )
{
    return !filter_text[0] || StrStrIW( name, filter_text ) != NULL;
}

static void load_folder( const WCHAR *dir )
{
    WCHAR pat[MAX_PATH];
    WIN32_FIND_DATAW fd;
    HANDLE h;

    path_join( pat, dir, L"*" );
    h = FindFirstFileExW( pat, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL, 2 /* FIND_FIRST_EX_LARGE_FETCH */ );
    if (h == INVALID_HANDLE_VALUE) h = FindFirstFileW( pat, &fd );
    if (h == INVALID_HANDLE_VALUE) return;
    do
    {
        struct item *it;

        if (!lstrcmpW( fd.cFileName, L"." ) || !lstrcmpW( fd.cFileName, L".." )) continue;
        if (!show_hidden && (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))) continue;
        if (!(it = add_item())) break;
        lstrcpynW( it->name, fd.cFileName, MAX_PATH );
        it->attr = fd.dwFileAttributes;
        it->size = ((ULONGLONG)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        it->mtime = fd.ftLastWriteTime;
        it->ctime = fd.ftCreationTime;
        type_text( it );
    } while (FindNextFileW( h, &fd ));
    FindClose( h );
}

/* recursive search (Enter in the search box): results carry their path relative to the folder */
static int search_budget;

static void search_tree( const WCHAR *base, const WCHAR *rel, int depth )
{
    WCHAR dir[MAX_PATH], pat[MAX_PATH];
    WIN32_FIND_DATAW fd;
    HANDLE h;

    if (depth > 8 || search_budget <= 0) return;
    if (rel[0]) path_join( dir, base, rel ); else lstrcpyW( dir, base );
    path_join( pat, dir, L"*" );
    h = FindFirstFileW( pat, &fd );
    if (h == INVALID_HANDLE_VALUE) return;
    do
    {
        WCHAR sub[MAX_PATH];
        struct item *it;

        if (!lstrcmpW( fd.cFileName, L"." ) || !lstrcmpW( fd.cFileName, L".." )) continue;
        if (!show_hidden && (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))) continue;
        if (rel[0]) path_join( sub, rel, fd.cFileName ); else lstrcpynW( sub, fd.cFileName, MAX_PATH );
        if (StrStrIW( fd.cFileName, filter_text ))
        {
            if (!(it = add_item())) break;
            lstrcpynW( it->name, sub, MAX_PATH );
            it->attr = fd.dwFileAttributes;
            it->size = ((ULONGLONG)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            it->mtime = fd.ftLastWriteTime;
            it->ctime = fd.ftCreationTime;
            type_text( it );
            if (--search_budget <= 0) break;
        }
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
            search_tree( base, sub, depth + 1 );
    } while (search_budget > 0 && FindNextFileW( h, &fd ));
    FindClose( h );
}

static int compare_items( const void *pa, const void *pb )
{
    const struct item *a = &items[*(const int *)pa], *b = &items[*(const int *)pb];
    int r = 0;

    if (!a->is_drive && ((a->attr ^ b->attr) & FILE_ATTRIBUTE_DIRECTORY))
        return (a->attr & FILE_ATTRIBUTE_DIRECTORY) ? -1 : 1;
    switch (sort_col)
    {
    case SORT_DATE: r = CompareFileTime( &a->mtime, &b->mtime ); break;
    case SORT_TYPE: r = lstrcmpiW( a->label, b->label ); break;
    case SORT_SIZE: r = a->size < b->size ? -1 : (a->size > b->size ? 1 : 0); break;
    }
    if (a->is_drive) r = lstrcmpiW( a->name, b->name );
    if (!r) r = natural_cmp( a->name, b->name );
    return sort_desc ? -r : r;
}

static void set_sort_arrow( void )
{
    HWND hdr = (HWND)SendMessageW( list_wnd, LVM_GETHEADER, 0, 0 );
    int i, cnt;

    if (!hdr) return;
    cnt = (int)SendMessageW( hdr, HDM_GETITEMCOUNT, 0, 0 );
    for (i = 0; i < cnt; i++)
    {
        HDITEMW hi;
        int col = cur_path[0] || in_search_results ? i : -1;

        memset( &hi, 0, sizeof(hi) );
        hi.mask = HDI_FORMAT;
        SendMessageW( hdr, HDM_GETITEMW, i, (LPARAM)&hi );
        hi.fmt &= ~(0x0400 | 0x0200);       /* HDF_SORTUP | HDF_SORTDOWN */
        if (col >= 0 && ((col == 0 && sort_col == SORT_NAME) || (col == 1 && sort_col == SORT_DATE) ||
                         (col == 2 && sort_col == SORT_TYPE) || (col == 3 && sort_col == SORT_SIZE)))
            hi.fmt |= sort_desc ? 0x0200 : 0x0400;
        SendMessageW( hdr, HDM_SETITEMW, i, (LPARAM)&hi );
    }
}

static void rebuild_order( void )
{
    int i;

    free( order );
    order = malloc( (n_items ? n_items : 1) * sizeof(int) );
    n_order = 0;
    if (!order) return;
    for (i = 0; i < n_items; i++)
        if (in_search_results || !cur_path[0] || name_matches( items[i].name )) order[n_order++] = i;
    if (n_order > 1) qsort( order, n_order, sizeof(int), compare_items );
    SendMessageW( list_wnd, LVM_SETITEMCOUNT, n_order, LVSICF_NOINVALIDATEALL | LVSICF_NOSCROLL );
    InvalidateRect( list_wnd, NULL, TRUE );
    set_sort_arrow();
    update_selection_info();
}

static void set_columns( void )
{
    static const WCHAR *const folder_cols[] = { L"Name", L"Date modified", L"Type", L"Size" };
    static const WCHAR *const pc_cols[] = { L"Name", L"Type", L"Total size", L"Free space" };
    static const int folder_w[] = { 280, 150, 130, 90 }, pc_w[] = { 260, 120, 110, 110 };
    const WCHAR *const *names = cur_path[0] || in_search_results ? folder_cols : pc_cols;
    const int *widths = cur_path[0] || in_search_results ? folder_w : pc_w;
    int i;

    while (SendMessageW( list_wnd, LVM_DELETECOLUMN, 0, 0 )) ;
    for (i = 0; i < 4; i++)
    {
        LVCOLUMNW col;

        memset( &col, 0, sizeof(col) );
        col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT | LVCF_SUBITEM;
        col.pszText = (WCHAR *)names[i];
        col.cx = S( widths[i] );
        col.iSubItem = i;
        col.fmt = i == 3 || (i >= 2 && !cur_path[0] && !in_search_results) ? LVCFMT_RIGHT : LVCFMT_LEFT;
        SendMessageW( list_wnd, LVM_INSERTCOLUMNW, i, (LPARAM)&col );
    }
}

static void apply_view( void )
{
    DWORD view = LV_VIEW_DETAILS;

    switch (view_mode)
    {
    case FMV_XLARGE: case FMV_LARGE: view = LV_VIEW_ICON; break;
    case FMV_SMALL: view = LV_VIEW_SMALLICON; break;
    case FMV_LIST: view = LV_VIEW_LIST; break;
    case FMV_TILES: view = LV_VIEW_TILE; break;
    }
    SendMessageW( list_wnd, LVM_SETVIEW, view, 0 );
    if (view == LV_VIEW_TILE)
    {
        LVTILEVIEWINFO tv;

        memset( &tv, 0, sizeof(tv) );
        tv.cbSize = sizeof(tv);
        tv.dwMask = LVTVIF_FIXEDSIZE;
        tv.dwFlags = LVTVIF_FIXEDSIZE;
        tv.sizeTile.cx = S(250); tv.sizeTile.cy = S(54);
        tv.cLines = 2;
        SendMessageW( list_wnd, LVM_SETTILEVIEWINFO, 0, (LPARAM)&tv );
    }
    if (view_mode == FMV_XLARGE) SendMessageW( list_wnd, LVM_SETICONSPACING, 0, MAKELPARAM( S(120), S(120) ) );
    else if (view_mode == FMV_LARGE) SendMessageW( list_wnd, LVM_SETICONSPACING, 0, MAKELPARAM( S(92), S(84) ) );
    InvalidateRect( list_wnd, NULL, TRUE );
}

static int sys_icon_index( const WCHAR *path, DWORD attr, BOOL real )
{
    SHFILEINFOW sfi;
    DWORD flags = SHGFI_SYSICONINDEX | SHGFI_SMALLICON;

    memset( &sfi, 0, sizeof(sfi) );
    if (!real) flags |= SHGFI_USEFILEATTRIBUTES;
    if (!SHGetFileInfoW( path, attr, &sfi, sizeof(sfi), flags )) return 0;
    return sfi.iIcon;
}

static int item_icon( int idx )
{
    struct item *it = &items[idx];

    if (it->icon < 0)
    {
        WCHAR full[MAX_PATH];
        const WCHAR *ext = PathFindExtensionW( it->name );
        BOOL real = it->is_drive || (!(it->attr & FILE_ATTRIBUTE_DIRECTORY) &&
                    (!lstrcmpiW( ext, L".exe" ) || !lstrcmpiW( ext, L".lnk" ) || !lstrcmpiW( ext, L".ico" ) ||
                     !lstrcmpiW( ext, L".dll" ) || !lstrcmpiW( ext, L".scr" ) || !lstrcmpiW( ext, L".cur" )));

        /* the system icon list is slow on Wine: folders and ordinary files get the icon of their kind once */
        static struct { WCHAR ext[16]; int icon; } kind_cache[160];
        static int n_kind, dir_kind = -1;
        int k;

        if (it->is_drive) lstrcpyW( full, it->name ); else path_join( full, cur_path, it->name );
        if (!real && (it->attr & FILE_ATTRIBUTE_DIRECTORY) && dir_kind >= 0) it->icon = dir_kind;
        else if (!real && !(it->attr & FILE_ATTRIBUTE_DIRECTORY) && lstrlenW( ext ) < 16)
        {
            for (k = 0; k < n_kind; k++) if (!lstrcmpiW( kind_cache[k].ext, ext )) break;
            if (k < n_kind) it->icon = kind_cache[k].icon;
            else
            {
                it->icon = sys_icon_index( full, it->attr, FALSE );
                if (n_kind < (int)ARRAY_SIZE(kind_cache)) { lstrcpyW( kind_cache[n_kind].ext, ext ); kind_cache[n_kind++].icon = it->icon; }
            }
        }
        else
        {
            it->icon = sys_icon_index( full, it->attr, real );
            if (!real && (it->attr & FILE_ATTRIBUTE_DIRECTORY)) dir_kind = it->icon;
        }
    }
    return it->icon;
}

/* name shown in the list: the extension is removed when "File name extensions" is off */
static void display_name( const struct item *it, WCHAR *out, int len )
{
    if (it->is_drive) { lstrcpynW( out, it->label, len ); return; }
    lstrcpynW( out, it->name, len );
    if (!show_ext && !(it->attr & FILE_ATTRIBUTE_DIRECTORY))
    {
        WCHAR *e = PathFindExtensionW( out );
        if (e && *e && e != out) *e = 0;
    }
}

static BOOL selected_path( int i, WCHAR *out )
{
    int idx;

    if (i < 0 || i >= n_order) return FALSE;
    idx = order[i];
    if (items[idx].is_drive) lstrcpyW( out, items[idx].name );
    else path_join( out, cur_path, items[idx].name );
    return TRUE;
}

static int next_selected( int from )
{
    return (int)SendMessageW( list_wnd, LVM_GETNEXTITEM, from, LVNI_SELECTED );
}

static void update_selection_info( void )
{
    int i = -1;
    int total_sel = (int)SendMessageW( list_wnd, LVM_GETSELECTEDCOUNT, 0, 0 );

    sel_count = total_sel;
    sel_bytes = 0;
    if (total_sel > 0 && total_sel < 20000)
        while ((i = next_selected( i )) >= 0)
            if (i < n_order && !(items[order[i]].attr & FILE_ATTRIBUTE_DIRECTORY)) sel_bytes += items[order[i]].size;

    if (sel_count > 0)
    {
        WCHAR sz[40];

        if (sel_bytes) { fmt_size_nice( sel_bytes, sz ); wsprintfW( status_text, L"%d item%s selected    %s", sel_count, sel_count == 1 ? L"" : L"s", sz ); }
        else wsprintfW( status_text, L"%d item%s selected", sel_count, sel_count == 1 ? L"" : L"s" );
    }
    else
        wsprintfW( status_text, L"%d item%s%s", n_order, n_order == 1 ? L"" : L"s", in_search_results ? L" found" : L"" );

    if (main_wnd) { InvalidateRect( main_wnd, &r_status, FALSE ); InvalidateRect( main_wnd, &r_ribbon, FALSE ); }
    if (details_wnd) InvalidateRect( details_wnd, NULL, FALSE );
}

static void select_by_name( const WCHAR *name )
{
    int i;

    for (i = 0; i < n_order; i++)
        if (!lstrcmpiW( items[order[i]].name, name ))
        {
            LVITEMW li;

            memset( &li, 0, sizeof(li) );
            li.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
            li.state = LVIS_SELECTED | LVIS_FOCUSED;
            SendMessageW( list_wnd, LVM_SETITEMSTATE, -1, (LPARAM)&(LVITEMW){ .stateMask = LVIS_SELECTED } );
            SendMessageW( list_wnd, LVM_SETITEMSTATE, i, (LPARAM)&li );
            SendMessageW( list_wnd, LVM_ENSUREVISIBLE, i, FALSE );
            return;
        }
}

static void reload_folder( BOOL keep_filter )
{
    WCHAR keep[MAX_PATH];
    int sel = next_selected( -1 );

    keep[0] = 0;
    if (sel >= 0 && sel < n_order) lstrcpyW( keep, items[order[sel]].name );
    free_items();
    in_search_results = FALSE;
    if (!keep_filter) filter_text[0] = 0;
    if (cur_path[0]) load_folder( cur_path ); else load_drives();
    rebuild_order();
    if (keep[0]) select_by_name( keep );
}

static void do_search( void )
{
    if (!cur_path[0] || !filter_text[0]) return;
    SetCursor( LoadCursorW( NULL, (LPCWSTR)IDC_WAIT ) );
    free_items();
    in_search_results = TRUE;
    search_budget = 4000;
    search_tree( cur_path, L"", 0 );
    set_columns();
    rebuild_order();
    SetCursor( LoadCursorW( NULL, (LPCWSTR)IDC_ARROW ) );
}

/* ------------------------------------------------------------------ */
/* navigation pane (tree)                                               */
/* ------------------------------------------------------------------ */
struct tnode { WCHAR path[MAX_PATH]; int kind; };      /* 0 quick access, 1 This PC, 2 folder, 3 pinned folder */

static HTREEITEM tn_quick, tn_pc;
static BOOL tree_syncing;
#define MAX_PINS 16

static struct tnode *new_tnode( const WCHAR *path, int kind )
{
    struct tnode *n = calloc( 1, sizeof(*n) );

    if (n) { lstrcpynW( n->path, path, MAX_PATH ); n->kind = kind; }
    return n;
}

static HTREEITEM tree_add( HTREEITEM parent, const WCHAR *text, const WCHAR *path, int kind, int image, BOOL children )
{
    TVINSERTSTRUCTW is;
    struct tnode *n = new_tnode( path, kind );

    memset( &is, 0, sizeof(is) );
    is.hParent = parent;
    is.hInsertAfter = TVI_LAST;
    is.item.mask = TVIF_TEXT | TVIF_IMAGE | TVIF_SELECTEDIMAGE | TVIF_PARAM | TVIF_CHILDREN;
    is.item.pszText = (WCHAR *)text;
    is.item.iImage = is.item.iSelectedImage = image;
    is.item.lParam = (LPARAM)n;
    is.item.cChildren = children ? 1 : 0;
    return (HTREEITEM)SendMessageW( tree_wnd, TVM_INSERTITEMW, 0, (LPARAM)&is );
}

static struct tnode *tree_node( HTREEITEM h )
{
    TVITEMW ti;

    memset( &ti, 0, sizeof(ti) );
    ti.mask = TVIF_PARAM;
    ti.hItem = h;
    if (!SendMessageW( tree_wnd, TVM_GETITEMW, 0, (LPARAM)&ti )) return NULL;
    return (struct tnode *)ti.lParam;
}

static BOOL pin_get( int i, WCHAR *out )
{
    WCHAR name[16];
    HKEY k;
    DWORD type, size = MAX_PATH * sizeof(WCHAR);
    BOOL ok = FALSE;

    wsprintfW( name, L"Pin%d", i );
    if (RegOpenKeyExW( HKEY_CURRENT_USER, FM_KEY, 0, KEY_READ, &k )) return FALSE;
    if (!RegQueryValueExW( k, name, NULL, &type, (BYTE *)out, &size ) && type == REG_SZ && out[0]) ok = TRUE;
    RegCloseKey( k );
    return ok;
}

static void pin_set( int i, const WCHAR *path )
{
    WCHAR name[16];
    HKEY k;

    wsprintfW( name, L"Pin%d", i );
    if (RegCreateKeyExW( HKEY_CURRENT_USER, FM_KEY, 0, NULL, 0, KEY_WRITE, NULL, &k, NULL )) return;
    if (path && path[0]) RegSetValueExW( k, name, 0, REG_SZ, (const BYTE *)path, (lstrlenW( path ) + 1) * sizeof(WCHAR) );
    else RegDeleteValueW( k, name );
    RegCloseKey( k );
}

static BOOL pin_add_path( const WCHAR *path )
{
    WCHAR tmp[MAX_PATH];
    int i, free_slot = -1;

    for (i = 0; i < MAX_PINS; i++)
    {
        if (pin_get( i, tmp )) { if (!lstrcmpiW( tmp, path )) return TRUE; }
        else if (free_slot < 0) free_slot = i;
    }
    if (free_slot < 0) return FALSE;
    pin_set( free_slot, path );
    return TRUE;
}

static void pin_remove_path( const WCHAR *path )
{
    WCHAR tmp[MAX_PATH];
    int i;

    for (i = 0; i < MAX_PINS; i++)
        if (pin_get( i, tmp ) && !lstrcmpiW( tmp, path )) pin_set( i, NULL );
}

static int folder_icon, pc_icon, star_icon;

static void special_folder( int csidl, WCHAR *out )
{
    out[0] = 0;
    if (FAILED( SHGetFolderPathW( NULL, csidl, NULL, 0, out ) )) out[0] = 0;
    else if (GetFileAttributesW( out ) == INVALID_FILE_ATTRIBUTES) out[0] = 0;
}

static void fill_quick_access( void )
{
    static const struct { int csidl; const WCHAR *name; } defs[] = {
        { CSIDL_DESKTOPDIRECTORY, L"Desktop" }, { CSIDL_PERSONAL, L"Documents" },
        { CSIDL_MYPICTURES, L"Pictures" }, { CSIDL_MYMUSIC, L"Music" }, { CSIDL_MYVIDEO, L"Videos" } };
    WCHAR p[MAX_PATH];
    int i;
    HTREEITEM child;

    while ((child = (HTREEITEM)SendMessageW( tree_wnd, TVM_GETNEXTITEM, TVGN_CHILD, (LPARAM)tn_quick )))
    {
        free( tree_node( child ) );
        SendMessageW( tree_wnd, TVM_DELETEITEM, 0, (LPARAM)child );
    }
    for (i = 0; i < (int)ARRAY_SIZE(defs); i++)
    {
        special_folder( defs[i].csidl, p );
        if (p[0]) tree_add( tn_quick, defs[i].name, p, 2, sys_icon_index( p, FILE_ATTRIBUTE_DIRECTORY, FALSE ), TRUE );
    }
    for (i = 0; i < MAX_PINS; i++)
        if (pin_get( i, p ) && GetFileAttributesW( p ) != INVALID_FILE_ATTRIBUTES)
        {
            const WCHAR *nm = PathFindFileNameW( p );
            tree_add( tn_quick, nm && nm[0] ? nm : p, p, 3, sys_icon_index( p, FILE_ATTRIBUTE_DIRECTORY, FALSE ), TRUE );
        }
    SendMessageW( tree_wnd, TVM_EXPAND, TVE_EXPAND, (LPARAM)tn_quick );
}

static void fill_pc_drives( void )
{
    DWORD mask = GetLogicalDrives();
    int i;
    UINT old_mode = SetErrorMode( SEM_FAILCRITICALERRORS );

    for (i = 0; i < 26; i++)
    {
        WCHAR root[4] = { 'A' + i, ':', '\\', 0 }, label[80], vol[64];

        if (!(mask & (1u << i))) continue;
        vol[0] = 0;
        GetVolumeInformationW( root, vol, ARRAY_SIZE(vol), NULL, NULL, NULL, NULL, 0 );
        if (!vol[0]) lstrcpyW( vol, L"Local Disk" );
        wsprintfW( label, L"%s (%c:)", vol, 'A' + i );
        tree_add( tn_pc, label, root, 2, sys_icon_index( root, 0, TRUE ), TRUE );
    }
    SetErrorMode( old_mode );
}

static void fill_subfolders( HTREEITEM parent )
{
    struct tnode *n = tree_node( parent );
    WCHAR pat[MAX_PATH];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    int count = 0;
    TVITEMW ti;

    if (!n) return;
    path_join( pat, n->path, L"*" );
    h = FindFirstFileW( pat, &fd );
    if (h != INVALID_HANDLE_VALUE)
    {
        do
        {
            WCHAR full[MAX_PATH];

            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
            if (!lstrcmpW( fd.cFileName, L"." ) || !lstrcmpW( fd.cFileName, L".." )) continue;
            if (!show_hidden && (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))) continue;
            path_join( full, n->path, fd.cFileName );
            tree_add( parent, fd.cFileName, full, 2, folder_icon, TRUE );
            count++;
        } while (FindNextFileW( h, &fd ) && count < 5000);
        FindClose( h );
    }
    memset( &ti, 0, sizeof(ti) );
    ti.mask = TVIF_CHILDREN;
    ti.hItem = parent;
    ti.cChildren = count ? 1 : 0;
    SendMessageW( tree_wnd, TVM_SETITEMW, 0, (LPARAM)&ti );
    SendMessageW( tree_wnd, TVM_SORTCHILDREN, 0, (LPARAM)parent );
}

static BOOL tree_populated( HTREEITEM h )
{
    TVITEMW ti;

    memset( &ti, 0, sizeof(ti) );
    ti.mask = TVIF_STATE;
    ti.hItem = h;
    ti.stateMask = TVIS_EXPANDEDONCE;
    SendMessageW( tree_wnd, TVM_GETITEMW, 0, (LPARAM)&ti );
    return (ti.state & TVIS_EXPANDEDONCE) != 0;
}

static HTREEITEM tree_find_child( HTREEITEM parent, const WCHAR *path )
{
    HTREEITEM c = (HTREEITEM)SendMessageW( tree_wnd, TVM_GETNEXTITEM, TVGN_CHILD, (LPARAM)parent );

    while (c)
    {
        struct tnode *n = tree_node( c );
        if (n && !lstrcmpiW( n->path, path )) return c;
        c = (HTREEITEM)SendMessageW( tree_wnd, TVM_GETNEXTITEM, TVGN_NEXT, (LPARAM)c );
    }
    return NULL;
}

/* selects (and unfolds the way to) the current folder in the tree */
static void tree_sync( void )
{
    HTREEITEM h;
    WCHAR acc[MAX_PATH];
    const WCHAR *p = cur_path;

    if (!tree_wnd || !show_nav) return;
    tree_syncing = TRUE;
    if (!cur_path[0]) { SendMessageW( tree_wnd, TVM_SELECTITEM, TVGN_CARET, (LPARAM)tn_pc ); goto done; }

    SendMessageW( tree_wnd, TVM_EXPAND, TVE_EXPAND, (LPARAM)tn_pc );
    h = tn_pc;
    acc[0] = 0;
    while (*p && h)
    {
        const WCHAR *e = p;
        WCHAR comp[MAX_PATH], want[MAX_PATH];
        int len;

        while (*e && *e != '\\') e++;
        len = (int)(e - p);
        if (len)
        {
            lstrcpynW( comp, p, min( len + 1, MAX_PATH ) );
            if (acc[0]) { lstrcatW( acc, L"\\" ); lstrcatW( acc, comp ); } else lstrcpyW( acc, comp );
            lstrcpyW( want, acc );
            if (is_root_path( want )) lstrcatW( want, L"\\" );
            if (!tree_populated( h )) SendMessageW( tree_wnd, TVM_EXPAND, TVE_EXPAND, (LPARAM)h );
            h = tree_find_child( h, want );
            if (h && *e) SendMessageW( tree_wnd, TVM_EXPAND, TVE_EXPAND, (LPARAM)h );
        }
        p = *e ? e + 1 : e;
    }
    if (h) SendMessageW( tree_wnd, TVM_SELECTITEM, TVGN_CARET, (LPARAM)h );
done:
    tree_syncing = FALSE;
}

static void init_tree( void )
{
    SHFILEINFOW sfi;
    LPITEMIDLIST pidl;

    folder_icon = sys_icon_index( L"C:\\x", FILE_ATTRIBUTE_DIRECTORY, FALSE );
    pc_icon = folder_icon;
    star_icon = folder_icon;
    if (SUCCEEDED( SHGetSpecialFolderLocation( NULL, CSIDL_DRIVES, &pidl ) ))
    {
        memset( &sfi, 0, sizeof(sfi) );
        if (SHGetFileInfoW( (LPCWSTR)pidl, 0, &sfi, sizeof(sfi), SHGFI_PIDL | SHGFI_SYSICONINDEX | SHGFI_SMALLICON )) pc_icon = sfi.iIcon;
        CoTaskMemFree( pidl );
    }
    tn_quick = tree_add( NULL, L"Quick access", L"", 0, star_icon, TRUE );
    tn_pc = tree_add( NULL, L"This PC", L"", 1, pc_icon, TRUE );
    fill_quick_access();
    fill_pc_drives();
    SendMessageW( tree_wnd, TVM_EXPAND, TVE_EXPAND, (LPARAM)tn_pc );
}

/* ------------------------------------------------------------------ */
/* details pane: big icon + properties of the selected item             */
/* ------------------------------------------------------------------ */
static HICON det_icon;
static WCHAR det_icon_key[MAX_PATH];

static void details_row( HDC dc, RECT *rc, const WCHAR *label, const WCHAR *value )
{
    RECT t = *rc;
    int h;

    if (!value || !value[0]) return;
    t.bottom = t.top + S(15);
    text_out( dc, label, &t, DT_LEFT | DT_SINGLELINE, C_GRAY, font_small );
    t.top = t.bottom; t.bottom = t.top + S(60);
    { RECT m = t; HGDIOBJ o = SelectObject( dc, font_ui );
      DrawTextW( dc, value, -1, &m, DT_WORDBREAK | DT_CALCRECT | DT_NOPREFIX | DT_EDITCONTROL );
      h = min( m.bottom - m.top, S(60) ); SelectObject( dc, o ); }
    t.bottom = t.top + h;
    text_out( dc, value, &t, DT_LEFT | DT_WORDBREAK | DT_END_ELLIPSIS | DT_EDITCONTROL, C_TEXT, font_ui );
    rc->top = t.bottom + S(9);
}

static void paint_details( HWND hwnd )
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint( hwnd, &ps );
    RECT cr, rc, t;
    WCHAR path[MAX_PATH], tmp[160], tmp2[80];
    const struct item *it = NULL;
    int sel = sel_count == 1 ? next_selected( -1 ) : -1;
    BOOL multi = sel_count > 1;

    GetClientRect( hwnd, &cr );
    fill( dc, &cr, C_WHITE );
    { RECT l = cr; l.right = 1; fill( dc, &l, C_SPLIT ); }

    path[0] = 0;
    if (sel >= 0 && sel < n_order) { it = &items[order[sel]]; selected_path( sel, path ); }
    else if (!multi) lstrcpyW( path, cur_path );

    rc = cr; InflateRect( &rc, -S(14), -S(14) );

    if (multi)
    {
        t = rc; t.bottom = t.top + S(60);
        draw_cmd_icon( dc, I_FOLDER, (cr.right - S(48)) / 2, rc.top, S(48), TRUE );
        rc.top += S(66);
        wsprintfW( tmp, L"%d items selected", sel_count );
        t = rc; t.bottom = t.top + S(24);
        text_out( dc, tmp, &t, DT_CENTER | DT_SINGLELINE, C_TEXT, font_bold );
        rc.top = t.bottom + S(12);
        if (sel_bytes) { fmt_size_nice( sel_bytes, tmp2 ); details_row( dc, &rc, L"Total size", tmp2 ); }
        details_row( dc, &rc, L"Location", cur_path[0] ? cur_path : L"This PC" );
    }
    else
    {
        HICON ic = NULL;

        if (path[0])
        {
            if (lstrcmpiW( det_icon_key, path ) || !det_icon)
            {
                if (det_icon) DestroyIcon( det_icon );
                det_icon = ui_file_icon( path, TRUE );
                lstrcpyW( det_icon_key, path );
            }
            ic = det_icon;
        }
        if (ic) DrawIconEx( dc, (cr.right - S(64)) / 2, rc.top, ic, S(64), S(64), 0, NULL, DI_NORMAL );
        else draw_cmd_icon( dc, cur_path[0] ? I_FOLDER : I_PC, (cr.right - S(48)) / 2, rc.top + S(8), S(48), TRUE );
        rc.top += S(76);

        if (it) display_name( it, tmp, ARRAY_SIZE(tmp) );
        else if (cur_path[0]) lstrcpynW( tmp, PathFindFileNameW( cur_path ), ARRAY_SIZE(tmp) );
        else lstrcpyW( tmp, L"This PC" );
        if (!tmp[0]) lstrcpyW( tmp, cur_path );
        t = rc; t.bottom = t.top + S(40);
        text_out( dc, tmp, &t, DT_CENTER | DT_WORDBREAK | DT_END_ELLIPSIS | DT_NOPREFIX, C_TEXT, font_bold );
        rc.top = t.bottom + S(4);
        if (it) text_out( dc, it->label, &(RECT){ rc.left, rc.top, rc.right, rc.top + S(18) }, DT_CENTER | DT_SINGLELINE | DT_END_ELLIPSIS, C_GRAY, font_ui );
        else text_out( dc, cur_path[0] ? L"File folder" : L"System folder", &(RECT){ rc.left, rc.top, rc.right, rc.top + S(18) }, DT_CENTER | DT_SINGLELINE, C_GRAY, font_ui );
        rc.top += S(30);

        if (it && it->is_drive)
        {
            fmt_size_nice( it->total, tmp ); details_row( dc, &rc, L"Total size", tmp );
            fmt_size_nice( it->free_bytes, tmp ); details_row( dc, &rc, L"Free space", tmp );
            if (it->total)
            {
                RECT bar = { rc.left, rc.top, rc.right, rc.top + S(10) }, used = bar;
                fill( dc, &bar, RGB(230,230,230) );
                used.right = bar.left + (int)((bar.right - bar.left) * (double)(it->total - it->free_bytes) / (double)it->total);
                fill( dc, &used, C_ACCENT );
            }
        }
        else if (it)
        {
            if (!(it->attr & FILE_ATTRIBUTE_DIRECTORY)) { fmt_size_nice( it->size, tmp ); details_row( dc, &rc, L"Size", tmp ); }
            fmt_time( &it->mtime, tmp, ARRAY_SIZE(tmp) ); details_row( dc, &rc, L"Date modified", tmp );
            fmt_time( &it->ctime, tmp, ARRAY_SIZE(tmp) ); details_row( dc, &rc, L"Date created", tmp );
            tmp[0] = 0;
            if (it->attr & FILE_ATTRIBUTE_READONLY) lstrcatW( tmp, L"Read-only  " );
            if (it->attr & FILE_ATTRIBUTE_HIDDEN) lstrcatW( tmp, L"Hidden  " );
            if (it->attr & FILE_ATTRIBUTE_SYSTEM) lstrcatW( tmp, L"System  " );
            if (it->attr & FILE_ATTRIBUTE_ARCHIVE) lstrcatW( tmp, L"Archive" );
            details_row( dc, &rc, L"Attributes", tmp );
            details_row( dc, &rc, L"Location", cur_path );
        }
        else if (cur_path[0])
        {
            wsprintfW( tmp, L"%d item%s", n_order, n_order == 1 ? L"" : L"s" );
            details_row( dc, &rc, L"Items", tmp );
            details_row( dc, &rc, L"Location", cur_path );
        }
        else
        {
            wsprintfW( tmp, L"%d drive%s", n_order, n_order == 1 ? L"" : L"s" );
            details_row( dc, &rc, L"Contains", tmp );
        }
    }
    EndPaint( hwnd, &ps );
}

static LRESULT CALLBACK details_proc( HWND hwnd, UINT msg, WPARAM wp, LPARAM lp )
{
    switch (msg)
    {
    case WM_PAINT: paint_details( hwnd ); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_DESTROY: if (det_icon) { DestroyIcon( det_icon ); det_icon = NULL; } break;
    }
    return DefWindowProcW( hwnd, msg, wp, lp );
}

/* ------------------------------------------------------------------ */
/* file operations                                                      */
/* ------------------------------------------------------------------ */
static WCHAR *selected_list( int *count )          /* double-NUL list of full paths */
{
    int i = -1, n = 0, total = 2;
    WCHAR *buf, *p;
    WCHAR path[MAX_PATH];

    while ((i = next_selected( i )) >= 0)
        if (selected_path( i, path )) { total += lstrlenW( path ) + 1; n++; }
    if (count) *count = n;
    if (!n || !(buf = malloc( total * sizeof(WCHAR) ))) return NULL;
    p = buf;
    i = -1;
    while ((i = next_selected( i )) >= 0)
        if (selected_path( i, path )) { lstrcpyW( p, path ); p += lstrlenW( path ) + 1; }
    *p = 0;
    return buf;
}

static void set_clipboard_files( BOOL cut )
{
    int n = 0, len = 0;
    WCHAR *list = selected_list( &n ), *p;
    HGLOBAL g, ge;
    DROPFILES *df;
    DWORD *eff;

    if (!list) return;
    for (p = list; *p; p += lstrlenW( p ) + 1) len += lstrlenW( p ) + 1;
    g = GlobalAlloc( GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPFILES) + (len + 1) * sizeof(WCHAR) );
    ge = GlobalAlloc( GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DWORD) );
    if (g && ge && OpenClipboard( main_wnd ))
    {
        df = GlobalLock( g );
        df->pFiles = sizeof(DROPFILES);
        df->fWide = TRUE;
        memcpy( (BYTE *)df + sizeof(DROPFILES), list, (len + 1) * sizeof(WCHAR) );
        GlobalUnlock( g );
        eff = GlobalLock( ge );
        *eff = cut ? 2 : 1;                         /* DROPEFFECT_MOVE / DROPEFFECT_COPY */
        GlobalUnlock( ge );
        EmptyClipboard();
        SetClipboardData( CF_HDROP, g );
        if (cf_dropeffect) SetClipboardData( cf_dropeffect, ge ); else GlobalFree( ge );
        CloseClipboard();
        clip_cut_active = cut;
    }
    else { if (g) GlobalFree( g ); if (ge) GlobalFree( ge ); }
    free( list );
    InvalidateRect( main_wnd, &r_ribbon, FALSE );
}

static void report_failure( const WCHAR *what, int code )
{
    WCHAR msg[200];

    wsprintfW( msg, L"%s did not finish (error 0x%X).", what, code );
    MessageBoxW( main_wnd, msg, L"File Explorer", MB_OK | MB_ICONWARNING );
}

static BOOL shell_op( UINT func, const WCHAR *from, const WCHAR *to, FILEOP_FLAGS flags, const WCHAR *what )
{
    SHFILEOPSTRUCTW op;
    int rc;

    memset( &op, 0, sizeof(op) );
    op.hwnd = main_wnd;
    op.wFunc = func;
    op.pFrom = from;
    op.pTo = to;
    op.fFlags = flags;
    rc = SHFileOperationW( &op );
    if (rc && !op.fAnyOperationsAborted) { report_failure( what, rc ); return FALSE; }
    return !rc && !op.fAnyOperationsAborted;
}

static void do_paste( void )
{
    HANDLE h;
    BOOL move = FALSE;
    WCHAR *from = NULL, to[MAX_PATH + 2];
    int len = 0;

    if (!cur_path[0] || !OpenClipboard( main_wnd )) return;
    if (cf_dropeffect && (h = GetClipboardData( cf_dropeffect )))
    {
        DWORD *eff = GlobalLock( h );
        if (eff) { move = (*eff & 2) != 0 && !(*eff & 1); GlobalUnlock( h ); }
    }
    if ((h = GetClipboardData( CF_HDROP )))
    {
        UINT n = DragQueryFileW( h, 0xFFFFFFFF, NULL, 0 ), i;
        WCHAR f[MAX_PATH];

        from = malloc( (n * (MAX_PATH + 1) + 2) * sizeof(WCHAR) );
        if (from)
        {
            WCHAR *p = from;
            for (i = 0; i < n; i++)
            {
                DragQueryFileW( h, i, f, MAX_PATH );
                lstrcpyW( p, f ); p += lstrlenW( f ) + 1; len++;
            }
            *p = 0;
        }
    }
    CloseClipboard();
    if (!from || !len) { free( from ); return; }

    memset( to, 0, sizeof(to) );
    lstrcpynW( to, cur_path, MAX_PATH );
    {
        BOOL clean = transfer_clean( from, cur_path );

        if (shell_op( move ? FO_MOVE : FO_COPY, from, to, FOF_RENAMEONCOLLISION | FOF_ALLOWUNDO, move ? L"Moving" : L"Copying" ))
        {
            if (clean) undo_transfer( move, from, cur_path );
            if (move)
            {
                if (OpenClipboard( main_wnd )) { EmptyClipboard(); CloseClipboard(); }
                clip_cut_active = FALSE;
            }
        }
    }
    free( from );
    reload_folder( TRUE );
}

static void do_delete( BOOL permanent )
{
    WCHAR *list = selected_list( NULL );

    if (!list) return;
    if (!shell_op( FO_DELETE, list, NULL, permanent ? 0 : FOF_ALLOWUNDO, L"Deleting" ) && !permanent)
    {
        /* Recycle Bin not usable for this location: offer permanent deletion */
        if (GetKeyState( VK_ESCAPE ) >= 0 &&
            MessageBoxW( main_wnd, L"These items cannot be moved to the Recycle Bin. Delete them permanently?",
                         L"Delete", MB_YESNO | MB_ICONQUESTION ) == IDYES)
            shell_op( FO_DELETE, list, NULL, 0, L"Deleting" );
    }
    free( list );
    reload_folder( TRUE );
}

static void unique_name( const WCHAR *dir, const WCHAR *base, const WCHAR *ext, WCHAR *out )
{
    int i;
    WCHAR cand[MAX_PATH], full[MAX_PATH];

    for (i = 1; i < 1000; i++)
    {
        if (i == 1) wsprintfW( cand, L"%s%s", base, ext ); else wsprintfW( cand, L"%s (%d)%s", base, i, ext );
        path_join( full, dir, cand );
        if (GetFileAttributesW( full ) == INVALID_FILE_ATTRIBUTES) break;
    }
    lstrcpyW( out, cand );
}

static void start_rename_of( const WCHAR *name )
{
    int i;

    for (i = 0; i < n_order; i++)
        if (!lstrcmpiW( items[order[i]].name, name ))
        {
            select_by_name( name );
            SetFocus( list_wnd );
            SendMessageW( list_wnd, LVM_EDITLABELW, i, 0 );
            return;
        }
}

static void fm_new_folder( void )
{
    WCHAR name[MAX_PATH], full[MAX_PATH];

    if (!cur_path[0]) return;
    unique_name( cur_path, L"New folder", L"", name );
    path_join( full, cur_path, name );
    if (!CreateDirectoryW( full, NULL )) { report_failure( L"Creating the folder", GetLastError() ); return; }
    undo_create( full );
    reload_folder( FALSE );
    start_rename_of( name );
}

static void new_text_file( void )
{
    WCHAR name[MAX_PATH], full[MAX_PATH];
    HANDLE h;

    if (!cur_path[0]) return;
    unique_name( cur_path, L"New Text Document", L".txt", name );
    path_join( full, cur_path, name );
    h = CreateFileW( full, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL );
    if (h == INVALID_HANDLE_VALUE) { report_failure( L"Creating the file", GetLastError() ); return; }
    CloseHandle( h );
    undo_create( full );
    reload_folder( FALSE );
    start_rename_of( name );
}

static BOOL make_link( const WCHAR *target, const WCHAR *lnk )
{
    IShellLinkW *link = NULL;
    IPersistFile *pf = NULL;
    HRESULT hr;
    BOOL ok = FALSE;
    WCHAR dir[MAX_PATH];

    hr = CoCreateInstance( &CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&link );
    if (FAILED( hr )) return FALSE;
    IShellLinkW_SetPath( link, target );
    lstrcpyW( dir, target );
    PathRemoveFileSpecW( dir );
    if (dir[0]) IShellLinkW_SetWorkingDirectory( link, dir );
    if (SUCCEEDED( IShellLinkW_QueryInterface( link, &IID_IPersistFile, (void **)&pf ) ))
    {
        ok = SUCCEEDED( IPersistFile_Save( pf, lnk, TRUE ) );
        IPersistFile_Release( pf );
    }
    IShellLinkW_Release( link );
    return ok;
}

/* shortcut(s) to the selected items (or to the open folder) in `dest_dir` */
static void create_shortcuts( const WCHAR *dest_dir )
{
    int i = -1, made = 0;
    WCHAR path[MAX_PATH], base[MAX_PATH], name[MAX_PATH], lnk[MAX_PATH];

    while ((i = next_selected( i )) >= 0)
        if (selected_path( i, path ))
        {
            lstrcpyW( base, items[order[i]].is_drive ? items[order[i]].label : items[order[i]].name );
            PathRemoveExtensionW( base );
            wsprintfW( name, L"%s - Shortcut", base );
            unique_name( dest_dir, name, L".lnk", base );
            path_join( lnk, dest_dir, base );
            if (make_link( path, lnk )) made++;
        }
    if (!made && cur_path[0])
    {
        lstrcpyW( base, PathFindFileNameW( cur_path ) );
        wsprintfW( name, L"%s - Shortcut", base[0] ? base : L"Folder" );
        unique_name( dest_dir, name, L".lnk", base );
        path_join( lnk, dest_dir, base );
        if (make_link( cur_path, lnk )) made++;
    }
    if (!made) report_failure( L"Creating the shortcut", GetLastError() );
}

static void paste_shortcut( void )
{
    HANDLE h;
    WCHAR f[MAX_PATH], base[MAX_PATH], name[MAX_PATH], lnk[MAX_PATH];

    if (!cur_path[0] || !OpenClipboard( main_wnd )) return;
    if ((h = GetClipboardData( CF_HDROP )))
    {
        UINT n = DragQueryFileW( h, 0xFFFFFFFF, NULL, 0 ), i;

        for (i = 0; i < n; i++)
        {
            DragQueryFileW( h, i, f, MAX_PATH );
            lstrcpyW( base, PathFindFileNameW( f ) );
            PathRemoveExtensionW( base );
            wsprintfW( name, L"%s - Shortcut", base );
            unique_name( cur_path, name, L".lnk", base );
            path_join( lnk, cur_path, base );
            make_link( f, lnk );
        }
    }
    CloseClipboard();
    reload_folder( TRUE );
}

static void new_shortcut_dialog( void )
{
    static const WCHAR filter[] = L"All files (*.*)\0*.*\0\0";
    WCHAR target[MAX_PATH], base[MAX_PATH], name[MAX_PATH], lnk[MAX_PATH];

    if (!cur_path[0]) return;
    if (!ui_browse_file( main_wnd, target, ARRAY_SIZE(target), filter )) return;
    lstrcpyW( base, PathFindFileNameW( target ) );
    PathRemoveExtensionW( base );
    wsprintfW( name, L"%s - Shortcut", base );
    unique_name( cur_path, name, L".lnk", base );
    path_join( lnk, cur_path, base );
    if (!make_link( target, lnk )) report_failure( L"Creating the shortcut", GetLastError() );
    reload_folder( TRUE );
}

static void copy_text( const WCHAR *text )
{
    HGLOBAL g = GlobalAlloc( GMEM_MOVEABLE, (lstrlenW( text ) + 1) * sizeof(WCHAR) );

    if (!g) return;
    lstrcpyW( GlobalLock( g ), text );
    GlobalUnlock( g );
    if (OpenClipboard( main_wnd )) { EmptyClipboard(); SetClipboardData( CF_UNICODETEXT, g ); CloseClipboard(); }
    else GlobalFree( g );
}

static void copy_path( void )
{
    int i = next_selected( -1 );
    WCHAR path[MAX_PATH + 2];

    if (i >= 0 && selected_path( i, path + 1 ))
    {
        path[0] = '"';
        lstrcatW( path, L"\"" );
        copy_text( path );
    }
    else if (cur_path[0]) copy_text( cur_path );
}

static void show_properties( void )
{
    SHELLEXECUTEINFOW sei;
    WCHAR path[MAX_PATH];
    int i = next_selected( -1 );

    if (i < 0 || !selected_path( i, path )) lstrcpyW( path, cur_path );
    if (!path[0]) return;
    memset( &sei, 0, sizeof(sei) );
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_INVOKEIDLIST | SEE_MASK_NOASYNC;
    sei.hwnd = main_wnd;
    sei.lpVerb = L"properties";
    sei.lpFile = path;
    sei.nShow = SW_SHOWNORMAL;
    ShellExecuteExW( &sei );
}

static void open_item( int i )
{
    WCHAR path[MAX_PATH];
    int idx;

    if (i < 0 || i >= n_order || !selected_path( i, path )) return;
    idx = order[i];
    if (items[idx].attr & FILE_ATTRIBUTE_DIRECTORY)
    {
        filter_text[0] = 0;
        SetWindowTextW( search_edit, L"" );
        navigate( path, TRUE );
    }
    else
    {
        WCHAR dir[MAX_PATH];

        lstrcpyW( dir, path );
        PathRemoveFileSpecW( dir );
        if ((INT_PTR)ShellExecuteW( main_wnd, NULL, path, NULL, dir, SW_SHOWNORMAL ) <= 32)
            MessageBoxW( main_wnd, L"Windows cannot open this file.", L"File Explorer", MB_OK | MB_ICONINFORMATION );
    }
}

static void open_with( void )
{
    WCHAR path[MAX_PATH];
    int i = next_selected( -1 );

    if (i >= 0 && selected_path( i, path ))
        ShellExecuteW( main_wnd, L"openas", path, NULL, NULL, SW_SHOWNORMAL );
}

static void spawn_self( const WCHAR *args )
{
    WCHAR exe[MAX_PATH], cmd[2 * MAX_PATH + 16];
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;

    GetModuleFileNameW( NULL, exe, ARRAY_SIZE(exe) );
    wsprintfW( cmd, L"\"%s\" %s", exe, args );
    memset( &si, 0, sizeof(si) );
    si.cb = sizeof(si);
    if (CreateProcessW( exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi ))
    { CloseHandle( pi.hThread ); CloseHandle( pi.hProcess ); }
}

static void open_command_prompt( void )
{
    WCHAR dir[MAX_PATH];

    lstrcpyW( dir, cur_path[0] ? cur_path : L"C:\\" );
    ShellExecuteW( main_wnd, L"open", L"cmd.exe", NULL, dir, SW_SHOWNORMAL );
}

static void transfer_to( BOOL move, const WCHAR *dest )
{
    WCHAR *list = selected_list( NULL ), to[MAX_PATH + 2];

    if (!list) return;
    memset( to, 0, sizeof(to) );
    lstrcpynW( to, dest, MAX_PATH );
    {
        BOOL clean = transfer_clean( list, dest );

        if (shell_op( move ? FO_MOVE : FO_COPY, list, to, FOF_RENAMEONCOLLISION | FOF_ALLOWUNDO, move ? L"Moving" : L"Copying" ) && clean)
            undo_transfer( move, list, dest );
    }
    free( list );
    reload_folder( TRUE );
}

static void transfer_menu( BOOL move, int x, int y )
{
    HMENU menu = CreatePopupMenu();
    WCHAR p[MAX_PATH];
    HTREEITEM c = (HTREEITEM)SendMessageW( tree_wnd, TVM_GETNEXTITEM, TVGN_CHILD, (LPARAM)tn_quick );
    int idx = 0, cmd;
    static WCHAR dests[24][MAX_PATH];

    while (c && idx < 20)
    {
        struct tnode *n = tree_node( c );
        TVITEMW ti;
        WCHAR txt[64];

        memset( &ti, 0, sizeof(ti) );
        ti.mask = TVIF_TEXT; ti.hItem = c; ti.pszText = txt; ti.cchTextMax = ARRAY_SIZE(txt);
        SendMessageW( tree_wnd, TVM_GETITEMW, 0, (LPARAM)&ti );
        if (n && n->path[0] && lstrcmpiW( n->path, cur_path ))
        {
            lstrcpyW( dests[idx], n->path );
            AppendMenuW( menu, MF_STRING, IDM_QA_BASE + idx, txt );
            idx++;
        }
        c = (HTREEITEM)SendMessageW( tree_wnd, TVM_GETNEXTITEM, TVGN_NEXT, (LPARAM)c );
    }
    if (idx) AppendMenuW( menu, MF_SEPARATOR, 0, NULL );
    AppendMenuW( menu, MF_STRING, IDM_QA_BASE + 99, L"Choose location..." );
    cmd = ui_track_menu( menu, TPM_RIGHTBUTTON | TPM_LEFTALIGN | TPM_TOPALIGN, x, y, main_wnd );
    DestroyMenu( menu );
    if (cmd >= IDM_QA_BASE && cmd < IDM_QA_BASE + idx) transfer_to( move, dests[cmd - IDM_QA_BASE] );
    else if (cmd == IDM_QA_BASE + 99)
    {
        BROWSEINFOW bi;
        LPITEMIDLIST pidl;

        memset( &bi, 0, sizeof(bi) );
        bi.hwndOwner = main_wnd;
        bi.lpszTitle = move ? L"Move the selected items to:" : L"Copy the selected items to:";
        bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
        if ((pidl = SHBrowseForFolderW( &bi )))
        {
            if (SHGetPathFromIDListW( pidl, p )) transfer_to( move, p );
            CoTaskMemFree( pidl );
        }
    }
}

/* ------------------------------------------------------------------ */
/* navigation                                                           */
/* ------------------------------------------------------------------ */
static void update_title( void )
{
    WCHAR t[MAX_PATH + 32];
    const WCHAR *n = cur_path[0] ? PathFindFileNameW( cur_path ) : L"This PC";

    if (cur_path[0] && is_root_path( cur_path )) n = cur_path;
    if (!n || !n[0]) n = cur_path;
    wsprintfW( t, L"%s", n );
    SetWindowTextW( main_wnd, t );
}

static void set_addr_text( void )
{
    build_crumbs();
    if (editing_addr) SetWindowTextW( addr_edit, cur_path );
    InvalidateRect( main_wnd, &r_navrow, FALSE );
}

static void navigate( const WCHAR *path, BOOL record )
{
    WCHAR norm[MAX_PATH];
    BOOL to_pc = !path || !path[0];

    if (!to_pc)
    {
        DWORD attr;

        lstrcpynW( norm, path, MAX_PATH );
        if (lstrlenW( norm ) == 2 && norm[1] == ':') lstrcatW( norm, L"\\" );
        if (lstrlenW( norm ) > 3) PathRemoveBackslashW( norm );
        attr = GetFileAttributesW( norm );
        if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY))
        {
            WCHAR msg[MAX_PATH + 80];
            wsprintfW( msg, L"Windows can't find '%s'. Check the spelling and try again.", norm );
            MessageBoxW( main_wnd, msg, L"File Explorer", MB_OK | MB_ICONWARNING );
            return;
        }
    }
    else norm[0] = 0;

    if (record)
    {
        if (hist_count && !lstrcmpiW( history[hist_pos], norm )) { /* same place */ }
        else
        {
            if (hist_pos < hist_count - 1) hist_count = hist_pos + 1;
            if (hist_count == MAX_HIST) { memmove( history[0], history[1], (MAX_HIST - 1) * sizeof(history[0]) ); hist_count--; }
            lstrcpyW( history[hist_count], norm );
            hist_pos = hist_count++;
        }
    }
    free_items();
    in_search_results = FALSE;
    filter_text[0] = 0;
    SetWindowTextW( search_edit, L"" );
    lstrcpyW( cur_path, norm );
    set_columns();
    if (cur_path[0]) load_folder( cur_path ); else load_drives();
    rebuild_order();
    SendMessageW( list_wnd, LVM_SETITEMSTATE, -1, (LPARAM)&(LVITEMW){ .stateMask = LVIS_SELECTED } );
    if (pending_select[0]) { select_by_name( pending_select ); pending_select[0] = 0; }
    else SendMessageW( list_wnd, LVM_ENSUREVISIBLE, 0, FALSE );
    update_title();
    set_addr_text();
    tree_sync();
    SendMessageW( search_edit, 0x1501 /* EM_SETCUEBANNER */, FALSE,
                  (LPARAM)(cur_path[0] ? L"Search this folder" : L"Search This PC") );
    InvalidateRect( main_wnd, NULL, FALSE );
}

static void go_back( void )    { if (hist_pos > 0) { hist_pos--; navigate( history[hist_pos], FALSE ); } }
static void go_forward( void ) { if (hist_pos < hist_count - 1) { hist_pos++; navigate( history[hist_pos], FALSE ); } }

static void go_up( void )
{
    WCHAR p[MAX_PATH];

    if (!cur_path[0]) return;
    if (is_root_path( cur_path )) { lstrcpyW( pending_select, cur_path ); navigate( L"", TRUE ); return; }
    lstrcpyW( p, cur_path );
    lstrcpyW( pending_select, PathFindFileNameW( cur_path ) );
    PathRemoveFileSpecW( p );
    if (lstrlenW( p ) == 2 && p[1] == ':') lstrcatW( p, L"\\" );
    navigate( p, TRUE );
}

/* ------------------------------------------------------------------ */
/* menus and commands                                                   */
/* ------------------------------------------------------------------ */
/* ------------------------------------------------------------------ */
/* ZIP: compress (stored) and extract (stored + deflate), no libraries  */
/* ------------------------------------------------------------------ */
static DWORD crc_table[256];
static BOOL  crc_ready;

static DWORD crc32_update( DWORD crc, const BYTE *p, size_t n )
{
    if (!crc_ready)
    {
        DWORD i, k, c;

        for (i = 0; i < 256; i++)
        {
            c = i;
            for (k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            crc_table[i] = c;
        }
        crc_ready = TRUE;
    }
    crc = ~crc;
    while (n--) crc = crc_table[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

struct zip_entry { char *name; DWORD crc, size, offset; WORD time, date; BOOL dir; };
struct zip_w { HANDLE h; struct zip_entry *e; int n, cap; DWORD pos; BOOL ok; };

static BOOL zw_write( struct zip_w *z, const void *p, DWORD n )
{
    DWORD w = 0;

    if (!z->ok) return FALSE;
    if (n && (!WriteFile( z->h, p, n, &w, NULL ) || w != n)) { z->ok = FALSE; return FALSE; }
    z->pos += n;
    return TRUE;
}

static void put16( BYTE *p, WORD v ) { p[0] = (BYTE)v; p[1] = (BYTE)(v >> 8); }
static void put32( BYTE *p, DWORD v ) { put16( p, (WORD)v ); put16( p + 2, (WORD)(v >> 16) ); }

static void zip_add_path( struct zip_w *z, const WCHAR *full, const WCHAR *rel, int depth )
{
    WIN32_FILE_ATTRIBUTE_DATA d;
    struct zip_entry *e;
    char name[MAX_PATH * 3];
    BYTE hdr[30];
    int nlen, i;
    BOOL dir;
    WCHAR relw[MAX_PATH + 2];

    if (!z->ok || depth > 24 || z->n >= 60000) return;
    if (!GetFileAttributesExW( full, GetFileExInfoStandard, &d )) return;
    if (d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) return;
    dir = (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (!dir && d.nFileSizeHigh) return;                      /* no ZIP64 */

    lstrcpynW( relw, rel, MAX_PATH );
    for (i = 0; relw[i]; i++) if (relw[i] == '\\') relw[i] = '/';
    if (dir) lstrcatW( relw, L"/" );
    nlen = WideCharToMultiByte( CP_UTF8, 0, relw, -1, name, sizeof(name), NULL, NULL ) - 1;
    if (nlen <= 0) return;

    if (z->n == z->cap)
    {
        struct zip_entry *tmp = realloc( z->e, (z->cap ? z->cap * 2 : 64) * sizeof(*tmp) );

        if (!tmp) { z->ok = FALSE; return; }
        z->e = tmp; z->cap = z->cap ? z->cap * 2 : 64;
    }
    e = &z->e[z->n];
    memset( e, 0, sizeof(*e) );
    e->name = _strdup( name );
    e->dir = dir;
    e->offset = z->pos;
    e->size = dir ? 0 : d.nFileSizeLow;
    { FILETIME lt; FileTimeToLocalFileTime( &d.ftLastWriteTime, &lt ); FileTimeToDosDateTime( &lt, &e->date, &e->time ); }

    if (!dir)                                                   /* first pass: the CRC */
    {
        HANDLE f = CreateFileW( full, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL );
        BYTE *buf = malloc( 65536 );
        DWORD got;

        if (f == INVALID_HANDLE_VALUE || !buf) { if (f != INVALID_HANDLE_VALUE) CloseHandle( f ); free( buf ); free( e->name ); return; }
        while (ReadFile( f, buf, 65536, &got, NULL ) && got) e->crc = crc32_update( e->crc, buf, got );
        CloseHandle( f );
        free( buf );
    }
    z->n++;

    memset( hdr, 0, sizeof(hdr) );
    put32( hdr, 0x04034b50 ); put16( hdr + 4, 20 ); put16( hdr + 6, 0x0800 ); put16( hdr + 8, 0 );
    put16( hdr + 10, e->time ); put16( hdr + 12, e->date );
    put32( hdr + 14, e->crc ); put32( hdr + 18, e->size ); put32( hdr + 22, e->size );
    put16( hdr + 26, (WORD)strlen( e->name ) );
    zw_write( z, hdr, sizeof(hdr) );
    zw_write( z, e->name, (DWORD)strlen( e->name ) );

    if (!dir)                                                   /* second pass: the bytes */
    {
        HANDLE f = CreateFileW( full, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL );
        BYTE *buf = malloc( 65536 );
        DWORD got, left = e->size;

        if (f == INVALID_HANDLE_VALUE || !buf) { z->ok = FALSE; if (f != INVALID_HANDLE_VALUE) CloseHandle( f ); free( buf ); return; }
        while (left && ReadFile( f, buf, left < 65536 ? left : 65536, &got, NULL ) && got)
        {
            if (!zw_write( z, buf, got )) break;
            left -= got;
        }
        if (left) z->ok = FALSE;                                /* the file changed while it was being read */
        CloseHandle( f );
        free( buf );
        return;
    }
    {
        WIN32_FIND_DATAW fd;
        WCHAR pat[MAX_PATH];
        HANDLE h;

        path_join( pat, full, L"*" );
        if ((h = FindFirstFileW( pat, &fd )) == INVALID_HANDLE_VALUE) return;
        do
        {
            WCHAR sub_full[MAX_PATH], sub_rel[MAX_PATH];

            if (!lstrcmpW( fd.cFileName, L"." ) || !lstrcmpW( fd.cFileName, L".." )) continue;
            if (lstrlenW( full ) + lstrlenW( fd.cFileName ) + 2 >= MAX_PATH || lstrlenW( rel ) + lstrlenW( fd.cFileName ) + 2 >= MAX_PATH) continue;
            path_join( sub_full, full, fd.cFileName );
            path_join( sub_rel, rel, fd.cFileName );
            zip_add_path( z, sub_full, sub_rel, depth + 1 );
        } while (z->ok && FindNextFileW( h, &fd ));
        FindClose( h );
    }
}

static BOOL zip_create( const WCHAR *zip_path, const WCHAR *list )
{
    struct zip_w z;
    const WCHAR *p;
    BYTE rec[46], end[22];
    DWORD cd_start, cd_size;
    int i;

    memset( &z, 0, sizeof(z) );
    z.ok = TRUE;
    z.h = CreateFileW( zip_path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL );
    if (z.h == INVALID_HANDLE_VALUE) return FALSE;

    for (p = list; *p; p += lstrlenW( p ) + 1)
        zip_add_path( &z, p, PathFindFileNameW( p ), 0 );

    cd_start = z.pos;
    for (i = 0; i < z.n && z.ok; i++)
    {
        struct zip_entry *e = &z.e[i];

        memset( rec, 0, sizeof(rec) );
        put32( rec, 0x02014b50 ); put16( rec + 4, 20 ); put16( rec + 6, 20 ); put16( rec + 8, 0x0800 );
        put16( rec + 12, e->time ); put16( rec + 14, e->date );
        put32( rec + 16, e->crc ); put32( rec + 20, e->size ); put32( rec + 24, e->size );
        put16( rec + 28, (WORD)strlen( e->name ) );
        put32( rec + 38, e->dir ? 0x10 : 0 );
        put32( rec + 42, e->offset );
        zw_write( &z, rec, sizeof(rec) );
        zw_write( &z, e->name, (DWORD)strlen( e->name ) );
    }
    cd_size = z.pos - cd_start;
    memset( end, 0, sizeof(end) );
    put32( end, 0x06054b50 ); put16( end + 8, (WORD)z.n ); put16( end + 10, (WORD)z.n );
    put32( end + 12, cd_size ); put32( end + 16, cd_start );
    zw_write( &z, end, sizeof(end) );

    FlushFileBuffers( z.h );
    CloseHandle( z.h );
    for (i = 0; i < z.n; i++) free( z.e[i].name );
    free( z.e );
    if (!z.ok || !z.n) { DeleteFileW( zip_path ); return FALSE; }
    return TRUE;
}

/* ---- inflate (RFC 1951), the small table-less form ---- */
#define PF_MAXBITS 15
struct pf { const BYTE *in; size_t inlen, incnt; BYTE *out; size_t outlen, outcnt; int bitbuf, bitcnt, err; };
struct pf_huff { short count[PF_MAXBITS + 1]; short symbol[288]; };

static int pf_bits( struct pf *s, int need )
{
    long val = s->bitbuf;

    while (s->bitcnt < need)
    {
        if (s->incnt == s->inlen) { s->err = 1; return 0; }
        val |= (long)s->in[s->incnt++] << s->bitcnt;
        s->bitcnt += 8;
    }
    s->bitbuf = (int)(val >> need);
    s->bitcnt -= need;
    return (int)(val & ((1L << need) - 1));
}

static int pf_decode( struct pf *s, const struct pf_huff *h )
{
    int len, code = 0, first = 0, count, index = 0;

    for (len = 1; len <= PF_MAXBITS; len++)
    {
        code |= pf_bits( s, 1 );
        if (s->err) return -10;
        count = h->count[len];
        if (code - count < first) return h->symbol[index + (code - first)];
        index += count; first += count; first <<= 1; code <<= 1;
    }
    return -10;
}

static int pf_construct( struct pf_huff *h, const short *length, int n )
{
    int symbol, len, left;
    short offs[PF_MAXBITS + 1];

    for (len = 0; len <= PF_MAXBITS; len++) h->count[len] = 0;
    for (symbol = 0; symbol < n; symbol++) h->count[length[symbol]]++;
    if (h->count[0] == n) return 0;
    left = 1;
    for (len = 1; len <= PF_MAXBITS; len++) { left <<= 1; left -= h->count[len]; if (left < 0) return left; }
    offs[1] = 0;
    for (len = 1; len < PF_MAXBITS; len++) offs[len + 1] = offs[len] + h->count[len];
    for (symbol = 0; symbol < n; symbol++) if (length[symbol]) h->symbol[offs[length[symbol]]++] = symbol;
    return left;
}

static int pf_codes( struct pf *s, const struct pf_huff *lc, const struct pf_huff *dc )
{
    static const short lens[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 };
    static const short lext[29] = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
    static const short dists[30] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
    static const short dext[30] = { 0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };
    int symbol, len, dist;

    do
    {
        symbol = pf_decode( s, lc );
        if (symbol < 0) return symbol;
        if (symbol < 256)
        {
            if (s->outcnt == s->outlen) return 1;
            s->out[s->outcnt++] = (BYTE)symbol;
        }
        else if (symbol > 256)
        {
            symbol -= 257;
            if (symbol >= 29) return -10;
            len = lens[symbol] + pf_bits( s, lext[symbol] );
            symbol = pf_decode( s, dc );
            if (symbol < 0 || symbol >= 30) return -10;
            dist = dists[symbol] + pf_bits( s, dext[symbol] );
            if (s->err) return -10;
            if ((size_t)dist > s->outcnt) return -11;
            if (s->outcnt + len > s->outlen) return 1;
            while (len--) { s->out[s->outcnt] = s->out[s->outcnt - dist]; s->outcnt++; }
        }
    } while (symbol != 256);
    return 0;
}

static int pf_block( struct pf *s, int type )
{
    struct pf_huff lc, dc;
    short lengths[320];
    int symbol, nlen, ndist, ncode, index, err;

    if (type == 1)
    {
        for (symbol = 0; symbol < 144; symbol++) lengths[symbol] = 8;
        for (; symbol < 256; symbol++) lengths[symbol] = 9;
        for (; symbol < 280; symbol++) lengths[symbol] = 7;
        for (; symbol < 288; symbol++) lengths[symbol] = 8;
        pf_construct( &lc, lengths, 288 );
        for (symbol = 0; symbol < 30; symbol++) lengths[symbol] = 5;
        pf_construct( &dc, lengths, 30 );
    }
    else
    {
        static const short order[19] = { 16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };

        nlen = pf_bits( s, 5 ) + 257; ndist = pf_bits( s, 5 ) + 1; ncode = pf_bits( s, 4 ) + 4;
        if (s->err || nlen > 286 || ndist > 30) return -3;
        for (index = 0; index < ncode; index++) lengths[order[index]] = (short)pf_bits( s, 3 );
        for (; index < 19; index++) lengths[order[index]] = 0;
        if (pf_construct( &lc, lengths, 19 ) != 0) return -4;
        index = 0;
        while (index < nlen + ndist)
        {
            int len = 0, rep;

            symbol = pf_decode( s, &lc );
            if (symbol < 0) return symbol;
            if (symbol < 16) lengths[index++] = (short)symbol;
            else
            {
                if (symbol == 16) { if (!index) return -5; len = lengths[index - 1]; rep = 3 + pf_bits( s, 2 ); }
                else if (symbol == 17) rep = 3 + pf_bits( s, 3 );
                else rep = 11 + pf_bits( s, 7 );
                if (index + rep > nlen + ndist) return -6;
                while (rep--) lengths[index++] = (short)len;
            }
        }
        if (lengths[256] == 0) return -9;
        err = pf_construct( &lc, lengths, nlen );
        if (err && (err < 0 || nlen - lc.count[0] != 1)) return -7;
        err = pf_construct( &dc, lengths + nlen, ndist );
        if (err && (err < 0 || ndist - dc.count[0] != 1)) return -8;
    }
    return pf_codes( s, &lc, &dc );
}

/* 0 = ok */
static int inflate_mem( const BYTE *in, size_t inlen, BYTE *out, size_t outlen )
{
    struct pf s;
    int last, type, err = 0;

    memset( &s, 0, sizeof(s) );
    s.in = in; s.inlen = inlen; s.out = out; s.outlen = outlen;
    do
    {
        last = pf_bits( &s, 1 );
        type = pf_bits( &s, 2 );
        if (s.err) return -1;
        if (type == 0)
        {
            unsigned len;

            s.bitbuf = 0; s.bitcnt = 0;
            if (s.incnt + 4 > s.inlen) return -1;
            len = s.in[s.incnt] | (s.in[s.incnt + 1] << 8);
            if (s.in[s.incnt + 2] != (BYTE)(~len & 0xff) || s.in[s.incnt + 3] != (BYTE)((~len >> 8) & 0xff)) return -2;
            s.incnt += 4;
            if (s.incnt + len > s.inlen || s.outcnt + len > s.outlen) return -1;
            memcpy( s.out + s.outcnt, s.in + s.incnt, len );
            s.incnt += len; s.outcnt += len;
        }
        else if (type == 1 || type == 2) err = pf_block( &s, type );
        else return -1;
        if (err) return err;
    } while (!last);
    return s.outcnt == outlen ? 0 : -1;
}

static void make_dirs( const WCHAR *path )          /* create every folder of a file path */
{
    WCHAR tmp[MAX_PATH];
    WCHAR *p;

    lstrcpynW( tmp, path, MAX_PATH );
    for (p = tmp + 3; *p; p++)
        if (*p == '\\') { *p = 0; CreateDirectoryW( tmp, NULL ); *p = '\\'; }
}

static DWORD rd16( const BYTE *p ) { return p[0] | (p[1] << 8); }
static DWORD rd32( const BYTE *p ) { return rd16( p ) | (rd16( p + 2 ) << 16); }

/* extracts every entry; returns the number of files written, -1 when the archive cannot be read */
static int zip_extract( const WCHAR *zip_path, const WCHAR *dest )
{
    HANDLE f = CreateFileW( zip_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL );
    BYTE tail[66000], *cd = NULL;
    DWORD fsize, tail_len, got, i, cd_size = 0, cd_off = 0, entries = 0, pos = 0;
    int eocd = -1, files = 0;

    if (f == INVALID_HANDLE_VALUE) return -1;
    fsize = GetFileSize( f, NULL );
    if (fsize == INVALID_FILE_SIZE || fsize < 22) { CloseHandle( f ); return -1; }
    tail_len = fsize < sizeof(tail) ? fsize : (DWORD)sizeof(tail);
    SetFilePointer( f, (LONG)(fsize - tail_len), NULL, FILE_BEGIN );
    if (!ReadFile( f, tail, tail_len, &got, NULL ) || got != tail_len) { CloseHandle( f ); return -1; }
    for (i = tail_len - 22 + 1; i-- > 0; )
        if (rd32( tail + i ) == 0x06054b50) { eocd = (int)i; break; }
    if (eocd < 0) { CloseHandle( f ); return -1; }
    entries = rd16( tail + eocd + 10 ); cd_size = rd32( tail + eocd + 12 ); cd_off = rd32( tail + eocd + 16 );
    if (cd_off > fsize || cd_size > fsize - cd_off || cd_size < 46 * (entries ? 1 : 0) || cd_size > 64u * 1024 * 1024) { CloseHandle( f ); return -1; }
    if (!(cd = malloc( cd_size ? cd_size : 1 ))) { CloseHandle( f ); return -1; }
    SetFilePointer( f, (LONG)cd_off, NULL, FILE_BEGIN );
    if (!ReadFile( f, cd, cd_size, &got, NULL ) || got != cd_size) { free( cd ); CloseHandle( f ); return -1; }

    for (i = 0; i < entries; i++)
    {
        const BYTE *r = cd + pos;
        WORD flags, method;
        DWORD csize, usize, lho, crc, nlen, xlen, clen, k;
        char nameu[MAX_PATH * 3];
        WCHAR rel[MAX_PATH], out[MAX_PATH];
        BOOL isdir, bad = FALSE;
        BYTE lh[30];
        BYTE *cbuf = NULL, *ubuf = NULL;
        HANDLE o;

        if (pos + 46 > cd_size || rd32( r ) != 0x02014b50) break;
        flags = (WORD)rd16( r + 8 ); method = (WORD)rd16( r + 10 ); crc = rd32( r + 16 );
        csize = rd32( r + 20 ); usize = rd32( r + 24 ); nlen = rd16( r + 28 ); xlen = rd16( r + 30 ); clen = rd16( r + 32 );
        lho = rd32( r + 42 );
        if (pos + 46 + nlen + xlen + clen > cd_size || nlen == 0 || nlen >= sizeof(nameu)) break;
        memcpy( nameu, r + 46, nlen ); nameu[nlen] = 0;
        pos += 46 + nlen + xlen + clen;

        if (!MultiByteToWideChar( (flags & 0x0800) ? CP_UTF8 : CP_OEMCP, 0, nameu, -1, rel, MAX_PATH )) continue;
        for (k = 0; rel[k]; k++) if (rel[k] == '/') rel[k] = '\\';
        isdir = k && rel[k - 1] == '\\';
        if (isdir) rel[k - 1] = 0;
        /* never leave the target folder: no drive letters, no "..", no leading backslash */
        if (rel[0] == '\\' || wcschr( rel, ':' ) || wcsstr( rel, L".." )) bad = TRUE;
        if (bad || lstrlenW( dest ) + lstrlenW( rel ) + 2 >= MAX_PATH) continue;
        path_join( out, dest, rel );

        if (isdir) { make_dirs( out ); CreateDirectoryW( out, NULL ); continue; }
        if ((flags & 1) || (method != 0 && method != 8) || usize > 512u * 1024 * 1024) continue;   /* encrypted / unsupported */

        SetFilePointer( f, (LONG)lho, NULL, FILE_BEGIN );
        if (!ReadFile( f, lh, 30, &got, NULL ) || got != 30 || rd32( lh ) != 0x04034b50) continue;
        SetFilePointer( f, (LONG)(lho + 30 + rd16( lh + 26 ) + rd16( lh + 28 )), NULL, FILE_BEGIN );
        make_dirs( out );
        o = CreateFileW( out, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL );
        if (o == INVALID_HANDLE_VALUE) continue;

        if (method == 0)
        {
            BYTE *buf = malloc( 65536 );
            DWORD left = csize, w;

            while (buf && left && ReadFile( f, buf, left < 65536 ? left : 65536, &got, NULL ) && got)
            {
                if (!WriteFile( o, buf, got, &w, NULL ) || w != got) break;
                left -= got;
            }
            free( buf );
            CloseHandle( o );
            if (left) { DeleteFileW( out ); continue; }
            files++;
            continue;
        }
        cbuf = malloc( csize ? csize : 1 );
        ubuf = malloc( usize ? usize : 1 );
        if (cbuf && ubuf && ReadFile( f, cbuf, csize, &got, NULL ) && got == csize &&
            inflate_mem( cbuf, csize, ubuf, usize ) == 0 && crc32_update( 0, ubuf, usize ) == crc)
        {
            DWORD w = 0;

            if (usize == 0 || (WriteFile( o, ubuf, usize, &w, NULL ) && w == usize)) { CloseHandle( o ); files++; free( cbuf ); free( ubuf ); continue; }
        }
        CloseHandle( o );
        DeleteFileW( out );
        free( cbuf ); free( ubuf );
    }
    free( cd );
    CloseHandle( f );
    return files;
}

static BOOL selected_is_zip( void )
{
    int i = next_selected( -1 );
    WCHAR path[MAX_PATH];

    if (i < 0 || i >= n_order || !selected_path( i, path )) return FALSE;
    if (items[order[i]].attr & FILE_ATTRIBUTE_DIRECTORY) return FALSE;
    return !lstrcmpiW( PathFindExtensionW( path ), L".zip" );
}

static void do_zip( void )
{
    WCHAR *list = selected_list( NULL ), base[MAX_PATH], name[MAX_PATH], full[MAX_PATH];
    int n = 0, i = next_selected( -1 );

    if (!list || !cur_path[0]) { free( list ); return; }
    for (const WCHAR *p = list; *p; p += lstrlenW( p ) + 1) n++;
    if (n == 1 && i >= 0)
    {
        lstrcpyW( base, items[order[i]].name );
        if (!(items[order[i]].attr & FILE_ATTRIBUTE_DIRECTORY)) PathRemoveExtensionW( base );
    }
    else lstrcpyW( base, PathFindFileNameW( cur_path ) );
    if (!base[0]) lstrcpyW( base, L"Archive" );
    unique_name( cur_path, base, L".zip", name );
    path_join( full, cur_path, name );
    SetCursor( LoadCursorW( NULL, (LPCWSTR)IDC_WAIT ) );
    if (zip_create( full, list ))
    {
        undo_create( full );
        reload_folder( FALSE );
        select_by_name( name );
    }
    else report_failure( L"Compressing", GetLastError() );
    SetCursor( LoadCursorW( NULL, (LPCWSTR)IDC_ARROW ) );
    free( list );
}

static void do_unzip( void )
{
    WCHAR zip[MAX_PATH], base[MAX_PATH], name[MAX_PATH], dest[MAX_PATH];
    int i = next_selected( -1 ), n;

    if (i < 0 || !selected_path( i, zip )) return;
    lstrcpyW( base, PathFindFileNameW( zip ) );
    PathRemoveExtensionW( base );
    unique_name( cur_path, base, L"", name );
    path_join( dest, cur_path, name );
    if (!CreateDirectoryW( dest, NULL )) { report_failure( L"Creating the folder", GetLastError() ); return; }
    SetCursor( LoadCursorW( NULL, (LPCWSTR)IDC_WAIT ) );
    n = zip_extract( zip, dest );
    SetCursor( LoadCursorW( NULL, (LPCWSTR)IDC_ARROW ) );
    if (n < 0)
    {
        RemoveDirectoryW( dest );
        MessageBoxW( main_wnd, L"This ZIP file cannot be read.", L"Extract", MB_OK | MB_ICONWARNING );
        return;
    }
    undo_create( dest );
    reload_folder( FALSE );
    select_by_name( name );
    wsprintfW( status_text, L"%d file%s extracted", n, n == 1 ? L"" : L"s" );
    InvalidateRect( main_wnd, &r_status, FALSE );
}

/* ------------------------------------------------------------------ */
/* Undo (Ctrl+Z): rename, new item, move / copy                         */
/* ------------------------------------------------------------------ */
enum { UNDO_RENAME = 1, UNDO_CREATE, UNDO_MOVE, UNDO_COPY };
struct undo_rec { int kind; WCHAR a[MAX_PATH], b[MAX_PATH]; WCHAR *list; };
#define MAX_UNDO 16
static struct undo_rec undo_stack[MAX_UNDO];

static struct undo_rec *undo_new( int kind )
{
    if (undo_count == MAX_UNDO)
    {
        free( undo_stack[0].list );
        memmove( undo_stack, undo_stack + 1, (MAX_UNDO - 1) * sizeof(undo_stack[0]) );
        undo_count--;
    }
    memset( &undo_stack[undo_count], 0, sizeof(undo_stack[0]) );
    undo_stack[undo_count].kind = kind;
    return &undo_stack[undo_count++];
}

static void undo_rename( const WCHAR *new_path, const WCHAR *old_path )
{
    struct undo_rec *u = undo_new( UNDO_RENAME );
    lstrcpynW( u->a, new_path, MAX_PATH ); lstrcpynW( u->b, old_path, MAX_PATH );
}

static void undo_create( const WCHAR *path )
{
    struct undo_rec *u = undo_new( UNDO_CREATE );
    lstrcpynW( u->a, path, MAX_PATH );
}

/* the undo only knows the result when no name had to be changed: every <dest>\<name> must be new */
static BOOL transfer_clean( const WCHAR *list, const WCHAR *dest )
{
    const WCHAR *p;
    WCHAR d[MAX_PATH];

    for (p = list; *p; p += lstrlenW( p ) + 1)
    {
        path_join( d, dest, PathFindFileNameW( p ) );
        if (GetFileAttributesW( d ) != INVALID_FILE_ATTRIBUTES) return FALSE;
    }
    return TRUE;
}

static void undo_transfer( BOOL move, const WCHAR *list, const WCHAR *dest )
{
    struct undo_rec *u;
    WCHAR d[MAX_PATH], src_dir[MAX_PATH];
    size_t total = 2, off = 0;
    const WCHAR *p;

    if (!*list) return;
    for (p = list; *p; p += lstrlenW( p ) + 1) total += lstrlenW( dest ) + lstrlenW( PathFindFileNameW( p ) ) + 2;
    u = undo_new( move ? UNDO_MOVE : UNDO_COPY );
    if (!(u->list = calloc( total, sizeof(WCHAR) ))) { undo_count--; return; }
    for (p = list; *p; p += lstrlenW( p ) + 1)
    {
        path_join( d, dest, PathFindFileNameW( p ) );
        lstrcpyW( u->list + off, d );
        off += lstrlenW( d ) + 1;
    }
    lstrcpyW( src_dir, list );
    PathRemoveFileSpecW( src_dir );
    lstrcpynW( u->b, src_dir, MAX_PATH );
}

static void do_undo( void )
{
    struct undo_rec u;

    if (undo_count <= 0) return;
    u = undo_stack[--undo_count];
    switch (u.kind)
    {
    case UNDO_RENAME:
        if (!MoveFileW( u.a, u.b )) report_failure( L"Undo", GetLastError() );
        break;
    case UNDO_CREATE:
    {
        WCHAR from[MAX_PATH + 2];

        memset( from, 0, sizeof(from) );
        lstrcpynW( from, u.a, MAX_PATH );
        shell_op( FO_DELETE, from, NULL, FOF_ALLOWUNDO, L"Undo" );
        break;
    }
    case UNDO_MOVE:
    {
        WCHAR to[MAX_PATH + 2];

        memset( to, 0, sizeof(to) );
        lstrcpynW( to, u.b, MAX_PATH );
        shell_op( FO_MOVE, u.list, to, FOF_ALLOWUNDO, L"Undo" );
        break;
    }
    case UNDO_COPY:
        shell_op( FO_DELETE, u.list, NULL, FOF_ALLOWUNDO, L"Undo" );
        break;
    }
    free( u.list );
    reload_folder( TRUE );
}

/* ------------------------------------------------------------------ */
/* drag and drop of the selected items onto a folder (move; Ctrl = copy) */
/* ------------------------------------------------------------------ */
static BOOL dnd_active, dnd_valid;
static WCHAR dnd_target[MAX_PATH];

static void dnd_clear_hilite( void )
{
    SendMessageW( tree_wnd, TVM_SELECTITEM, TVGN_DROPHILITE, 0 );
}

static void dnd_update( POINT screen )
{
    HWND under = WindowFromPoint( screen );
    POINT cl = screen;

    dnd_valid = FALSE;
    dnd_target[0] = 0;
    if (under == tree_wnd)
    {
        TVHITTESTINFO hi;

        ScreenToClient( tree_wnd, &cl );
        hi.pt = cl;
        if (SendMessageW( tree_wnd, TVM_HITTEST, 0, (LPARAM)&hi ) && hi.hItem)
        {
            struct tnode *n = tree_node( hi.hItem );

            if (n && n->kind >= 2 && n->path[0]) { lstrcpyW( dnd_target, n->path ); dnd_valid = TRUE; }
            SendMessageW( tree_wnd, TVM_SELECTITEM, TVGN_DROPHILITE, dnd_valid ? (LPARAM)hi.hItem : 0 );
            if (dnd_valid) goto done;
        }
    }
    else if (under == list_wnd)
    {
        LVHITTESTINFO hi;

        ScreenToClient( list_wnd, &cl );
        hi.pt = cl;
        SendMessageW( list_wnd, LVM_HITTEST, 0, (LPARAM)&hi );
        if (hi.iItem >= 0 && hi.iItem < n_order && (items[order[hi.iItem]].attr & FILE_ATTRIBUTE_DIRECTORY) &&
            !((UINT)SendMessageW( list_wnd, LVM_GETITEMSTATE, hi.iItem, LVIS_SELECTED ) & LVIS_SELECTED))
        {
            selected_path( hi.iItem, dnd_target );
            dnd_valid = TRUE;
        }
    }
    else if (under == main_wnd)
    {
        int c;

        ScreenToClient( main_wnd, &cl );
        c = hit_crumb( cl.x, cl.y );
        if (c > 0 && crumbs[c].path[0]) { lstrcpyW( dnd_target, crumbs[c].path ); dnd_valid = TRUE; }
    }
    dnd_clear_hilite();
done:
    if (dnd_valid && !lstrcmpiW( dnd_target, cur_path )) dnd_valid = FALSE;
}

static void dnd_finish( BOOL drop )
{
    BOOL copy = GetKeyState( VK_CONTROL ) < 0;

    if (!dnd_active) return;
    dnd_active = FALSE;
    ReleaseCapture();
    dnd_clear_hilite();
    if (drop && dnd_valid && dnd_target[0]) transfer_to( !copy, dnd_target );
    dnd_valid = FALSE;
}

static void apply_sort( int col, int desc )
{
    if (col >= 0) sort_col = col;
    if (desc >= 0) sort_desc = desc;
    save_prefs();
    rebuild_order();
}

static void set_view( int mode )
{
    view_mode = mode;
    save_prefs();
    apply_view();
    InvalidateRect( main_wnd, NULL, FALSE );
}

static int popup_at( HMENU menu, int x, int y )
{
    int cmd = ui_track_menu( menu, TPM_RIGHTBUTTON | TPM_LEFTALIGN | TPM_TOPALIGN, x, y, main_wnd );

    DestroyMenu( menu );
    return cmd;
}

static void show_sort_menu( int x, int y )
{
    HMENU m = CreatePopupMenu();

    AppendMenuW( m, MF_STRING | (sort_col == SORT_NAME ? MF_CHECKED : 0), IDM_SORT_NAME, L"Name" );
    AppendMenuW( m, MF_STRING | (sort_col == SORT_DATE ? MF_CHECKED : 0), IDM_SORT_DATE, L"Date modified" );
    AppendMenuW( m, MF_STRING | (sort_col == SORT_TYPE ? MF_CHECKED : 0), IDM_SORT_TYPE, L"Type" );
    AppendMenuW( m, MF_STRING | (sort_col == SORT_SIZE ? MF_CHECKED : 0), IDM_SORT_SIZE, L"Size" );
    AppendMenuW( m, MF_SEPARATOR, 0, NULL );
    AppendMenuW( m, MF_STRING | (!sort_desc ? MF_CHECKED : 0), IDM_SORT_ASC, L"Ascending" );
    AppendMenuW( m, MF_STRING | (sort_desc ? MF_CHECKED : 0), IDM_SORT_DESC, L"Descending" );
    do_command( popup_at( m, x, y ) );
}

static void show_new_menu( int x, int y )
{
    HMENU m = CreatePopupMenu();

    AppendMenuW( m, MF_STRING, IDM_NEWFOLDER, L"Folder" );
    AppendMenuW( m, MF_STRING, IDM_NEW_SHORTCUT + 1000, L"Shortcut..." );
    AppendMenuW( m, MF_STRING, IDM_NEW_TEXT, L"Text document" );
    do_command( popup_at( m, x, y ) );
}

static void show_delete_menu( int x, int y )
{
    HMENU m = CreatePopupMenu();

    AppendMenuW( m, MF_STRING, IDM_DELETE, L"Recycle" );
    AppendMenuW( m, MF_STRING, IDM_DELETE_PERM, L"Permanently delete" );
    do_command( popup_at( m, x, y ) );
}

static void show_file_menu( int x, int y )
{
    HMENU m = CreatePopupMenu();

    AppendMenuW( m, MF_STRING, IDM_NEWWINDOW, L"Open new window" );
    AppendMenuW( m, MF_STRING, IDM_CMD, L"Open command prompt" );
    AppendMenuW( m, MF_SEPARATOR, 0, NULL );
    AppendMenuW( m, MF_STRING, IDM_PIN, L"Pin this folder to Quick access" );
    AppendMenuW( m, MF_STRING, IDM_CLEAR_HISTORY, L"Clear Open / Save dialog history" );
    AppendMenuW( m, MF_STRING, IDM_OPTIONS, L"Options..." );
    AppendMenuW( m, MF_SEPARATOR, 0, NULL );
    AppendMenuW( m, MF_STRING, IDM_CLOSE, L"Close" );
    do_command( popup_at( m, x, y ) );
}

static void context_menu( BOOL on_item, int x, int y )
{
    HMENU m = CreatePopupMenu(), view = CreatePopupMenu(), sort = CreatePopupMenu(), nw = CreatePopupMenu();
    BOOL folder = cur_path[0] != 0;

    if (on_item)
    {
        AppendMenuW( m, MF_STRING | (sel_count == 1 ? 0 : MF_GRAYED), IDM_OPEN, L"Open" );
        AppendMenuW( m, MF_STRING | (sel_count == 1 ? 0 : MF_GRAYED), IDM_OPENWITH, L"Open with..." );
        AppendMenuW( m, MF_SEPARATOR, 0, NULL );
        AppendMenuW( m, MF_STRING | (folder ? 0 : MF_GRAYED), IDM_CUT, L"Cut" );
        AppendMenuW( m, MF_STRING | (folder ? 0 : MF_GRAYED), IDM_COPY, L"Copy" );
        AppendMenuW( m, MF_STRING, IDM_COPY_PATH, L"Copy as path" );
        AppendMenuW( m, MF_SEPARATOR, 0, NULL );
        AppendMenuW( m, MF_STRING, IDM_NEW_SHORTCUT, L"Create shortcut" );
        AppendMenuW( m, MF_STRING, IDM_DESKTOP_SHORTCUT, L"Send to Desktop (shortcut)" );
        AppendMenuW( m, MF_STRING, IDM_PIN, L"Pin to Quick access" );
        AppendMenuW( m, MF_STRING, IDM_ZIP, L"Compress to ZIP file" );
        if (selected_is_zip()) AppendMenuW( m, MF_STRING, IDM_UNZIP, L"Extract all..." );
        AppendMenuW( m, MF_SEPARATOR, 0, NULL );
        AppendMenuW( m, MF_STRING | (folder ? 0 : MF_GRAYED), IDM_DELETE, L"Delete" );
        AppendMenuW( m, MF_STRING | (sel_count == 1 && folder ? 0 : MF_GRAYED), IDM_RENAME, L"Rename" );
        AppendMenuW( m, MF_SEPARATOR, 0, NULL );
        AppendMenuW( m, MF_STRING, IDM_PROPERTIES, L"Properties" );
    }
    else
    {
        AppendMenuW( view, MF_STRING | (view_mode == FMV_XLARGE ? MF_CHECKED : 0), IDM_VIEW_XLARGE, L"Extra large icons" );
        AppendMenuW( view, MF_STRING | (view_mode == FMV_LARGE ? MF_CHECKED : 0), IDM_VIEW_LARGE, L"Large icons" );
        AppendMenuW( view, MF_STRING | (view_mode == FMV_SMALL ? MF_CHECKED : 0), IDM_VIEW_SMALL, L"Small icons" );
        AppendMenuW( view, MF_STRING | (view_mode == FMV_LIST ? MF_CHECKED : 0), IDM_VIEW_LIST, L"List" );
        AppendMenuW( view, MF_STRING | (view_mode == FMV_DETAILS ? MF_CHECKED : 0), IDM_VIEW_DETAILS, L"Details" );
        AppendMenuW( view, MF_STRING | (view_mode == FMV_TILES ? MF_CHECKED : 0), IDM_VIEW_TILES, L"Tiles" );
        AppendMenuW( sort, MF_STRING | (sort_col == SORT_NAME ? MF_CHECKED : 0), IDM_SORT_NAME, L"Name" );
        AppendMenuW( sort, MF_STRING | (sort_col == SORT_DATE ? MF_CHECKED : 0), IDM_SORT_DATE, L"Date modified" );
        AppendMenuW( sort, MF_STRING | (sort_col == SORT_TYPE ? MF_CHECKED : 0), IDM_SORT_TYPE, L"Type" );
        AppendMenuW( sort, MF_STRING | (sort_col == SORT_SIZE ? MF_CHECKED : 0), IDM_SORT_SIZE, L"Size" );
        AppendMenuW( sort, MF_SEPARATOR, 0, NULL );
        AppendMenuW( sort, MF_STRING | (!sort_desc ? MF_CHECKED : 0), IDM_SORT_ASC, L"Ascending" );
        AppendMenuW( sort, MF_STRING | (sort_desc ? MF_CHECKED : 0), IDM_SORT_DESC, L"Descending" );
        AppendMenuW( nw, MF_STRING, IDM_NEWFOLDER, L"Folder" );
        AppendMenuW( nw, MF_STRING, IDM_NEW_SHORTCUT + 1000, L"Shortcut..." );
        AppendMenuW( nw, MF_STRING, IDM_NEW_TEXT, L"Text document" );
        AppendMenuW( m, MF_POPUP, (UINT_PTR)view, L"View" );
        AppendMenuW( m, MF_POPUP, (UINT_PTR)sort, L"Sort by" );
        AppendMenuW( m, MF_STRING, IDM_REFRESH, L"Refresh" );
        AppendMenuW( m, MF_SEPARATOR, 0, NULL );
        AppendMenuW( m, MF_STRING | (folder && clipboard_has_files() ? 0 : MF_GRAYED), IDM_PASTE, L"Paste" );
        AppendMenuW( m, MF_STRING | (folder && clipboard_has_files() ? 0 : MF_GRAYED), IDM_PASTE_SHORTCUT, L"Paste shortcut" );
        AppendMenuW( m, MF_SEPARATOR, 0, NULL );
        AppendMenuW( m, MF_POPUP | (folder ? 0 : MF_GRAYED), (UINT_PTR)nw, L"New" );
        AppendMenuW( m, MF_STRING, IDM_CMD, L"Open command prompt here" );
        AppendMenuW( m, MF_SEPARATOR, 0, NULL );
        AppendMenuW( m, MF_STRING, IDM_PROPERTIES, L"Properties" );
    }
    do_command( popup_at( m, x, y ) );
}

static void do_command( int id )
{
    WCHAR path[MAX_PATH];
    int i;
    RECT rc;

    switch (id)
    {
    case IDM_BACK: go_back(); break;
    case IDM_FORWARD: go_forward(); break;
    case IDM_UP: go_up(); break;
    case IDM_REFRESH: reload_folder( TRUE ); break;
    case IDM_COPY: set_clipboard_files( FALSE ); break;
    case IDM_CUT: set_clipboard_files( TRUE ); break;
    case IDM_PASTE: do_paste(); break;
    case IDM_PASTE_SHORTCUT: paste_shortcut(); break;
    case IDM_COPY_PATH: copy_path(); break;
    case IDM_PIN:
        i = next_selected( -1 );
        if (i >= 0 && selected_path( i, path ) && (items[order[i]].attr & FILE_ATTRIBUTE_DIRECTORY)) pin_add_path( path );
        else if (cur_path[0]) pin_add_path( cur_path );
        fill_quick_access();
        break;
    case IDM_MOVETO: case IDM_COPYTO:
        rc = (RECT){ 0 };
        for (i = 0; i < n_rr; i++) if (rr[i].id == id) rc = rr[i].rc;
        { POINT pt = { rc.left, rc.bottom }; ClientToScreen( main_wnd, &pt ); transfer_menu( id == IDM_MOVETO, pt.x, pt.y ); }
        break;
    case IDM_DELETE: do_delete( FALSE ); break;
    case IDM_DELETE_PERM: do_delete( TRUE ); break;
    case IDM_RENAME:
        i = next_selected( -1 );
        if (i >= 0 && cur_path[0]) { SetFocus( list_wnd ); SendMessageW( list_wnd, LVM_EDITLABELW, i, 0 ); }
        break;
    case IDM_ZIP: do_zip(); break;
    case IDM_UNZIP: do_unzip(); break;
    case IDM_UNDO: do_undo(); break;
    case IDM_AUTOSIZE:
        { int c; for (c = 0; c < 4; c++) SendMessageW( list_wnd, LVM_SETCOLUMNWIDTH, c, LVSCW_AUTOSIZE ); }
        break;
    case IDM_OPTIONS: show_settings_window( NULL, SETTINGS_PAGE_START ); break;
    case IDM_CLEAR_HISTORY:
        {
            HKEY k;
            int c;

            if (!RegOpenKeyExW( HKEY_CURRENT_USER, L"Software\\Wine\\FileDialog", 0, KEY_WRITE, &k ))
            {
                for (c = 0; c < 20; c++)
                {
                    WCHAR nm[24];

                    wsprintfW( nm, L"Recent%d", c ); RegDeleteValueW( k, nm );
                    wsprintfW( nm, L"Search%d", c ); RegDeleteValueW( k, nm );
                }
                RegCloseKey( k );
            }
        }
        break;
    case IDM_NEWFOLDER: fm_new_folder(); break;
    case IDM_NEW_TEXT: new_text_file(); break;
    case IDM_NEW_SHORTCUT + 1000: new_shortcut_dialog(); break;
    case IDM_PROPERTIES: show_properties(); break;
    case IDM_OPEN: open_item( next_selected( -1 ) ); break;
    case IDM_OPENWITH: open_with(); break;
    case IDM_SELALL:
        SetFocus( list_wnd );
        SendMessageW( list_wnd, LVM_SETITEMSTATE, -1, (LPARAM)&(LVITEMW){ .stateMask = LVIS_SELECTED, .state = LVIS_SELECTED } );
        break;
    case IDM_SELNONE:
        SendMessageW( list_wnd, LVM_SETITEMSTATE, -1, (LPARAM)&(LVITEMW){ .stateMask = LVIS_SELECTED } );
        break;
    case IDM_SELINV:
        for (i = 0; i < n_order; i++)
        {
            UINT st = (UINT)SendMessageW( list_wnd, LVM_GETITEMSTATE, i, LVIS_SELECTED );
            SendMessageW( list_wnd, LVM_SETITEMSTATE, i, (LPARAM)&(LVITEMW){ .stateMask = LVIS_SELECTED, .state = st & LVIS_SELECTED ? 0 : LVIS_SELECTED } );
        }
        break;
    case IDM_NEW_SHORTCUT: create_shortcuts( cur_path[0] ? cur_path : L"C:\\" ); reload_folder( TRUE ); break;
    case IDM_DESKTOP_SHORTCUT:
        special_folder( CSIDL_DESKTOPDIRECTORY, path );
        if (path[0]) create_shortcuts( path );
        break;
    case IDM_NEWWINDOW:
        if (cur_path[0]) { WCHAR a[MAX_PATH + 16]; wsprintfW( a, L"/n,/root,\"%s\"", cur_path ); spawn_self( a ); }
        else spawn_self( L"/n,/root,::{20D04FE0-3AEA-1069-A2D8-08002B30309D}" );
        break;
    case IDM_CMD: open_command_prompt(); break;
    case IDM_CLOSE: PostMessageW( main_wnd, WM_CLOSE, 0, 0 ); break;
    case IDM_NAVPANE: show_nav = !show_nav; save_prefs(); relayout(); if (show_nav) tree_sync(); break;
    case IDM_DETAILSPANE: show_details = !show_details; save_prefs(); relayout(); break;
    case IDM_HIDDEN: show_hidden = !show_hidden; save_prefs(); fill_quick_access(); reload_folder( TRUE ); break;
    case IDM_EXTENSIONS: show_ext = !show_ext; save_prefs(); InvalidateRect( list_wnd, NULL, TRUE ); break;
    case IDM_RIBBON_TOGGLE: ribbon_collapsed = !ribbon_collapsed; save_prefs(); relayout(); break;
    case IDM_VIEW_XLARGE: set_view( FMV_XLARGE ); break;
    case IDM_VIEW_LARGE: set_view( FMV_LARGE ); break;
    case IDM_VIEW_SMALL: set_view( FMV_SMALL ); break;
    case IDM_VIEW_LIST: set_view( FMV_LIST ); break;
    case IDM_VIEW_DETAILS: set_view( FMV_DETAILS ); break;
    case IDM_VIEW_TILES: set_view( FMV_TILES ); break;
    case IDM_SORT_NAME: apply_sort( SORT_NAME, -1 ); break;
    case IDM_SORT_DATE: apply_sort( SORT_DATE, -1 ); break;
    case IDM_SORT_TYPE: apply_sort( SORT_TYPE, -1 ); break;
    case IDM_SORT_SIZE: apply_sort( SORT_SIZE, -1 ); break;
    case IDM_SORT_ASC: apply_sort( -1, 0 ); break;
    case IDM_SORT_DESC: apply_sort( -1, 1 ); break;
    case IDM_FOCUS_ADDRESS: case IDM_FOCUS_SEARCH:
        if (id == IDM_FOCUS_SEARCH) SetFocus( search_edit );
        else
        {
            editing_addr = TRUE;
            SetWindowTextW( addr_edit, cur_path[0] ? cur_path : L"" );
            ShowWindow( addr_edit, SW_SHOW );
            SetFocus( addr_edit );
            SendMessageW( addr_edit, EM_SETSEL, 0, -1 );
            InvalidateRect( main_wnd, &r_navrow, FALSE );
        }
        break;
    }
    if (main_wnd) InvalidateRect( main_wnd, &r_ribbon, FALSE );
}

/* the keyboard shortcuts that work anywhere in the window */
static BOOL handle_key( UINT vk )
{
    BOOL ctrl = GetKeyState( VK_CONTROL ) < 0, shift = GetKeyState( VK_SHIFT ) < 0, alt = GetKeyState( VK_MENU ) < 0;

    if (dnd_active && vk == VK_ESCAPE) { dnd_finish( FALSE ); return TRUE; }
    if (alt && vk == VK_LEFT) { go_back(); return TRUE; }
    if (alt && vk == VK_RIGHT) { go_forward(); return TRUE; }
    if (alt && vk == VK_UP) { go_up(); return TRUE; }
    if (alt && vk == VK_RETURN) { show_properties(); return TRUE; }
    if (vk == VK_F5) { do_command( IDM_REFRESH ); return TRUE; }
    if (vk == VK_F4 || (ctrl && vk == 'L')) { do_command( IDM_FOCUS_ADDRESS ); return TRUE; }
    if (ctrl && (vk == 'E' || vk == 'F')) { do_command( IDM_FOCUS_SEARCH ); return TRUE; }
    if (ctrl && shift && vk == 'N') { do_command( IDM_NEWFOLDER ); return TRUE; }
    if (ctrl && vk == 'N') { do_command( IDM_NEWWINDOW ); return TRUE; }
    if (ctrl && vk == 'W') { do_command( IDM_CLOSE ); return TRUE; }
    if (ctrl && vk == VK_F1) { do_command( IDM_RIBBON_TOGGLE ); return TRUE; }
    if (alt && shift && vk == 'P') { do_command( IDM_DETAILSPANE ); return TRUE; }
    if (alt && vk == 'P') { do_command( IDM_DETAILSPANE ); return TRUE; }
    return FALSE;
}

/* keys that belong to the file list */
static BOOL handle_list_key( UINT vk )
{
    BOOL ctrl = GetKeyState( VK_CONTROL ) < 0, shift = GetKeyState( VK_SHIFT ) < 0;

    if (ctrl && vk == 'Z') { do_command( IDM_UNDO ); return TRUE; }
    if (ctrl && vk == 'C') { do_command( IDM_COPY ); return TRUE; }
    if (ctrl && vk == 'X') { do_command( IDM_CUT ); return TRUE; }
    if (ctrl && vk == 'V') { do_command( IDM_PASTE ); return TRUE; }
    if (ctrl && vk == 'A') { do_command( IDM_SELALL ); return TRUE; }
    if (vk == VK_DELETE && cmd_enabled( IDM_DELETE )) { do_command( shift ? IDM_DELETE_PERM : IDM_DELETE ); return TRUE; }
    if (vk == VK_F2) { do_command( IDM_RENAME ); return TRUE; }
    if (vk == VK_RETURN && !ctrl) { do_command( IDM_OPEN ); return TRUE; }
    if (vk == VK_BACK) { go_up(); return TRUE; }
    return FALSE;
}

/* ------------------------------------------------------------------ */
/* layout                                                               */
/* ------------------------------------------------------------------ */
static void relayout( void )
{
    RECT cr;
    int w, h, ribbon_h, navh = navrow_height(), sh = status_height(), x, i, tw;
    int list_l, list_r, body_t, body_b;

    if (!main_wnd) return;
    GetClientRect( main_wnd, &cr );
    w = cr.right; h = cr.bottom;

    /* tabs */
    x = S(2);
    for (i = 0; i < 4; i++)
    {
        tw = text_w( tab_names[i], font_ui ) + S(i == 0 ? 30 : 26);
        SetRect( &tab_rc[i], x, 0, x + tw, tab_height() );
        x += tw;
    }
    ribbon_h = tab_height() + (ribbon_collapsed ? 1 : panel_height());
    SetRect( &r_ribbon, 0, 0, w, ribbon_h );
    SetRect( &r_navrow, 0, ribbon_h, w, ribbon_h + navh );
    SetRect( &r_status, 0, h - sh, w, h );
    body_t = r_navrow.bottom;
    body_b = r_status.top;
    SetRect( &r_body, 0, body_t, w, body_b );

    /* navigation row */
    {
        int by = r_navrow.top + (navh - S(28)) / 2, sw = min( S(230), w / 3 );

        SetRect( &r_back, S(8), by, S(8) + S(28), by + S(28) );
        SetRect( &r_fwd, r_back.right, by, r_back.right + S(28), by + S(28) );
        SetRect( &r_up, r_fwd.right + S(2), by, r_fwd.right + S(2) + S(28), by + S(28) );
        SetRect( &r_searchbox, w - S(10) - sw, by, w - S(10), by + S(28) );
        SetRect( &r_addr, r_up.right + S(8), by, r_searchbox.left - S(10), by + S(28) );
        SetRect( &r_refresh, r_addr.right - S(30), by + 1, r_addr.right - 1, by + S(28) - 1 );
    }
    MoveWindow( addr_edit, r_addr.left + S(28), r_addr.top + S(5), r_addr.right - r_addr.left - S(62), S(18), TRUE );
    if (!editing_addr) ShowWindow( addr_edit, SW_HIDE );
    MoveWindow( search_edit, r_searchbox.left + S(8), r_searchbox.top + S(6), r_searchbox.right - r_searchbox.left - S(34), S(17), TRUE );

    /* status view buttons */
    SetRect( &r_view_large, w - S(26), r_status.top + S(3), w - S(4), r_status.bottom - S(3) );
    SetRect( &r_view_det, r_view_large.left - S(26), r_status.top + S(3), r_view_large.left - S(4), r_status.bottom - S(3) );

    /* body: nav | list | details */
    list_l = 0; list_r = w;
    SetRectEmpty( &r_split_nav ); SetRectEmpty( &r_split_det );
    if (show_nav)
    {
        MoveWindow( tree_wnd, 0, body_t, nav_w, body_b - body_t, TRUE );
        ShowWindow( tree_wnd, SW_SHOW );
        SetRect( &r_split_nav, nav_w, body_t, nav_w + S(4), body_b );
        list_l = nav_w + S(4);
    }
    else ShowWindow( tree_wnd, SW_HIDE );
    if (show_details)
    {
        int dw = min( details_w, max( S(160), w / 2 ) );

        MoveWindow( details_wnd, w - dw, body_t, dw, body_b - body_t, TRUE );
        ShowWindow( details_wnd, SW_SHOW );
        SetRect( &r_split_det, w - dw - S(4), body_t, w - dw, body_b );
        list_r = w - dw - S(4);
    }
    else ShowWindow( details_wnd, SW_HIDE );
    MoveWindow( list_wnd, list_l, body_t, max( 10, list_r - list_l ), body_b - body_t, TRUE );

    layout_rr();
    InvalidateRect( main_wnd, NULL, FALSE );
}

/* ------------------------------------------------------------------ */
/* hit testing and mouse                                                */
/* ------------------------------------------------------------------ */
static int hit_ribbon( int x, int y )
{
    POINT pt = { x, y };
    int i;

    for (i = 0; i < 4; i++) if (PtInRect( &tab_rc[i], pt )) return 1000 + i;
    if (PtInRect( &r_collapse, pt )) return 2000;
    for (i = 0; i < n_rr; i++) if (rr[i].id > 0 && PtInRect( &rr[i].rc, pt )) return i;
    if (PtInRect( &r_view_det, pt )) return 3001;
    if (PtInRect( &r_view_large, pt )) return 3002;
    return -1;
}

static int hit_nav( int x, int y )
{
    POINT pt = { x, y };

    if (PtInRect( &r_back, pt )) return 0;
    if (PtInRect( &r_fwd, pt )) return 1;
    if (PtInRect( &r_up, pt )) return 2;
    if (PtInRect( &r_refresh, pt )) return 3;
    return -1;
}

static int hit_crumb( int x, int y )
{
    POINT pt = { x, y };
    int i;

    if (editing_addr) return -1;
    for (i = 0; i < n_crumbs; i++) if (PtInRect( &crumbs[i].rc, pt )) return i;
    return -1;
}

static void stop_addr_edit( BOOL accept )
{
    WCHAR text[MAX_PATH], exp[MAX_PATH];

    if (!editing_addr) return;
    editing_addr = FALSE;
    if (accept)
    {
        GetWindowTextW( addr_edit, text, ARRAY_SIZE(text) );
        ExpandEnvironmentStringsW( text, exp, ARRAY_SIZE(exp) );
        PathUnquoteSpacesW( exp );
        StrTrimW( exp, L" " );
        ShowWindow( addr_edit, SW_HIDE );
        if (!exp[0] || !lstrcmpiW( exp, L"This PC" )) navigate( L"", TRUE );
        else if (GetFileAttributesW( exp ) != INVALID_FILE_ATTRIBUTES && !(GetFileAttributesW( exp ) & FILE_ATTRIBUTE_DIRECTORY))
        {
            WCHAR dir[MAX_PATH];
            lstrcpyW( dir, exp ); PathRemoveFileSpecW( dir );
            ShellExecuteW( main_wnd, NULL, exp, NULL, dir, SW_SHOWNORMAL );
        }
        else navigate( exp, TRUE );
    }
    else ShowWindow( addr_edit, SW_HIDE );
    SetFocus( list_wnd );
    InvalidateRect( main_wnd, &r_navrow, FALSE );
}

static LRESULT CALLBACK addr_subproc( HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref )
{
    if (msg == WM_KEYDOWN && wp == VK_RETURN) { stop_addr_edit( TRUE ); return 0; }
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE) { stop_addr_edit( FALSE ); return 0; }
    if (msg == WM_CHAR && (wp == VK_RETURN || wp == VK_ESCAPE)) return 0;
    if (msg == WM_KILLFOCUS) { PostMessageW( main_wnd, WM_FM_ADDRDONE, 0, 0 ); }
    return DefSubclassProc( hwnd, msg, wp, lp );
}

static LRESULT CALLBACK search_subproc( HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref )
{
    if (msg == WM_KEYDOWN && wp == VK_RETURN) { do_search(); return 0; }
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE)
    {
        SetWindowTextW( hwnd, L"" );
        if (in_search_results) reload_folder( FALSE );
        SetFocus( list_wnd );
        return 0;
    }
    if (msg == WM_CHAR && (wp == VK_RETURN || wp == VK_ESCAPE)) return 0;
    return DefSubclassProc( hwnd, msg, wp, lp );
}

static void tree_context( HTREEITEM h, int x, int y )
{
    struct tnode *n = tree_node( h );
    HMENU m;
    int cmd;

    if (!n || n->kind < 2) return;
    m = CreatePopupMenu();
    AppendMenuW( m, MF_STRING, IDM_OPEN, L"Open" );
    AppendMenuW( m, MF_STRING, IDM_NEWWINDOW, L"Open in new window" );
    if (n->kind == 3) AppendMenuW( m, MF_STRING, IDM_NEW_SHORTCUT + 2000, L"Unpin from Quick access" );
    else AppendMenuW( m, MF_STRING, IDM_PIN, L"Pin to Quick access" );
    cmd = popup_at( m, x, y );
    if (cmd == IDM_OPEN) navigate( n->path, TRUE );
    else if (cmd == IDM_NEWWINDOW) { WCHAR a[MAX_PATH + 16]; wsprintfW( a, L"/n,/root,\"%s\"", n->path ); spawn_self( a ); }
    else if (cmd == IDM_PIN) { pin_add_path( n->path ); fill_quick_access(); }
    else if (cmd == IDM_NEW_SHORTCUT + 2000) { pin_remove_path( n->path ); fill_quick_access(); }
}

static void list_item_text( NMLVDISPINFOW *di )
{
    int row = di->item.iItem, idx;
    struct item *it;
    static WCHAR buf[MAX_PATH];
    static UINT tile_cols[2] = { 1, 2 };

    if (row < 0 || row >= n_order) return;
    idx = order[row];
    it = &items[idx];

    if (di->item.mask & LVIF_IMAGE) di->item.iImage = item_icon( idx );
    if (di->item.mask & LVIF_COLUMNS)
    {
        di->item.cColumns = 2;
        di->item.puColumns = tile_cols;
    }
    if (di->item.mask & LVIF_TEXT)
    {
        buf[0] = 0;
        if (cur_path[0] || in_search_results)
        {
            switch (di->item.iSubItem)
            {
            case 0: display_name( it, buf, ARRAY_SIZE(buf) ); break;
            case 1: fmt_time( &it->mtime, buf, ARRAY_SIZE(buf) ); break;
            case 2: lstrcpyW( buf, it->label ); break;
            case 3: if (!(it->attr & FILE_ATTRIBUTE_DIRECTORY)) { ULONGLONG kb = (it->size + 1023) / 1024; wsprintfW( buf, L"%u KB", (UINT)kb ); if (kb >= 10 * 1024 * 1024) wsprintfW( buf, L"%u GB", (UINT)(kb >> 20) ); } break;
            }
            if (view_mode == FMV_TILES && di->item.iSubItem == 2) {}
        }
        else
        {
            switch (di->item.iSubItem)
            {
            case 0: lstrcpyW( buf, it->label ); break;
            case 1: lstrcpyW( buf, L"Drive" ); break;
            case 2: if (it->total) fmt_size_nice( it->total, buf ); break;
            case 3: if (it->total) fmt_size_nice( it->free_bytes, buf ); break;
            }
        }
        di->item.pszText = buf;
    }
}

static void list_end_edit( NMLVDISPINFOW *di, LRESULT *res )
{
    WCHAR oldp[MAX_PATH], newname[MAX_PATH], newp[MAX_PATH];
    int row = di->item.iItem, idx;

    *res = FALSE;
    if (!di->item.pszText || row < 0 || row >= n_order || !cur_path[0]) return;
    idx = order[row];
    lstrcpynW( newname, di->item.pszText, MAX_PATH );
    StrTrimW( newname, L" " );
    if (!newname[0] || wcspbrk( newname, L"\\/:*?\"<>|" ))
    {
        MessageBoxW( main_wnd, L"A file name can't contain any of the following characters:\n\\ / : * ? \" < > |", L"Rename", MB_OK | MB_ICONWARNING );
        return;
    }
    /* extension hidden: keep the real one */
    if (!show_ext && !(items[idx].attr & FILE_ATTRIBUTE_DIRECTORY))
    {
        const WCHAR *ext = PathFindExtensionW( items[idx].name );
        if (ext && *ext && lstrlenW( newname ) + lstrlenW( ext ) < MAX_PATH) lstrcatW( newname, ext );
    }
    if (!lstrcmpW( newname, items[idx].name )) return;
    path_join( oldp, cur_path, items[idx].name );
    path_join( newp, cur_path, newname );
    if (!MoveFileW( oldp, newp ))
    {
        report_failure( L"Renaming", GetLastError() );
        return;
    }
    undo_rename( newp, oldp );
    lstrcpynW( items[idx].name, newname, MAX_PATH );
    items[idx].icon = -1;
    type_text( &items[idx] );
    lstrcpyW( pending_select, newname );
    PostMessageW( main_wnd, WM_TIMER, TIMER_RELOAD, 0 );
}

static LRESULT on_notify( NMHDR *nh )
{
    if (nh->hwndFrom == list_wnd)
    {
        switch (nh->code)
        {
        case LVN_GETDISPINFOW: list_item_text( (NMLVDISPINFOW *)nh ); return 0;
        case LVN_ITEMCHANGED:
        {
            NMLISTVIEW *nm = (NMLISTVIEW *)nh;
            if (nm->uChanged & LVIF_STATE) update_selection_info();
            return 0;
        }
        case NM_DBLCLK:
        {
            NMITEMACTIVATE *ia = (NMITEMACTIVATE *)nh;
            if (ia->iItem >= 0) open_item( ia->iItem );
            else if (!cur_path[0]) {}
            return 0;
        }
        case LVN_COLUMNCLICK:
        {
            NMLISTVIEW *nm = (NMLISTVIEW *)nh;
            static const int map[4] = { SORT_NAME, SORT_DATE, SORT_TYPE, SORT_SIZE };
            int col = (cur_path[0] || in_search_results) ? map[nm->iSubItem & 3] : SORT_NAME;
            if (col == sort_col) apply_sort( -1, !sort_desc ); else apply_sort( col, 0 );
            return 0;
        }
        case LVN_BEGINDRAG:
            if (cur_path[0] && !in_search_results && sel_count > 0 && !dnd_active)
            {
                dnd_active = TRUE; dnd_valid = FALSE; dnd_target[0] = 0;
                SetCapture( main_wnd );
            }
            return 0;
        case LVN_KEYDOWN:
            if (handle_list_key( ((NMLVKEYDOWN *)nh)->wVKey )) return 1;
            return 0;
        case LVN_BEGINLABELEDITW:
            return !cur_path[0] || in_search_results;
        case LVN_ENDLABELEDITW:
        {
            LRESULT res = FALSE;
            list_end_edit( (NMLVDISPINFOW *)nh, &res );
            return res;
        }
        case NM_RCLICK:
        {
            POINT pt;
            LVHITTESTINFO hi;

            GetCursorPos( &pt );
            hi.pt = pt;
            ScreenToClient( list_wnd, &hi.pt );
            SendMessageW( list_wnd, LVM_HITTEST, 0, (LPARAM)&hi );
            if (hi.iItem >= 0)
            {
                if (!((UINT)SendMessageW( list_wnd, LVM_GETITEMSTATE, hi.iItem, LVIS_SELECTED ) & LVIS_SELECTED))
                {
                    SendMessageW( list_wnd, LVM_SETITEMSTATE, -1, (LPARAM)&(LVITEMW){ .stateMask = LVIS_SELECTED } );
                    SendMessageW( list_wnd, LVM_SETITEMSTATE, hi.iItem, (LPARAM)&(LVITEMW){ .stateMask = LVIS_SELECTED | LVIS_FOCUSED, .state = LVIS_SELECTED | LVIS_FOCUSED } );
                }
                update_selection_info();
                context_menu( TRUE, pt.x, pt.y );
            }
            else
            {
                SendMessageW( list_wnd, LVM_SETITEMSTATE, -1, (LPARAM)&(LVITEMW){ .stateMask = LVIS_SELECTED } );
                context_menu( FALSE, pt.x, pt.y );
            }
            return 0;
        }
        }
    }
    else if (nh->hwndFrom == tree_wnd)
    {
        switch (nh->code)
        {
        case TVN_ITEMEXPANDINGW:
        {
            NMTREEVIEWW *nm = (NMTREEVIEWW *)nh;
            if (nm->action == TVE_EXPAND && !tree_populated( nm->itemNew.hItem ))
            {
                struct tnode *n = tree_node( nm->itemNew.hItem );
                if (n && n->kind >= 2) fill_subfolders( nm->itemNew.hItem );
            }
            return FALSE;
        }
        case TVN_SELCHANGEDW:
        {
            NMTREEVIEWW *nm = (NMTREEVIEWW *)nh;
            struct tnode *n = tree_node( nm->itemNew.hItem );
            if (!tree_syncing && n)
            {
                if (n->kind == 1) navigate( L"", TRUE );
                else if (n->kind >= 2) navigate( n->path, TRUE );
            }
            return 0;
        }
        case TVN_DELETEITEMW:
            free( (void *)((NMTREEVIEWW *)nh)->itemOld.lParam );
            return 0;
        case NM_RCLICK:
        {
            POINT pt;
            TVHITTESTINFO hi;

            GetCursorPos( &pt );
            hi.pt = pt;
            ScreenToClient( tree_wnd, &hi.pt );
            if (SendMessageW( tree_wnd, TVM_HITTEST, 0, (LPARAM)&hi ) && hi.hItem) tree_context( hi.hItem, pt.x, pt.y );
            return 0;
        }
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* main window                                                          */
/* ------------------------------------------------------------------ */
static WCHAR stamp_path[MAX_PATH];
static FILETIME stamp_ft;
static BOOL tracking;

static void check_folder_changed( void )
{
    WIN32_FILE_ATTRIBUTE_DATA d;

    if (!cur_path[0] || in_search_results || editing_addr) return;
    if (SendMessageW( list_wnd, LVM_GETEDITCONTROL, 0, 0 )) return;      /* a rename is in progress */
    if (!GetFileAttributesExW( cur_path, GetFileExInfoStandard, &d )) return;
    if (!lstrcmpiW( stamp_path, cur_path ))
    {
        if (CompareFileTime( &stamp_ft, &d.ftLastWriteTime ))
        {
            stamp_ft = d.ftLastWriteTime;
            reload_folder( TRUE );
        }
    }
    else { lstrcpyW( stamp_path, cur_path ); stamp_ft = d.ftLastWriteTime; }
}

static void create_children( HWND hwnd )
{
    SHFILEINFOW sfi;
    DWORD_PTR r;

    font_ui = ui_create_font( S(13), FW_NORMAL );
    font_small = ui_create_font( S(12), FW_NORMAL );
    font_bold = ui_create_font( S(14), FW_SEMIBOLD );

    memset( &sfi, 0, sizeof(sfi) );
    r = SHGetFileInfoW( L"C:\\", FILE_ATTRIBUTE_DIRECTORY, &sfi, sizeof(sfi), SHGFI_SYSICONINDEX | SHGFI_SMALLICON | SHGFI_USEFILEATTRIBUTES );
    img_small = (HIMAGELIST)r;
    memset( &sfi, 0, sizeof(sfi) );
    r = SHGetFileInfoW( L"C:\\", FILE_ATTRIBUTE_DIRECTORY, &sfi, sizeof(sfi), SHGFI_SYSICONINDEX | SHGFI_LARGEICON | SHGFI_USEFILEATTRIBUTES );
    img_large = (HIMAGELIST)r;

    tree_wnd = CreateWindowExW( 0, WC_TREEVIEWW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | TVS_HASBUTTONS | TVS_SHOWSELALWAYS |
                                TVS_FULLROWSELECT | TVS_NOHSCROLL | TVS_INFOTIP, 0, 0, 10, 10, hwnd, (HMENU)ID_TREE, fm_inst, NULL );
    list_wnd = CreateWindowExW( 0, WC_LISTVIEWW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_OWNERDATA |
                                LVS_SHAREIMAGELISTS | LVS_EDITLABELS | LVS_SHOWSELALWAYS | LVS_ALIGNTOP, 0, 0, 10, 10,
                                hwnd, (HMENU)ID_LIST, fm_inst, NULL );
    details_wnd = CreateWindowExW( 0, L"ExplorerFMDetails", L"", WS_CHILD | WS_VISIBLE, 0, 0, 10, 10, hwnd, NULL, fm_inst, NULL );
    addr_edit = CreateWindowExW( 0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL, 0, 0, 10, 10, hwnd, (HMENU)ID_ADDR, fm_inst, NULL );
    search_edit = CreateWindowExW( 0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 10, 10, hwnd, (HMENU)ID_SEARCH, fm_inst, NULL );

    SendMessageW( tree_wnd, WM_SETFONT, (WPARAM)font_ui, TRUE );
    SendMessageW( list_wnd, WM_SETFONT, (WPARAM)font_ui, TRUE );
    SendMessageW( addr_edit, WM_SETFONT, (WPARAM)font_ui, TRUE );
    SendMessageW( search_edit, WM_SETFONT, (WPARAM)font_ui, TRUE );
    SendMessageW( tree_wnd, TVM_SETIMAGELIST, TVSIL_NORMAL, (LPARAM)img_small );
    SendMessageW( tree_wnd, TVM_SETITEMHEIGHT, S(22), 0 );
    SendMessageW( tree_wnd, TVM_SETINDENT, S(14), 0 );
    SendMessageW( list_wnd, LVM_SETIMAGELIST, LVSIL_SMALL, (LPARAM)img_small );
    SendMessageW( list_wnd, LVM_SETIMAGELIST, LVSIL_NORMAL, (LPARAM)img_large );
    SendMessageW( list_wnd, LVM_SETEXTENDEDLISTVIEWSTYLE, 0,
                  LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP | LVS_EX_HEADERDRAGDROP );
    SetWindowSubclass( addr_edit, addr_subproc, 1, 0 );
    SetWindowSubclass( search_edit, search_subproc, 1, 0 );

    init_tree();
    set_columns();
    apply_view();
    SetTimer( hwnd, TIMER_STATUS, 2000, NULL );
}

static void save_window_rect( HWND hwnd )
{
    WINDOWPLACEMENT wp;

    memset( &wp, 0, sizeof(wp) );
    wp.length = sizeof(wp);
    if (!GetWindowPlacement( hwnd, &wp )) return;
    reg_set( L"WinLeft", wp.rcNormalPosition.left );
    reg_set( L"WinTop", wp.rcNormalPosition.top );
    reg_set( L"WinWidth", wp.rcNormalPosition.right - wp.rcNormalPosition.left );
    reg_set( L"WinHeight", wp.rcNormalPosition.bottom - wp.rcNormalPosition.top );
    reg_set( L"WinMaximized", wp.showCmd == SW_SHOWMAXIMIZED );
}

static void run_ribbon_button( int i, int y_click )
{
    const struct rrect *r = &rr[i];
    POINT pt = { r->rc.left, r->rc.bottom };

    if (r->id <= 0 || !cmd_enabled( r->id )) return;
    ClientToScreen( main_wnd, &pt );
    switch (r->id)
    {
    case IDM_NEWITEM: show_new_menu( pt.x, pt.y ); return;
    case IDM_SORT: show_sort_menu( pt.x, pt.y ); return;
    case IDM_DELETE:
        if (r->drop && y_click > r->rc.top + (r->rc.bottom - r->rc.top) * 65 / 100) { show_delete_menu( pt.x, pt.y ); return; }
        break;
    }
    do_command( r->id );
}

static void set_hot( int rrh, int nav, int crumb )
{
    if (rrh != hot_rr || nav != hot_nav || crumb != hot_crumb)
    {
        hot_rr = rrh; hot_nav = nav; hot_crumb = crumb;
        InvalidateRect( main_wnd, NULL, FALSE );
    }
}

static LRESULT CALLBACK main_proc( HWND hwnd, UINT msg, WPARAM wp, LPARAM lp )
{
    LRESULT res;

    if (msg == WM_MEASUREITEM || msg == WM_DRAWITEM)
        if (ui_menu_handle( msg, lp, &res )) return res;

    switch (msg)
    {
    case WM_CREATE:
        main_wnd = hwnd;
        create_children( hwnd );
        return 0;

    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) relayout();
        return 0;

    case WM_GETMINMAXINFO:
        ((MINMAXINFO *)lp)->ptMinTrackSize.x = S(640);
        ((MINMAXINFO *)lp)->ptMinTrackSize.y = S(400);
        return 0;

    case WM_ERASEBKGND: return 1;
    case WM_PAINT: paint_main( hwnd ); return 0;

    case WM_SETFOCUS: SetFocus( list_wnd ); return 0;

    case WM_COMMAND:
        if (LOWORD( wp ) == ID_SEARCH && HIWORD( wp ) == EN_CHANGE)
        {
            GetWindowTextW( search_edit, filter_text, ARRAY_SIZE(filter_text) );
            if (!in_search_results) SetTimer( hwnd, TIMER_RELOAD, 120, NULL );
            else if (!filter_text[0]) reload_folder( FALSE );
        }
        return 0;

    case WM_NOTIFY: return on_notify( (NMHDR *)lp );

    case WM_FM_ADDRDONE:
        if (editing_addr && GetFocus() != addr_edit) stop_addr_edit( FALSE );
        return 0;

    case WM_TIMER:
        if (wp == TIMER_RELOAD)
        {
            KillTimer( hwnd, TIMER_RELOAD );
            if (pending_select[0]) { WCHAR n[MAX_PATH]; lstrcpyW( n, pending_select ); pending_select[0] = 0; reload_folder( TRUE ); select_by_name( n ); }
            else if (!in_search_results) rebuild_order();
        }
        else if (wp == TIMER_STATUS) check_folder_changed();
        return 0;

    case WM_MOUSEMOVE:
    {
        int x = (short)LOWORD( lp ), y = (short)HIWORD( lp );

        if (!tracking)
        {
            TRACKMOUSEEVENT te = { sizeof(te), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent( &te );
            tracking = TRUE;
        }
        if (dnd_active)
        {
            POINT sp = { x, y };

            ClientToScreen( hwnd, &sp );
            dnd_update( sp );
            SetCursor( LoadCursorW( NULL, (LPCWSTR)(dnd_valid ? IDC_HAND : IDC_NO) ) );
            return 0;
        }
        if (dragging_split)
        {
            int dx = x - drag_x0;

            if (drag_which == 1) nav_w = max( S(120), min( S(500), drag_w0 + dx ) );
            else details_w = max( S(160), min( S(600), drag_w0 - dx ) );
            relayout();
            return 0;
        }
        set_hot( hit_ribbon( x, y ), hit_nav( x, y ), hit_crumb( x, y ) );
        return 0;
    }

    case WM_MOUSELEAVE:
        tracking = FALSE;
        set_hot( -1, -1, -1 );
        return 0;

    case WM_CAPTURECHANGED:
        if (dnd_active && (HWND)lp != hwnd) { dnd_active = FALSE; dnd_valid = FALSE; dnd_clear_hilite(); }
        return 0;

    case WM_SETCURSOR:
    {
        POINT pt;

        if (dnd_active) { SetCursor( LoadCursorW( NULL, (LPCWSTR)(dnd_valid ? IDC_HAND : IDC_NO) ) ); return TRUE; }

        GetCursorPos( &pt );
        ScreenToClient( hwnd, &pt );
        if ((LOWORD( lp ) == HTCLIENT) && (PtInRect( &r_split_nav, pt ) || PtInRect( &r_split_det, pt )))
        {
            SetCursor( LoadCursorW( NULL, (LPCWSTR)IDC_SIZEWE ) );
            return TRUE;
        }
        break;
    }

    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
    {
        int x = (short)LOWORD( lp ), y = (short)HIWORD( lp ), h;
        POINT pt = { x, y };

        if (editing_addr && !PtInRect( &r_addr, pt )) stop_addr_edit( FALSE );
        if (PtInRect( &r_split_nav, pt ) || PtInRect( &r_split_det, pt ))
        {
            dragging_split = TRUE;
            drag_which = PtInRect( &r_split_nav, pt ) ? 1 : 2;
            drag_x0 = x;
            drag_w0 = drag_which == 1 ? nav_w : details_w;
            SetCapture( hwnd );
            return 0;
        }
        h = hit_ribbon( x, y );
        if (h >= 1000 && h < 1004)
        {
            if (h == 1000) { POINT sp = { tab_rc[0].left, tab_rc[0].bottom }; ClientToScreen( hwnd, &sp ); show_file_menu( sp.x, sp.y ); }
            else
            {
                if (msg == WM_LBUTTONDBLCLK) ribbon_collapsed = !ribbon_collapsed;
                else if (ribbon_collapsed) ribbon_collapsed = FALSE;
                cur_tab = h - 1000;
                save_prefs();
                relayout();
            }
            return 0;
        }
        if (h == 2000) { do_command( IDM_RIBBON_TOGGLE ); return 0; }
        if (h == 3001) { set_view( FMV_DETAILS ); return 0; }
        if (h == 3002) { set_view( FMV_LARGE ); return 0; }
        if (h >= 0 && h < MAX_RR) { press_rr = h; SetCapture( hwnd ); InvalidateRect( hwnd, NULL, FALSE ); return 0; }
        if (hit_nav( x, y ) >= 0) { press_rr = 5000 + hit_nav( x, y ); SetCapture( hwnd ); return 0; }
        if ((h = hit_crumb( x, y )) >= 0) { navigate( crumbs[h].path, TRUE ); return 0; }
        if (PtInRect( &r_addr, pt )) { do_command( IDM_FOCUS_ADDRESS ); return 0; }
        return 0;
    }

    case WM_LBUTTONUP:
    {
        int x = (short)LOWORD( lp ), y = (short)HIWORD( lp );

        if (dnd_active) { dnd_finish( TRUE ); return 0; }
        if (dragging_split) { dragging_split = FALSE; ReleaseCapture(); save_prefs(); return 0; }
        if (press_rr >= 0)
        {
            int p = press_rr;

            press_rr = -1;
            ReleaseCapture();
            if (p >= 5000)
            {
                if (hit_nav( x, y ) == p - 5000)
                    switch (p - 5000)
                    {
                    case 0: go_back(); break;
                    case 1: go_forward(); break;
                    case 2: go_up(); break;
                    case 3: reload_folder( TRUE ); break;
                    }
            }
            else if (hit_ribbon( x, y ) == p) run_ribbon_button( p, y );
            InvalidateRect( hwnd, NULL, FALSE );
        }
        return 0;
    }

    case WM_RBUTTONUP:
        return 0;

    case WM_MOUSEWHEEL:
        SendMessageW( list_wnd, msg, wp, lp );
        return 0;

    case WM_CLOSE:
        save_prefs();
        save_window_rect( hwnd );
        DestroyWindow( hwnd );
        return 0;

    case WM_DESTROY:
        KillTimer( hwnd, TIMER_STATUS );
        free_items();
        PostQuitMessage( 0 );
        return 0;
    }
    return DefWindowProcW( hwnd, msg, wp, lp );
}

static BOOL pretranslate( MSG *m )
{
    WCHAR cls[16];

    if (m->message != WM_KEYDOWN && m->message != WM_SYSKEYDOWN) return FALSE;
    if (m->hwnd != main_wnd && !IsChild( main_wnd, m->hwnd )) return FALSE;
    if (GetClassNameW( m->hwnd, cls, ARRAY_SIZE(cls) ) && !lstrcmpiW( cls, L"Edit" ) && m->hwnd != addr_edit && m->hwnd != search_edit)
        return FALSE;                                    /* a file name is being edited */
    return handle_key( (UINT)m->wParam );
}

/* returns FALSE when the window could not be created (the caller falls back to another window) */
static BOOL fm_native_run( HINSTANCE inst, const WCHAR *root, const WCHAR *select )
{
    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_TREEVIEW_CLASSES | ICC_BAR_CLASSES |
                                 ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES };
    WNDCLASSEXW wc;
    MSG msg;
    int w, h, x, y;
    RECT wa;
    WCHAR start[MAX_PATH];
    SHFILEINFOW sfi;
    DWORD maxed;

    fm_inst = inst;
    InitCommonControlsEx( &icc );
    CoInitialize( NULL );
    cf_dropeffect = RegisterClipboardFormatW( L"Preferred DropEffect" );
    load_prefs();

    memset( &wc, 0, sizeof(wc) );
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = main_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW( NULL, (LPCWSTR)IDC_ARROW );
    wc.lpszClassName = L"ExplorerFMWindow";
    if (!RegisterClassExW( &wc ) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return FALSE;
    wc.style = 0;
    wc.lpfnWndProc = details_proc;
    wc.lpszClassName = L"ExplorerFMDetails";
    if (!RegisterClassExW( &wc ) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return FALSE;

    SystemParametersInfoW( SPI_GETWORKAREA, 0, &wa, 0 );
    w = min( (int)reg_get( L"WinWidth", S(1000) ), wa.right - wa.left );
    h = min( (int)reg_get( L"WinHeight", S(620) ), wa.bottom - wa.top );
    w = max( w, S(640) ); h = max( h, S(400) );
    x = (int)reg_get( L"WinLeft", CW_USEDEFAULT );
    y = (int)reg_get( L"WinTop", CW_USEDEFAULT );
    if (x != CW_USEDEFAULT && (x + 100 > wa.right || y + 50 > wa.bottom || x + w < wa.left + 100 || y < wa.top - 10)) x = y = CW_USEDEFAULT;
    maxed = reg_get( L"WinMaximized", 0 );

    main_wnd = CreateWindowExW( WS_EX_APPWINDOW, L"ExplorerFMWindow", L"File Explorer", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                                x, y, w, h, NULL, NULL, inst, NULL );
    if (!main_wnd) return FALSE;

    memset( &sfi, 0, sizeof(sfi) );
    if (SHGetFileInfoW( L"C:\\", FILE_ATTRIBUTE_DIRECTORY, &sfi, sizeof(sfi), SHGFI_ICON | SHGFI_LARGEICON | SHGFI_USEFILEATTRIBUTES ) && sfi.hIcon)
        SendMessageW( main_wnd, WM_SETICON, ICON_BIG, (LPARAM)sfi.hIcon );
    memset( &sfi, 0, sizeof(sfi) );
    if (SHGetFileInfoW( L"C:\\", FILE_ATTRIBUTE_DIRECTORY, &sfi, sizeof(sfi), SHGFI_ICON | SHGFI_SMALLICON | SHGFI_USEFILEATTRIBUTES ) && sfi.hIcon)
        SendMessageW( main_wnd, WM_SETICON, ICON_SMALL, (LPARAM)sfi.hIcon );

    /* where to start */
    start[0] = 0;
    pending_select[0] = 0;
    if (select && select[0] && select[0] != ':' && GetFileAttributesW( select ) != INVALID_FILE_ATTRIBUTES)
    {
        lstrcpyW( start, select );
        lstrcpyW( pending_select, PathFindFileNameW( select ) );
        PathRemoveFileSpecW( start );
    }
    else if (root && root[0] && root[0] != ':')
        lstrcpyW( start, root );
    if (start[0] && GetFileAttributesW( start ) == INVALID_FILE_ATTRIBUTES) { start[0] = 0; pending_select[0] = 0; }

    ShowWindow( main_wnd, maxed ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL );
    relayout();
    navigate( start, TRUE );
    UpdateWindow( main_wnd );
    SetFocus( list_wnd );

    while (GetMessageW( &msg, NULL, 0, 0 ) > 0)
    {
        if (pretranslate( &msg )) continue;
        TranslateMessage( &msg );
        DispatchMessageW( &msg );
    }
    return TRUE;
}

static BOOL fm_builtin_forced(WCHAR *override, DWORD cch)
{
    HKEY key;
    DWORD type, size, value = 0;
    BOOL forced = FALSE;

    override[0] = 0;
    /* the native File Explorer window (built into explorer.c) is the default; "BuiltinFileManager" = 0
     * makes explorer.exe start the Files app (winshellfm.exe) instead */
    if (RegOpenKeyExW(HKEY_CURRENT_USER, FM_SETTINGS_KEY, 0, KEY_READ, &key)) return TRUE;

    forced = TRUE;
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
    /* native File Explorer window: ribbon, navigation pane, details pane (built into explorer.c);
     * if it cannot be created, Wine's own explorer window below is used as before */
    if(fm_native_run(hinstance, parameters.root, parameters.selection))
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
