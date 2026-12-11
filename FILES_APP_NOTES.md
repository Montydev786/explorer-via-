# Files (WinShellFM) as the explorer.exe file manager

Your Files app is now the folder window of explorer.exe. Opening a folder from the taskbar's File Explorer
button, the Start panel, a Start tile, `explorer.exe /root,...` or `explorer.exe /select,...` shows Files.

## How it is wired (and why it is a separate exe)

* `winshellfm.exe` is your `winshell_fm.c` built by the same GitHub workflow with plain mingw-w64 and the
  exact flags/fallbacks of your own workflow (static, only Windows' own DLLs). It is **not** compiled inside
  Wine's tree: 866 KB of independent code built against Wine's headers and CRT would risk breaking the
  explorer.exe build and behaving differently from the version you already tested.
* `setup_explorer.exe` embeds it and installs `winshellfm.exe` **next to each explorer.exe** (same
  architecture): `C:\windows`, `system32`, `syswow64`.
* explorer.exe, started as a file manager, looks for it (1: registry `FileManagerPath`, 2: next to itself,
  3: system dir, 4: Windows dir, 5: `%ProgramFiles%\Files (Winlator Wine)\WinShellFM.exe`) and starts it with
  `--open "<folder>"`, `--select "<file>"` or no argument, then exits.
* **Safe fallback**: if Files is missing, `BuiltinFileManager` is on (Settings > Start), the folder is a shell
  location Files does not understand (Control Panel, ...), or Files exits with an error within 2.5 s, Wine's
  built-in window opens exactly as before. Files is single-instance: a second request is passed to the
  running window (new tab) and exits with code 0.

## What is in your app, unchanged

Everything except the three items below: tabs, ribbon / menu bar / command strip, the looks (Windows, macOS,
Ubuntu, Commander) and Styles, navigation pane, Recycle Bin, copy/move/delete with parallel progress panels,
archives (zip/tar/gz/iso built in, 7-Zip/WinRAR when installed, browse archives as folders), Winlator Backup,
Games tab, desktop shortcuts, icon libraries, custom icons, context-menu editor, locked views, settings,
backup of the app settings, crash guard. Settings are shared with the stand-alone app
(`%ProgramData%\WinShell\fm_config.json`).

## What the "explorer edition" removes or limits

1. **Layout editor removed**: the free layout editor, the on-screen editor, layout themes, the layout
   options window, the per-button icon/colour editor and the ribbon/command-strip editor. Their menu entries
   and the Settings button are gone and every entry point is blocked (the code stays compiled but cannot be
   reached). The simple "Navigation pane on the right side" setting is kept.
2. **Preview = icon + properties only**: selecting a file or folder shows its big icon and its details
   (name, type, location, size, dates, attributes). No text, picture, video, audio, PDF, Word/Excel/PowerPoint
   or archive content preview, no "preview with an app". The panel is called *Details*, the Settings tab
   *Info panel*. Thumbnails in the file list (Icons view) are a separate feature and still work.
3. **No separate Viewer window**: "Open in Viewer" and `--viewer` are disabled.

Added: `--select <file>` (open the file's folder with the file selected; works when Files is already open).

## Honest status

* Not compiled or run here. The edits to `winshell_fm.c` are 25 small exact-match replacements; I verified
  that braces, parentheses and brackets balance exactly as in the original, but a compiler has not seen it.
* Your Files build on GitHub already worked with these flags, so its build step should behave the same.
  `app.ico` was not among the files you sent: without it the exe is built without an icon (a warning).
* Your stand-alone `WinShellFM_Setup` installer (setup.c / setup.rc) is not used here; `setup_explorer.exe`
  replaces it. Keep it in your own repo if you still want the stand-alone app.
* Maximizing respects the taskbar only if Wine honours `SPI_SETWORKAREA` (see TASKBAR_SETTINGS_NOTES.md).
