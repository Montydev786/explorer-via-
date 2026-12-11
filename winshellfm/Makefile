# Files (WinShellFM) - explorer edition. Local build with MinGW-w64; the GitHub workflow does the same.
#   make           -> winshellfm_x86.exe and winshellfm_x64.exe
# Put your app.ico next to this file (without it the exe is built without an icon).
CFLAGS = -O2 -s -std=gnu11 -w -Wno-error=incompatible-pointer-types -Wno-error=int-conversion -Wno-error=implicit-function-declaration
LIBS = -lgdi32 -luser32 -lshell32 -lcomdlg32 -lcomctl32 -lole32 -luuid -lshlwapi -ladvapi32 -lmsimg32 -lwinmm -static

all: winshellfm_x86.exe winshellfm_x64.exe

ifneq ($(wildcard app.ico),)
RES_X86 = app_x86.o
RES_X64 = app_x64.o
app_x86.o: app.rc app.ico
	i686-w64-mingw32-windres app.rc -O coff -o $@
app_x64.o: app.rc app.ico
	x86_64-w64-mingw32-windres app.rc -O coff -o $@
endif

winshellfm_x86.exe: winshell_fm.c $(RES_X86)
	i686-w64-mingw32-gcc $(CFLAGS) -municode -mwindows winshell_fm.c $(RES_X86) -o $@ $(LIBS)

winshellfm_x64.exe: winshell_fm.c $(RES_X64)
	x86_64-w64-mingw32-gcc $(CFLAGS) -municode -mwindows winshell_fm.c $(RES_X64) -o $@ $(LIBS)

clean:
	rm -f winshellfm_*.exe app_*.o

.PHONY: all clean
