# FujiNet Go Apple II — desktop

A self-contained Apple II with FujiNet built in. One shared C session core
plus four native frontends: GTK4/libadwaita on GNOME, Qt6 Widgets on KDE,
AppKit on macOS and Win32 on Windows.

Emulation is AppleWin's libretro core, and KEGS for the Apple IIgs. FujiNet is not a subprocess: the
firmware is built as a shared library, `dlopen`'d into the process, and joined
to the emulator over loopback TCP 1985 as a SmartPort-over-SLIP device in
slot 7 — the slot the Apple //e autostart ROM scans before the Disk ][ in
slot 6, so the machine boots straight into FujiNet's CONFIG.

This is the second member of the FujiNet Go desktop family;
[`fujinet-go-adam-desktop`](https://github.com/FujiNetWIFI/fujinet-go-adam-desktop)
is the model repository, and its `PORTING.md` is the specification this
follows.

> **Status: in progress.** The machine boots into FujiNet's CONFIG, paced to
> display vsync, with keyboard, joystick and paddle input, disk/ROM import, and a 6502
> debugger with its own native window on all four frontends. Linux, macOS,
> Windows and both flatpaks are green in CI, which also builds the Windows
> installer and the macOS bundle and can cut a release. Still to come: code
> signing for the macOS bundle. See `TODO`.

## Built-in Help

**Help ▸ FujiNet Go Apple II Help** (Ctrl+Shift+H, ⌘? on a Mac) opens a
searchable Help, and the Help buttons in Preferences, the debugger and the
console log open the topic for what they show. The text is
[data/help/help.md](data/help/help.md), which GitHub shows as it is; the build
embeds it and every frontend lays it out natively.

## Apple IIgs

**Model ▸ Apple IIgs** runs a IIgs on KEGS: 1, 2.8, 8, 16, 32, 64 or 128 MHz or
unlimited, 0 to 14 MB of expansion memory, ROM 01 (embedded) or ROM 03 (import
your own), super hi-res as the AppleColor RGB monitor showed it or in sharp pixels,
with or without the border, Ensoniq sound, the ADB
keyboard (left Alt is Command, right Alt is Option) and mouse (click the picture;
Ctrl+End lets go), a saved battery RAM and clock, and two each of 3.5", 5.25" and hard
disk drives. FujiNet is in slot 7 and answers standard and extended SmartPort
calls, so GS/OS can use its disks. The debugger is a 65816 one while a IIgs runs.

## External FujiNet

A switch in Preferences (Windows Apple II: `FujiNet ▸ Connection`) skips the built-in FujiNet and listens on an address:port you enter, e.g. `0.0.0.0:1985`; point the other FujiNet instance at it.

## Building

```sh
git clone https://github.com/FujiNetWIFI/fujinet-go-apple2-desktop
cd fujinet-go-apple2-desktop
cmake -B build -G Ninja
cmake --build build
./build/frontends/gnome/fujinet-go-apple2-gnome
```

No preparation step: the build provides its own dependencies. `git clone`
without `--recurse-submodules`, a source tarball with no git metadata, and a
flatpak build all end up with a usable checkout. CI deliberately does nothing
to prepare the tree, so this promise is tested on every push.

Build dependencies: CMake ≥ 3.20, Ninja, a C99/C++17 compiler, Python 3,
SDL3, zlib, and Boost headers (header-only — no compiled Boost is linked). The
GNOME frontend additionally needs libadwaita ≥ 1.4 / GTK ≥ 4.10, and the KDE
one Qt6 ≥ 6.4 Widgets. WebKitGTK 6.0 and QtWebEngine are optional; without
them the FujiNet web UI opens in the system browser.

### Useful options

| Option | Default | Meaning |
|---|---|---|
| `FRONTEND` | `all` | `gnome`, `kde`, `macos`, `windows`, `all`, `none`. `all` considers only the host's viable frontends. |
| `WITH_FUJINET` | `ON` | Build and embed the FujiNet runtime. |
| `WITH_WEBVIEW` | `ON` | Embed the FujiNet web UI rather than opening a browser. |
| `WITH_APPLE_ROMS` | `ON` | Embed the Apple II system ROMs (see `COMPLIANCE.md`). |
| `APPLEWIN_SRC` | — | Build against an out-of-tree AppleWin checkout instead of the pinned submodule. |
| `FUJINET_SRC` | — | Likewise for the FujiNet firmware. |
| `KEGS_SRC` | — | Likewise for the repository that carries KEGS. |
| `APPLEWIN_RESTAGE` | `OFF` | Re-stage AppleWin — how to pick up uncommitted edits in an `APPLEWIN_SRC` checkout. |

Developing against local checkouts:

```sh
cmake -B build -G Ninja \
      -DAPPLEWIN_SRC=$HOME/Workspace/AppleWin \
      -DFUJINET_SRC=$HOME/Workspace/fujinet-pc-apple2 \
      -DAPPLEWIN_RESTAGE=ON
```

`third_party/fujinet-firmware` is pinned to a fixed commit (`FUJINET_COMMIT` in
`cmake/Dependencies.cmake`), not tracked live. To pull in newer upstream
firmware:

```sh
tools/fujinet/update-fujinet-firmware.sh        # defaults to origin's master
tools/fujinet/update-fujinet-firmware.sh v1.7.0 # or any branch/tag/commit
```

This only moves the submodule and the pin (staged, not committed) and prints
the commits it pulled in. `build-fujinet-desktop.sh`'s patches are anchored to
exact upstream text, so rebuild (`cmake --build build --target
fujinet-runtime`) and run ctest before committing the bump — a broken anchor
fails loudly there.

## Apple II system ROMs

The Apple II ROMs are Apple copyrighted firmware and are **not** freely
licensed.

- **`WITH_APPLE_ROMS=ON`** (the default) compiles them in, which is what makes
  the machine boot out of the box. AppleWin itself has shipped this way for
  over a decade of continuous public use, and this project follows that
  precedent: CI builds and every published release use this configuration.
- **`WITH_APPLE_ROMS=OFF`** builds without them. Supply your own with
  **Import System ROMs…**, which copies them into
  `~/.local/share/fujinet-go-apple2/roms` (override with `APPLE2_ROM_DIR`).
  AppleWin looks ROMs up by exact filename, so keep the names
  (`Apple2e_Enhanced.rom`, `DISK2.rom`, …). FujiNet still works with no ROMs
  at all — its SmartPort card firmware is not Apple's and stays embedded.
  An Apple IIgs ROM is recognised by its size (128 KB ROM 01, 256 KB ROM 03),
  whatever its name.
  This is for anyone who cannot embed Apple's firmware under their own
  packaging policy (a Linux distribution, most notably); CI keeps it built
  and tested via the `linux` job's `build-noroms` step even though nothing
  published from this repository uses it.

See `COMPLIANCE.md` for the reasoning and how the `OFF` build is enforced.

## Keyboard

Everything goes to the Apple II except **F9** (the Controllers window; inside
the debugger it toggles a breakpoint), **F10** (menu), **F11** (fullscreen) and
**F12** (debugger). In particular **Alt is not passed to the window manager** —
the Alt keys are Open Apple and Closed Apple, and they are the game port's
buttons 0 and 1.

On macOS the Apple keys are the two **Option** keys, not Command: Command is
how every menu shortcut on the system is typed, and swallowing it would cost
you ⌘Q and ⌘W. Full screen is ⌃⌘F.

In the debugger: **F5** run/stop, **F7** step into, **F8** step over,
**Shift+F8** step out, **Shift+F7** step a frame, **F9** toggle a breakpoint,
**F12** show/hide. Its tabs are Console (type `help`), Disassembly (click the
gutter for a breakpoint), Memory (Go To, search, poke), Breakpoints (execute,
read and write, address ranges including the `$C0xx` soft switches,
conditions that can use `value`, `addr` and `old`), Watches, Slots & I/O (the
cards, the memory map as the CPU sees it now, and the soft switches), Trace,
History, Video and FujiNet. A registers strip under every tab edits A, X, Y,
P, SP and PC. Read and write breakpoints see data accesses only: opcode and
operand fetches, stack pushes and pulls, and indirect-pointer fetches are not
watched. The Video tab shows the **Screen** as displayed, or **Decoded** video
memory (text 40/80, lo-res, double lo-res, hi-res, double hi-res, mixed, either
page) either following the soft switches or a mode you choose, which shows the
buffer a program is drawing into before it flips to it; hover a byte to see
what it holds, click to pin it, double-click to break on writes to it. Its
Switches table shows when each video soft switch last changed. The Memory tab's
**Bank** chooser shows main RAM, aux RAM, the language-card banks and ROM
without flipping soft switches (`aux:$0400` works in Go To and the console).
**Pop Out** detaches the current tab into its own window.

The debugger's **FujiNet** tab shows every SmartPort packet between the
Apple II's card and FujiNet, both ways, with hex: each request, its reply
(or its timeout), and the device names learned from DIB replies. It records
from the moment the session starts, so it also holds what happened before the
window was opened. Identical exchanges in a row fold into one line with a
count.

## Controllers

**F9** (⌘K on a Mac; **View ▸ Controllers**) opens the Controllers window: the
game port as the real hardware looks. It is a **Joystick** (the cream Apple
joystick of the //e and //c with its two orange buttons and black stick, in
**Beige (IIe)** or **Platinum (IIc)** colours, dragged proportionally with the
mouse) or two **Paddles** (the Apple Hand Controllers: drag or scroll the knob).
**Reset** and **Power Cycle** buttons sit under the picture, and a **Keyboard**
check box adds the Apple //e's own 63-key keyboard (Shift and Control latch,
Caps Lock toggles, Open and Option are buttons 0 and 1). Held controls light up,
whoever holds them.

**Map** rebinds a key or gamepad button to a control, **Clear** removes it,
**Defaults** restores them and **Show bindings** prints them on the controls.
Alt, Meta, Super, F9, F11 and F12 cannot be bound. By default the numeric
keypad is the joystick (4 6 8 2 steer, 0 and Enter are buttons 0 and 1), and in
paddles mode 7 9 5 are paddle 0 and 1 3 . are paddle 1.

| Gamepads | |
|---|---|
| Hot-plug | pads (and plain USB joysticks, such as Apple II joystick adapters) attach as they are plugged in; a message shows when one comes or goes |
| Port | each pad plays *Automatic*, *Joystick*, or in paddles mode *Paddle 0* / *Paddle 1*; explicit choices are remembered by the pad's identity (`pad_assign`) |
| Unplug | a pad that is unplugged or moves lets go of everything it held |
| Settings | **Preferences ▸ Input** (View ▸ Input Settings… on Windows): controller, joystick colour, Enable gamepads, a row per pad, Reset Controls |

The machine's game port carries one joystick or two paddles; there is no second
joystick. There is no Reset to CONFIG button (Power Cycle boots CONFIG), and Stop
in Debugger has a button nowhere: bind a key to it.

## Diagnostics

| Variable | Effect |
|---|---|
| `APPLE2_PACE_LOG=1` | once-per-second frame pacing: fps, frames behind, frames on vsync |
| `APPLE2_ROM_DIR` | where a `WITH_APPLE_ROMS=OFF` build reads system ROMs |
| `APPLE2_OPEN_DEBUGGER=1` | open the debugger window at launch |
| `APPLE2_OPEN_CONTROLLERS=1` | open the Controllers window at launch |
| `APPLE2_OPEN_PREFS=Input` | open Preferences on a page at launch (GNOME and KDE) |
| `APPLE2_OPEN_INPUT_SETTINGS=1` | open Input Settings at launch (Windows) |
| `APPLE2_DEBUGGER_VIEW=N` | open the Video tab on page N (0 = text page 1, 4 = hi-res page 1) |
| `APPLE2_DEBUGGER_VIDEO_VIEW`, `_MODE`, `_PAGE`, `_OVERLAYS`, `_ZOOM`, `_SECTION` | Video tab capture hooks (`screen`/`decoded`, mode, page, overlay names, zoom, section) |
| `APPLE2_VIDEO_PIN=x,y` | pin a point of the Video picture (zoomed picture pixels) on open |
| `APPLE2_WATCH`, `APPLE2_WATCH_BREAK`, `APPLE2_MEM_GOTO`, `APPLE2_HISTORY`, `APPLE2_POPOUT` | debugger capture hooks: add a watch, break on its change, jump Memory, record history, pop the tab out |
| `APPLE2_DEBUGGER_TAB` | open the debugger on a tab: a number, or the start of its name (`disassembly`, `memory`, `slots`, `video`, `fujinet`, ...) |
| `FUJINET_LIB` | explicit path to `libfujinet.so`/`.dylib`/`.dll` |
| `FUJINET_WEBUI_BIND` | override the web admin bind address (default `127.0.0.1`) |

## Debugging FujiNet firmware

`libfujinet.so` is `dlopen`'d into the emulator process, not run as a
subprocess, so gdb can attach to it exactly like any other shared library once
it's loaded — the only reason this normally isn't useful is that the runtime
is always built Release, with no debug info. Build a Debug copy instead:

```sh
FN_DEBUG=1 tools/fujinet/build-fujinet-desktop.sh
FUJINET_LIB=tools/fujinet/work/out/libfujinet.so gdb --args \
    ./build/frontends/gnome/fujinet-go-apple2-gnome
```

`FUJINET_LIB` (see Diagnostics above) points the session at that build instead
of whatever CMake normally provides, so the two can coexist — no need to
rebuild the main app. Because the library loads part-way through startup, set
breakpoints after it's mapped (`catch load libfujinet.so` before `run`, or
just interrupt with Ctrl-C once FujiNet's console output appears and set them
then). `FN_DEBUG=1` forces a rebuild if the tree was last built Release (and
vice versa), so switching back just needs a plain
`tools/fujinet/build-fujinet-desktop.sh`.

## Packaging and releases

| Platform | Artifact | Built by |
|---|---|---|
| Linux | `.flatpak` bundle, one per frontend | `build-aux/flatpak/online.fujinet.go.apple2.{gnome,kde}.yml` |
| Linux | `.deb`/`.rpm`/`.tar.gz`, one per frontend | the `linux-packages` CI job (CPack) |
| macOS | `.app` bundle, zipped with `ditto` | the `macos` CI job |
| Windows | portable folder **and** an NSIS installer (per-user, no UAC) | the `windows` CI job + `build-aux/windows/installer.nsi` |

The macOS bundle is **unsigned**: Gatekeeper blocks it on first launch until
it is opened from the right-click menu. Signing and notarisation need an Apple
Developer identity in the repository secrets.

The Windows frontend has no native host here, so it is developed by
cross-compiling with `cmake/toolchains/mingw-w64.cmake` and smoke-testing
under wine — the header of that file is the full recipe, including the
zlib and Boost shims the cross sysroot lacks. CI then builds it natively
under MSYS2/UCRT64 and checks the **import table** of both the `.exe` and
`fujinet.dll` against a system-DLL whitelist (`objdump -p`, not `ldd`, which
resolves against the build machine's `PATH` and will happily call a missing
dependency satisfied).

### Cutting a release

The version lives in `project(... VERSION)` in `CMakeLists.txt` and nowhere
else. Bump it, add a matching `<release version="…">` to every
`frontends/*/data/*.metainfo.xml`, then push a `v<version>` tag. The release
job refuses to publish if the tag, `CMakeLists.txt` and the metainfo disagree,
and creates the release as a **draft** so the notes can be written before it
goes out.

| Asset | Contents |
|---|---|
| `fujinet-go-apple2-gnome-<version>-Linux.{deb,rpm,tar.gz}` | the GNOME frontend, packaged with CPack |
| `fujinet-go-apple2-kde-<version>-Linux.{deb,rpm,tar.gz}` | the KDE frontend, packaged with CPack |
| `FujiNet-Go-Apple2-<version>-macos.zip` | the `.app` bundle (SDL and FujiNet inside) |
| `FujiNet-Go-Apple2-<version>-windows.zip` | the exe, `fujinet.dll`, and the `fujinet/` runtime tree |
| `FujiNet-Go-Apple2-<version>-windows-setup.exe` | NSIS installer (per-user, no admin rights) |
| `FujiNet-Go-Apple2-<version>-gnome.flatpak` / `-kde.flatpak` | single-file bundle: `flatpak install ./…flatpak` |

## Layout

```
cmake/        dependency provisioning, AppleWin and KEGS staging, FujiNet runtime
core/
  include/    apple2session.h -- THE frontend contract
  applewin/   the libretro host; the only TU that includes AppleWin headers
  iigs/       the KEGS host, its SmartPort card and SLIP listener, the ROM
  src/        session, pacing, settings, paths, input, audio, gamepad, FujiNet
  tests/      ctest suite
frontends/    one directory per native toolkit
tools/        AppleWin and KEGS staging patches, FujiNet build recipe, icons, debugger font
third_party/  pinned submodules
```

## Licence

GPL-3.0-or-later. See `COMPLIANCE.md` for per-component provenance.
