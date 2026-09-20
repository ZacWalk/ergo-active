# ergo-active

[![Build](https://github.com/ZacWalk/ergo-active/actions/workflows/build.yml/badge.svg)](https://github.com/ZacWalk/ergo-active/actions/workflows/build.yml)

A small break reminder for Windows, Linux and macOS: it watches keyboard and
mouse activity, keeps the last four hours of it, sits in the Windows tray, and
reminds you to take regular breaks.

![ergo-active dashboard: today's score and figures, the day as a pie, and the last four hours of keyboard, mouse and breaks](screen-shot.png)

## Features

- **Activity monitoring** — the time since the last input, sampled every ten
  seconds without hooks or drivers: `GetLastInputInfo` on Windows,
  CoreGraphics (`CGEventSourceSecondsSinceLastEventType`) on macOS, and on X11
  the MIT-SCREEN-SAVER extension through libX11 and libXss, loaded when
  present. A locked session or a running screen saver counts as time away; a
  program that keeps the screen saver off, as an SDL game does, reads as
  activity. Wayland reports no other program's input, so there the dashboard
  says activity is unknown and records neither use nor breaks.
- **Break reminders** — a 20–120 minute interval, green, amber and red tray
  urgency, rotating posture tips and the 20-20-20 eye rule; an overdue break
  always wins over the eye reminder.
- **Dashboard** — today's score, active time, next break, breaks and longest
  stretch; today's keyboard, mouse, idle and locked time as a pie; the last four
  hours of keyboard, mouse and breaks as a graph; and a slider and box for the
  break interval.
- **History** — 30 days in `history.csv` and the four-hour window in
  `usage.dat`, in `%APPDATA%\ergo-active` (`$XDG_CONFIG_HOME/ergo-active`,
  `~/.config/ergo-active`, on Linux), or the folder `-data:<folder>` names. Time
  the app spends closed, or the machine asleep, counts as time away. A write that
  fails is logged, not dropped.
- **System tray** (Windows) — urgency icons, a live tooltip, balloon tips, a
  click on the icon that shows the window, and recovery when Explorer
  restarts. **Hide to tray** keeps reminders running; **Exit** stops monitoring
  and reminders. The window's close button asks which to do. Starting a second
  copy shows the running one. When no tray is available, the Hide button is
  absent, closing exits, and the window and its title carry reminders.
- **MCP server** — `ergo-active-64 -mcp` serves the dashboard, out of sight,
  over MCP ([docs/mcp.md](docs/mcp.md) and
  [libdesktop's docs/mcp.md](../libdesktop/docs/mcp.md)),
  with `activity_summary`, `activity_history` and `break_interval_set`.
  A session reads the history and samples activity, but takes no instance lock,
  saves nothing and shows no tray icon, so it runs beside your reminder.

## Building

For an isolated Debug sanitizer run, use `.\dd.ps1 asan -L headless` on Windows
or `./dd asan -L headless` on Linux/macOS. The `asan`, `linux-asan` and
`macos-asan` presets instrument the app, its tests and sibling dependencies
with AddressSanitizer (also fatal UBSan with GCC). The executable stays in
`build/<preset>/exe` instead of overwriting a normal Debug build.

### Windows

Visual Studio with the Desktop C++ workload (for its C compiler); `dd.ps1` finds it, CMake and Ninja.

```powershell
.\dd.ps1 build                 # Debug and Release
.\dd.ps1 test -L ergo-active   # headless tests (-L headless: the same)
```

`exe\ergo-active-64.exe` (Debug adds `d`) links
[libdesktop](../libdesktop/README.md) at the revision pinned in
`cmake\dd-dependencies.json`, or a sibling `..\libdesktop` checkout. The C
suites (`ergo-active-usage`, `ergo-active-dashboard`, `ergo-active-input`) cover the rolling window,
history and failure reporting, the dashboard's view, the shared input model, and reminder policy;
other tests check the embedded PerMonitorV2 manifest and the agent session.
None shows a window, and
`ctest --preset debug -L headless -V --no-tests=error` reruns them without
building (`release` for Release). Do not run `.\dd.ps1 run` unattended:
it starts the app, which signals your running reminder to show itself.

### Linux and macOS

Linux (x64, GCC 13+, CMake 3.21+, Ninja and libdesktop's Linux dependencies;
with libX11 and libXss headers the X11 activity source is built in) and macOS
(Xcode Command Line Tools, CMake and Ninja) build with `./dd` or CMake's
presets (`linux-debug`, `linux-release`, `macos-debug`, `macos-release`):

```sh
cmake --preset linux-debug                     # or linux-release / macos-debug / macos-release
cmake --build --preset linux-debug
ctest --preset linux-debug -L ergo-active
./build/linux-debug/ergo-active-64d            # ergo-active-64 in Release
```

The executable stays in the build tree. The label adds `ergo-active-offscreen`:
the dashboard on SDL's offscreen driver for two seconds, with runtime, settings
and data folders of its own, so it neither shows nor meets a running reminder,
then SIGTERM, which must end it cleanly; the agent test uses the same folders.
Under WSL, build from the Linux file system: configure with
`-B ~/.cache/ergo-active/linux-debug`, then use `cmake --build` and
`ctest --test-dir` on that directory. X11 shows `src/res/app-icon.bmp` as the
window's icon; Wayland takes it from a desktop launcher, which ergo-active does
not install.

### Icons

`python tools\generate_icon.py` regenerates `src\res\ergo-active.ico` (nine
sizes), `src\res\app-icon.icns` (macOS), and `src\res\app-icon.bmp`, Linux's
128-pixel window icon; `--check` verifies without writing, `--output
tmp\icon-128.png --size 128` exports another size, and `--variant tray-green`
(`tray-amber`, `tray-red`) with `--output` the tray's check-and-disc motif. It
needs only Python 3.9+ and the vendored `tools\iconlib.py`.

See the [design](docs/design.md) for how samples become reminders and how the
dashboard saves its history.

## License

[MIT](LICENSE). The executable includes
[libdesktop](https://github.com/ZacWalk/libdesktop), which is licensed under the
Mozilla Public License 2.0: anyone distributing the executable must tell its
recipients where to get libdesktop's source code, including any changes made to
it. `tools/iconlib.py` is vendored from libdesktop under the same licence.
