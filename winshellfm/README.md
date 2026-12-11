# Files (Winlator/Wine 🍷) – native C file manager

Made & developed by Monty · https://github.com/monty786-dev/Winlator-Files-Application
Support me on GitHub - give a ⭐ Star.

Also by Monty: **DeskMon** - a desktop interface for Winlator & Wine · https://github.com/monty786-dev/Winlator-Wine-Look-changer-Win4Wine-Android-

A native Win32/GDI file manager for Winlator / Wine. One C file, no runtime needed.

## Build the .exe on GitHub (no PC tools needed)
1. Create a new GitHub repository (any branch name is fine).
2. Upload the files so they sit **at the top level of the repository** (not inside an extra folder):
   `winshell_fm.c`, `app.rc`, `app.ico`, `setup.c`, `setup.rc`, `Makefile`, `.gitignore` and `.github/workflows/build.yml`.
   - GitHub only runs workflows from `.github/workflows/` at the repository top level. If you upload the
     whole `winshell-fm` folder, the files end up in `winshell-fm/.github/...` and **nothing is built**.
   - On a phone the hidden `.github` folder may not show up. Use **Add file > Create new file**, type the
     name `.github/workflows/build.yml` and paste the content of the `build.yml` that comes next to the zip.
3. Open the **Actions** tab > **Build WinShellFM** > **Run workflow** (it also runs on every push).
4. When it is green, open the run > **Artifacts** > download **WinShellFM**
   (contains `WinShellFM_x86.exe`, `WinShellFM_x64.exe`, the installers `WinShellFM_Setup_x86.exe` / `WinShellFM_Setup_x64.exe` and the build logs).
5. If it is red: open the run page. The **Compiler errors** box shows the first errors and the step that failed
   is marked with a red cross. Copy that text (or `build_x86.log` from the artifact) and send it for a fix.
6. Release build: push a tag such as `v1.0`; the exes are attached to the Release.

What the workflow does now (Batch 7):
- finds `winshell_fm.c` wherever it is in the repository and builds there;
- builds x86 and x64 even if one of them fails, with fallbacks (`-O2`, then `-O1`, `-O0`, then a non-static link;
  no icon if `app.rc` fails) so you still get an exe;
- checks each exe: it must be a GUI program and may only use Windows' own DLLs (no `libgcc`/`libwinpthread` DLLs);
- starts the x64 exe under Wine for 12 s and writes the result (and Wine's error messages) on the run summary
  page and into `wine_x64.log` in the artifact. This test is informational and never makes the run red.

Local build on Linux: `sudo apt install gcc-mingw-w64 binutils-mingw-w64` then `make`.

## Run in Winlator
Copy the exe to a folder visible to the container (e.g. Downloads → `D:` / `Z:`), then run it from
Winlator's file picker or add it as a shortcut. Use the x86 build if unsure; x64 needs a 64-bit container.
Use *Create shortcut* in the app to put a launcher on the Wine desktop.

## Newest batch: Winlator Backup, extension icons, desktop shortcuts, layout
- **Winlator Backup** (side pane / menu bar / command strip tab, like Games). **Backup containers...** shows the containers found in `Z:\home\xuser-N` (xuser-1 = container 1, ...). Only folders that contain `.wine` are listed - the container that is running now does not have one, so it is never offered. Tick one or many, or **Select all / none**. Then enter: the `.wcb` name, an optional icon, the folder for the `.wcb` (default `D:\Games\`, falls back to your user folder if there is no D:) and the Winlator version (text + number). Two Yes/No warnings are shown before it starts ("You Can't back-up current running container ..." and "are you sure your selected container is not the current running container"). Everything inside `xuser-N` is packed, hidden files and folders included, **except `.wine\dosdevices`** (and any other link/junction folder). A `.wcb` is a zip with a `_winlator_backup.txt` manifest and one `xuser-N\` folder per container.
- **Open a `.wcb`** (double-click, tab, or **Browse .wcb**): a window shows name, version, date, containers and file count and the note *Create container before restore*, with **Restore / Cancel**. Restore asks you to pick one of the available containers (OK / Cancel; if the backup holds several containers it first asks which one) and then copies all files of the backup (not the `xuser-N` folder itself) into `Z:\home\xuser-M\`, replacing existing files (force replace for all). `.wine\dosdevices` is never touched. `.gs` and `.wcb` are both registered to Files (*Open .gs / .wcb files with Files*; done automatically at start unless switched off in Settings > Archives & Games).
- **Extension icons** (Settings > Icons): *Add extension icon...* asks for the extension(s), the icon and the file-type name; many extensions can be added. Files with their own single-file icon keep it. **All folders icon...** changes every folder icon except folders with their own custom icon (*Reset* restores the built-in one).
- **Shortcuts (.lnk) show their program icon** in every view. **Number settings can be typed**: click the number between - and +.
- **Desktop shortcut to anything** (File menu, right-click in the side pane, Settings > Icons): choose Recycle Bin, This PC, Computer, Games, Winlator Backup, Quick access, Recent, Favorites, a file or a folder; choose any image as icon (converted to .ico) and the name. All of them are Wine-desktop shortcuts that **open inside Files** - a folder opens in a tab, a file opens its folder with the file selected (a `.gs` / `.wcb` opens its Backup / Restore window).
- **Layout editor**: on screen you can now drag the **navigation pane** to the other side, drag the **preview panel** to the right, left or bottom, and drag the **command strip / toolbar / tab bar** up or down to change their order; the other panels re-flow to fit. A green drop zone shows where it will land. The same options are in the layout window (*Auto layout & themes*) and the on-screen panel (*Nav side*, *Preview side*). Saved with layout themes.
- Large containers: ZIP64 is written (more than 4 GB / 65,535 files).

## Viewer window and Games tab
- **Open in Viewer**: right-click a file > **Open in Viewer** opens a normal resizable window (zoom, fit, page navigation, text selection, video controls) run by the same exe (`--viewer`). There is no separate viewer program to build or copy any more.
- Slides (.pptx) now draw their pictures, coloured shapes (rectangle, rounded, ellipse, triangle, diamond, lines), outlines, theme colours, slide background and grouped shapes. Word (.docx) pages draw inline pictures. Not drawn: gradients, rotated shapes, shadows, charts/SmartArt, master/layout artwork, pictures inside PDF files, Excel drawings.
- **Games tab** (side pane / menu bar / command strip > Games): **Add game** asks for the icon (.exe or image, optional), the game name, the save/progress folder or file(s) (optional) and the folder for the `.gs` file (default `D:\Games\Backups\`; falls back to your user folder if that drive does not exist), then writes `<name>.gs`. Opening a `.gs` (double-click in Files, or `Open .gs files with Files` to register it in Wine/Windows) shows **Backup New Save / Restore Save / Cancel**. *Restore Save* asks for confirmation (switch it off in Settings > Archives & Games) and then copies the saved files back into their original paths, replacing existing files (force replace, read-only included). *Backup New Save* asks **New** `.gs` or **Old** (replace the opened one). A `.gs` is a normal zip container with a `_gamesave.txt` manifest, so it can also be browsed like a zip.
- **Computer** and **Games** are now tabs in the menu bar and the command strip. The Computer tab's apps can be added, moved, removed and reset.

## Fixes & updates (this batch)
- **Extract / Compress windows** (like WinRAR): choose archive name, format, folder, files to include/extract. Switch off in Settings > Archives & Games to get the old one-click behaviour.
- **Same-name conflicts** when pasting, extracting or compressing: window with Replace / Rename / Skip / Cancel and an *Apply to all* tick box (like ZArchiver).
- **WinRAR / 7-Zip**: status shows *installed* with the path (registry, Program Files, app folder, PATH); choose the exe by hand if needed. Preview of unreadable archives says the tool is installed instead of "needs".
- **Preview per extension**: Settings > Archives & Games > *Associate an app with an extension*. Archives preview as a thumbnail (the associated / installed archiver's icon) by default; list the contents with the Performance option. Programs (exe, msi, bat, lnk) show their own icon in every mode, .apk shows its launcher icon.
- **Custom icon dialogs** (this file type / all folders) use an Explorer-style open dialog with a built-in folder-tree fallback if the system dialog does not appear under Wine.
- **Open with**: shortcuts from the Computer tab are resolved to their program and show its icon; menus show icons for commands.
- **Navigation pane**: drag sections or right-click to move up/down/top, hide, show again, add a folder or reset. Default order: Computer, Games, Recycle Bin, Quick access, Recent, Favorites, This PC.
- **Context menu editor** (Settings > Menus & Pane): switch commands on/off and reorder them; icons next to commands can be switched off.
- **Performance tab**: everything that can slow the app (preview panel, thumbnails, folder counts, tree, subfolder search, built-in icons, archive listing) in one place. These are OFF by default for new settings files; existing settings keep what you chose.
- **Layout editor window** (menu > Style > Layout editor window): element list with position/size, change any toolbar/strip/menu icon with an image file, *Auto-adjust* (reset offsets) and *Auto-adapt* (keep elements inside the window), layout themes. *Drag elements on screen* keeps the old on-screen editor.

## What is new in this version
- Recycle Bin (own implementation, on/off in Settings > General). Delete = move to bin, Shift+Delete = permanent. Side-pane entry "Recycle Bin" with Restore / Empty.
- Confirmation boxes for copy, move (paste and drag-drop), delete, and when a preview is too large or cannot load (on/off in Settings).
- Crash guard: on an unexpected crash the app logs it, tells you and restarts in safe mode (no thumbnails/previews).
- Preview: "Fit to width" and "Fit whole page" buttons, big-icon details panel for folders, drives and unsupported files, size limit with "Load anyway".
- Video: first frame is shown (no black box), more formats, auto-detected external player (VLC, mpv, MPC-HC, WMP) via the "open externally" button; choose your own in Settings > Preview.
- Built-in coloured icon for every file extension; custom icons accept png/jpg/bmp/gif/tif/ico/exe/dll with transparency.
- This PC / devices page is drawn per look (Windows tiles with usage bars, macOS/Ubuntu big icons, Commander list).
- Toolbar elements (buttons, address, search) are arranged differently per look.
- Layout editor (Style menu, Settings > Look): drag to move, drag the corner handle to resize, right-click to hide/recolour/reset, add launcher buttons, save/load your own layout themes, navigation pane left or right.
- Computer tab (name selectable in Settings): Start Menu, Desktop, Program Files, system tools and anything you add; reorder with Move up/down.
- Tree view: arrows on drives and folders, auto-reveals the current folder, double-click expands.
- Full backup/restore (zip): settings, custom icons, fonts and desktop shortcuts; restore puts shortcuts back on the Wine desktop and in the Computer tab.
- Desktop shortcut for any file or folder (right-click > Create shortcut on Desktop).
- Double-click blank space = up one folder (on/off); adjustable blank drag-select area (Settings).
- 7-Zip / WinRAR auto-detected (x86 and x64 installs, registry, Program Files, next to the app).

## Latest batch: progress, `.fmb`, icons, speed
- **Progress bar + notification**: copy, cut/paste, delete, compress, extract, Winlator backup/restore, game-save backup/restore and app backup show a progress panel with percentage, current item and a Cancel button. When finished the window flashes and beeps; every error (locked file, no access, damaged archive) is collected and listed in one report at the end. Closing the app while an operation runs asks first.
- **App backup is now `.fmb`** (Settings > Backup). It stores settings, custom icons, fonts, button icons, game icons, shortcut icons and desktop shortcuts. Double-clicking a `.fmb` opens the Restore / Backup-again window.
- **`.wcb` containers use maximum compression** (own deflate, level "max"); new `.zip` files can use it too (Settings > Archives > "Maximum compression"). Slower to create, smaller to store.
- **Faster folder entry**: the folder opens first, thumbnails and app icons load afterwards in small time slices. Switch with Settings > Preview > "Load icons after entering the folder" (on by default).
- **`.exe` and unsupported types**: the preview pane shows only the big icon and properties (no content sniffing).
- **Settings > Icons**: change the icon of a file extension (all files of that type), change all folder icons, create a desktop shortcut - the same custom-icon mechanism as before.
- **Edit-on-screen mode**: drag to move/resize; a properties panel edits x, y, width, height, show/hide and colour; arrow keys nudge the selected element (Shift = 10 px); Auto-adapt keeps elements inside the window.
- **Look**: accent headings and frame on dialogs, progress panel, cleaner properties panel.
- **Robustness**: depth guard on folder trees, cancel checks in every long loop, errors reported instead of silently skipped, same-drive moves use a plain rename.

Limits of this batch: game-save and `.fmb` operations run on the main thread, so their progress bar updates but the Cancel button cannot be clicked. The ZIP64 data-descriptor handling is simplified. The code was only syntax-checked with stub headers, never built or run on real MinGW, Windows, Wine or Winlator.

## Batch 4
- **App icon**: `app.ico` is built from your uploaded icon (16 to 256 px).
- **Existing backups are found automatically**: opening the Games or Winlator Backup tab starts a background scan (known backup folders, `D:\Games`, every drive except Z:) for `.gs` and `.wcb` files that carry this program's manifest and lists the ones not yet listed. Ribbon / menu: **Scan backups**. Switch off in Settings > Archives & Games.
- **Big files**: zip, tar, tar.gz, gz and iso are extracted by streaming (constant memory, any size, CRC checked, cancel works). `.tar.gz` is unpacked to a temporary file next to the target and then extracted.
- **7-Zip first**: if Winlator's 7-Zip (`Z:\opt\apps\7zip\7zFM.exe`) is found, the command-line program beside it (`7z.exe`, `7zip.exe`, `7za.exe`, `7zr.exe`, last `7zG.exe`) does all extracting and compressing, with the progress bar read from its output and Cancel ending it. If it is missing or fails, the built-in code is used (zip / tar / tar.gz / gz / iso; `.7z` and `.rar` need 7-Zip / WinRAR). Switch in Settings > Archives & Games.
- **Faster folder entry**: Settings > Preview > "Fast folder entry" (on / off): the folder opens first, icons, thumbnails and details follow.
- **Navigation pane**: no built-in Desktop / Documents / Pictures / Music / Videos / Downloads shortcuts. This PC and the drives stay. Right-click a folder > **Pin to Quick access**; right-click a pinned folder in the pane > **Unpin**. "Add a folder to the pane" and Favorites work as before.
- **List mode**: a blank strip at the right of the rows (width = Settings > Mouse > "Blank area for drag-select") starts drag-select. Paste (Ctrl+V / menu) starts at once; only a drag-and-drop copy / move asks first.
- **Icons & Shortcuts tab** (superseded by Batch 5 below): item icon, file-type icon, extension icon window, all folder icons, default folder icon, desktop shortcut, shortcut here, new shortcut, icon settings.
- **Tabs can be dragged**: drag a folder tab or a menu / ribbon tab to a new place (a bar shows the drop position). The ribbon order is saved.
- **Preview panel**: every preview type starts at the minimum width.
- **Build**: the GitHub workflow and Makefile now build only `WinShellFM_x86.exe` and `WinShellFM_x64.exe` (no Viewer exe).

Not tested on real Windows / Wine / Winlator: the 7zip.exe command line (`x -y -ao* -bsp1 -bso0 -sccUTF-8`, retried without the -bs switches if refused) and its output parsing, the auto-scan and the drag-reorder have only been syntax-checked. The deflate / streaming engine was run against Python's zipfile and gzip.

## Batch 5
- **Menu crash fixed**: the 3-line menu (File, Edit, View, Go ...) freed its popup menu twice; the caller now owns and frees it once.
- **Icons & Shortcuts tab** now holds only: Custom icon (this item), Remove item icon, File type icon (the Settings > Icons > "Add icons here" extension window), Remove type icon, All folder icons, Remove folder icon, Desktop shortcut. The right-click "Custom icon" submenu has the same three separate removals: this item only / all files of this extension / all folders.
- **Modern icons**: folders are a tabbed back panel with a soft gradient front; file icons are a clean page with a folded corner and a coloured type pill (extension text); drive icons use a gradient body.
- **Lock view for a folder**: View tab > **Lock view** (also View menu and right-click > View). Saves this folder's view mode, sort, folders-first, icon size and thumbnails; they are applied every time the folder is shown (tab switch, navigation, start-up) and the normal view returns when you leave. Press the button again to unlock; "Update the locked view" re-saves the current one. Stored in the settings file.
- **Edit layout** (Style menu, right-click > Layout editor) opens a window with a live, scaled copy of the app in the current theme. Every element (menu tabs, command strip, toolbar, each toolbar button, address bar, search box, folder tabs, navigation pane, file list, preview panel, status bar) is a box: drag to move anywhere, drag the squares to resize to any size, overlap freely. Side panel: element list, exact X / Y / Width / Height, Bring to front / Send to back (stacking per group), Reset one / all, snap grid, Done / Cancel. The real window follows live. "Icons, themes, auto layout..." opens the older options window; "Drag elements on screen" is still there.
- **7-Zip location**: `Z:\opt\apps\7zip\7zFM.exe` is recognised. 7zFM.exe cannot be driven from a command line, so the console program in the same folder is used; if only 7zFM.exe exists the built-in extract/compress code is used and 7-Zip stays available as an app button.
- **Installed archive apps**: the Share ribbon has **7-Zip** and **WinRAR** buttons (green dot = installed, greyed = not installed); they open the app in the current folder. The Tools menu lists both with "(installed)" / "(not installed)".
- **Preview with any app**: Settings > Preview > "Preview with an app (any extension)" or the new button at the top of the preview panel ("Choose the app that previews this file type"). When such a file is selected the app is started on it (after a short pause) and its window is placed inside the preview panel. An app that cannot be embedded, or that hands the file to a copy that is already running, simply opens in its own window. Changing the selection closes the previous one without killing an app that asks to save. Switch off with "Show the associated app inside the preview panel".
- Fixed: the 7-Zip picker filter contained `\07zip` (an octal escape), so the file list showed nothing.

Not tested on real Windows / Wine / Winlator (syntax-checked only): the embedding of foreign windows (SetParent works differently per app and Wine version), the free layout editor window, the locked views, and the 7zFM.exe sibling lookup.

## Batch 6
- **.gs game saves fixed.** Causes found and removed: (1) a "cancelled" flag left behind by an earlier extraction made every later .gs read as empty ("not a valid .gs"); the .gs / .fmb reader now clears that state first. (2) .gs files are our own format, so they are read with the built-in extractor (7-Zip is only a fallback) instead of being sent to 7-Zip / 7zG. (3) Restore Save used to say "restored" even when an entry was missing; missing or unwritable locations are now counted and reported ("Nothing was restored ..."). (4) Names inside a new .gs are plain ASCII (`p0_Save`), so no archive tool or code page can garble them. (5) A failed read now shows the real reason instead of "not a valid .gs". Old .gs files still work (their names are read from the file's own list).
- **Icons & Shortcuts tab** now also has **Folder colour** and **Windows icons** (library picker below). The **Desktop shortcut** window (ribbon, menu, Settings > Icons) fills its fields automatically from the selected file or folder: element / directory, name, and icon (the item's custom icon, else the file itself when it is an exe or image).
- **Windows icon libraries.** Every "choose an icon" dialog (custom icon, file type icon, all folders, desktop shortcut, game / backup / button icons) accepts a `.dll` or `.icl`; it opens a grid of all icons in the file. Buttons: shell32.dll (Windows 7), imageres.dll (Windows 10), Browse..., **Use this icon** (applies it) and **Save as .ico...** (extract to a file). The chosen icon is extracted as a 256 px .ico with transparency into the settings folder (`icon_lib`). Winlator has no real Windows 7 / 10 DLLs: copy `shell32.dll` (Windows 7) or `imageres.dll` (Windows 10) from `C:\Windows\System32` of a PC into the Files folder (or the settings folder), or browse to your copy.

Not tested on real Windows / Wine (syntax-checked only): the icon library window, icon extraction from shell32 / imageres under Wine, and the .gs reader changes.

## Batch 7 - build fix
- Source checked against the real MinGW-w64 headers (newest and v11.0.1 = the one in Ubuntu 24.04's `gcc-mingw-w64`) for **x86 and x64** with 0 errors; every symbol the program imports exists in the linked Windows libraries; icon resource compiles; no large stack frames.
- `.github/workflows/build.yml` rewritten (see *Build the .exe on GitHub*): runs on every branch, builds from wherever the source is, falls back instead of stopping, validates the exes and runs a Wine start-up test.
- Removed the old Viewer-exe workflow copy (`FilesViewer_*.exe` no longer exists; the viewer is built into the main exe).

## Batch 8 - fast folder opening, About panel
- **Folders open instantly.** The slowdown came from the navigation tree: every time a folder was opened it re-scanned folders (to draw the expand arrows) *inside the paint routine*, which blocks for seconds on Wine / Android storage. Now: scan results are cached (60 s, cleared by Refresh / F5), nothing is re-scanned when you move inside already-open tree levels, the tree work per redraw is limited to about 40 ms (remaining arrows fill in a moment later), folder reads skip 8.3 short names (big speed-up on Wine), name sorting uses a built-in natural compare (Wine's StrCmpLogicalW is slow), and custom icons no longer hit the file system on every redraw.
- **About / support panel** rewritten with the Files and DeskMon text and links; it opens on first run and **every 15 days** (also via Menu > About). Buttons: *Support Files on GitHub*, *DeskMon on GitHub*, *Close*.
- `app.rc` now also carries the file properties (product name, company "Monty", description).

## Batch 9 - instant folders (old-version speed), nav pane, previews
- **Folder opening matches the old fast version.** The navigation tree no longer scans anything while it is drawn: closed folders always show an arrow (like the original) and the arrow is corrected later from what is already known. Only the open tree levels are listed, and those lists are filled for free from the folder you just opened (cached 60 s, F5 / Refresh clears).
- **Navigation pane:** *Recent* is collapsed by default (remembered when you change it); default order puts *Quick access/Starred* and *Favorites/Bookmarks* directly above *This PC / Devices*. A saved custom order is kept.
- **Video preview:** it no longer seeks back to the start after the first frame (that blanked the picture on Wine); it stays on the frame it is showing. If nothing is decoded within ~2.5 s the black box is replaced by a card with a clear message (sound/Open still work).
- **Music preview:** shows a music-note icon tile with the file name and length in the preview panel.
- **Orientation:** JPEG photos that are stored sideways (EXIF Orientation) are turned upright in the preview, thumbnails, custom icons and images inside documents.

## Batch 10 - only the opened folder is scanned
- **Clicking a folder no longer walks its sub-folders.** The preview/info panel used to total the size and file count of a selected folder by scanning its whole tree (up to 4000 entries, on every click, on every refresh that kept the selection). That scan is gone: the panel shows name, type, location, dates and attributes only, and the *Size* row says "Not scanned (right-click > Properties)". Properties still calculates the full folder size, but only when you ask for it.
- **The navigation tree no longer scans folders by itself.** The only folder that is listed is the one you open; the tree reuses that listing. Folders above it (the path) are drawn from the address, with no disk access. A folder is scanned for the tree only when you click its arrow, and that list is kept until you press Refresh (the old 60-second re-scan is gone).
- Nothing was removed: tree, arrows, favourites, previews and Properties all still work.

## Batch 11 - archives as folders, preview rules, icons, parallel jobs, video engine, Setup installer

**Honest status:** everything below compiles with the MinGW-w64 headers (syntax / type check on x86 and x64) and the pixel conversion of the new video engine was unit-tested on Linux. It has **not been run on Windows, Wine or Winlator** by the author - the GitHub workflow now also runs a silent install / uninstall of the Setup under Wine and writes the result on the run summary page. Please test and send what does not work.

1. **Archives open like folders.** Right-click an archive > *Open as folder (browse the archive)* (also *Browse archive* on the ribbon *Share* tab). All its folders and files are listed; double-click goes into a folder, a file is extracted to a temporary folder and opened, *Up* / Backspace leaves the archive, the address bar shows `archive.zip > folder`. Archives are read-only there (copy-out = Extract; anything that would change the archive is blocked with a message). *Settings > Archives & Games*: **Double-click on an archive opens it like a folder** (default off = it opens with its program; the right-click entry is always there).
2. **Preview rules (Settings > Preview).**
   - *Same panel size for every file type* (default **on**): the panel keeps one width; off = each type uses the size you choose per type.
   - *Files larger than N MB show only the icon and properties* (default 40 MB, changeable; videos and audio are exempt because they stream) - a **Load preview** button in the panel shows it anyway.
   - *Preview these file types* - eight on/off switches: text/code, pictures, video & audio, PDF, Word, Excel, PowerPoint, archives. A type that is off shows just its icon and properties.
3. **Any icon, any colour.** *Layout editor > Icons*: click any button (toolbar, command strip, ribbon, navigation pane, window buttons, preview buttons), **choose an image** (png / jpg / bmp / gif / webp / ico / an exe) and/or **recolour that button separately** (the whole icon is repainted in the chosen colour, its shape is kept). *Recolour ALL buttons* and *Reset* are there too.
4. **Several operations at once.** Copy, move, delete, extract and compress jobs now run **in parallel** (default 4 at once, *Settings > Performance > Operations*, 1-8). Each job has its **own progress panel with its own Cancel button** (panels stack above the status bar), the status bar shows "N operations running", name conflicts are asked one at a time, and closing the app asks once and cancels everything. Winlator backup/restore stays one-at-a-time (they share a work file). Two jobs working on the *same* files is your responsibility, as in any file manager.
5. **Setup installer** - see below.
6. **Video preview** has a new engine (see below).
7. **Folder tab bar always visible** (default **on**; *Settings > Appearance > Always show the folder tab bar*). Off = only with two or more tabs, as before.
8. **Icons / tiles spacing and list-view dragging.** *Settings > View & Files*: *Space on the left of (and above) the file list* and *Space between files and folders* (px, adjustable, applied to icons and tiles views). In **list (details) view dragging files no longer moves/copies them**: dragging over files and folders **selects** them (rubber band). *Also drag to move / copy in list view* switches the old behaviour back on.
9. **Your own ribbon and command strip.** *Layout editor > Command strip / ribbon*: pick a ribbon tab, then **move, remove or add** any command (every ribbon / menu command is available), and put any feature as a free **launcher button** anywhere in the toolbar, strip or layout (the existing launcher buttons accept `cmd:<id>` for built-in features). Long strips scroll with the mouse wheel. *Reset* restores the default.

### Setup installer (item 5)
`WinShellFM_Setup_x86.exe` and `WinShellFM_Setup_x64.exe` (artifacts of the workflow) are normal wizard installers - each contains both program builds and installs the one that fits the system (or the one you choose):
- pages: Welcome > Folder (default `C:\Program Files\Files (Winlator Wine)`, Browse, version Automatic / 32-bit / 64-bit) > Options > Ready > Installing > Finish (*Start Files now*);
- options: **Start menu / Programs shortcut**, **Wine desktop shortcut**, **Programs list entry** (so it can be uninstalled); an earlier install is found and updated, settings are kept;
- `Uninstall.exe` is written next to the program: it removes the program, the shortcuts and the Programs list entry, and (if you untick *Keep my settings*) the settings folder `%ProgramData%\WinShell`;
- silent: `Setup.exe /S [/D=C:\Folder] [/ARCH=32|64] [/NODESKTOP] [/NOSTART] [/NOREG]`, `Uninstall.exe /S [/PURGE]`.
Use the x64 Setup in a 64-bit-only container, the x86 Setup otherwise. Locally: `make setup`.

### Video engine (item 6)
The old preview let MCI/DirectShow draw into its own window - on many Wine/Winlator setups that window stays black even though the file "plays". The new default engine ("frames") does not use a renderer window at all: **Media Foundation decodes the pictures, Files paints every frame itself, sound goes through waveOut**, seek bar / play / pause / ±10 s / full screen work as before. The first frame is shown immediately (paused), so a decoded picture can never be a black box.
- *Settings > Preview > Video picture engine*: **Automatic** (own picture first; if Media Foundation cannot decode the file, the old window engine is tried), *Own picture only*, *Video window only (old engine)*. If a video appears upside down, turn on *Flip the video picture upside down*.
- It needs the same thing every Wine video needs: a decoder behind Media Foundation (Wine's GStreamer plug-ins). If your container has none, the preview says so in plain words (e.g. "No video decoder for this file in this Wine / Winlator container") instead of a black box, and Open starts an external player.
- Limits: sound is played for stereo/mono 16-bit output only (surround files show the picture without sound); audio files still use MCI.

## Optional helpers
- RAR, 7z, bz2, xz etc.: place `7z.exe` (7-Zip) next to the app or install it. Creating RAR needs `rar.exe`.
- ZIP, TAR, TAR.GZ, GZ, ISO extract and ZIP/TAR/TGZ compress are built in.

## Known limitations
- Not compile-tested on real Windows/MinGW by the author; if the Action fails, send the error summary.
- Video preview needs a working decoder in the container (Wine GStreamer / Media Foundation); without one you get a clear message, not a picture. If it stays black switch *Settings > Preview > Video picture engine*.
- PDF preview is text only (no page rendering; scanned/encrypted PDFs show an error).
- Legacy .doc/.xls/.ppt are not previewed (docx/xlsx/pptx only).
- Video thumbnails are an icon with a play badge. The "frames" engine plays surround files without sound; MCI is only used for audio files and as the automatic fallback.
- Free layout editor: elements keep their normal painting; stacking is per group (menu tabs+strip, toolbar, tabs, navigation, list, preview, status), so a button over the file list needs its group brought to front. Items inside a moved band follow it but do not scale with it. Mouse clicks on overlapping areas go to the first control the app tests. Older note: toolbar buttons, bars and extra buttons move/resize freely; the navigation pane docks left/right, the preview panel right/left/bottom and the three top bars reorder - but the file list itself and the window caption/menu tabs cannot be moved, and nothing floats freely (no overlapping panels).
- Winlator backup/restore reads files of the `.wcb` one at a time into memory: a single file bigger than ~700 MB (32-bit) may be skipped and is reported. The paths `Z:\home\xuser-N` were not tested on a real Winlator.
- Defaults-off only applies to a new settings file.
- Previews are built on the main thread, so huge files can stall briefly.
- PNG custom icons appear on an opaque background. ISO support is untested.
- Kruti Dev conversion from the Python original is not ported.
- "Full screen" preview is a borderless topmost window.
