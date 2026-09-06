# ergo-active – agent instructions

ergo-active is a break reminder for Windows and Linux built on libdesktop's
`core`, `platform`, `render` and `ui` libraries. [README.md](README.md)
describes what it does and how to build it.

## Build and test

- Build and test with `CMAKE_BUILD_PARALLEL_LEVEL=2`, through
  `.\dd.ps1 test -L ergo-active` (or `./dd test -L ergo-active` on Linux/macOS).
  Never launch the app (`.\dd.ps1 run`): a second instance signals
  the user's running one to show itself.
- On Linux and macOS, `./dd build` and `./dd test -L ergo-active` drive CMake's
  `linux-debug`/`linux-release` and `macos-debug`/`macos-release` presets. Its
  `ergo_active_offscreen` starts the dashboard over SDL's
  offscreen driver with runtime, settings and data folders of its own, so it
  neither shows a window nor signals a running reminder; launch it no other way.
- `ergo_active_agent` and `ergo_active_mcp` test the MCP server (`-mcp`,
  [docs/mcp.md](docs/mcp.md) and
  [libdesktop's docs/mcp.md](https://github.com/ZacWalk/libdesktop/blob/main/docs/mcp.md)),
  safe beside a running reminder on both systems: a session takes no instance
  lock, neither signalling the reminder nor answering its signal, and it saves
  nothing and installs no tray, as `desktop_activity_store` and `desktop_tray`
  are made for it and libdesktop keeps what it writes to the settings in
  memory, so it reminds in its window.
- `dd.ps1` (Windows) and `./dd` (Linux/macOS) are thin local wrappers over
  `CMakePresets.json`; pinned dependencies are declared in
  `cmake/dd-dependencies.json` and fetched by `cmake/dependencies.cmake`.
- libdesktop is pinned in `cmake/dd-dependencies.json`, the one record of it; a
  sibling `..\libdesktop` checkout is built in its place when present.
- Every target builds with no warnings, at `/W4` with MSVC and `-Wall -Wextra`
  with GCC, and `.clang-tidy` names the bug-finding and performance checks the
  code is kept clean against; a deliberate exception is a
  `// NOLINT(check): reason` on its line.
- `.clang-format` is the layout (tabs, Allman braces, 120 columns).
  `.\dd.ps1 fmt` applies it to `include`, `src` and `tests` only, given
  clang-format on PATH (Visual Studio installs one in `VC\Tools\Llvm\x64\bin`).

## Layers

Each source file in `src/` belongs to one layer:

- `data.h`, `dashboard-layout.h`, `dashboard-policy.h`, `app-services.h` – the
  platform-neutral activity model and file formats, control layout, reminder
  policy, and the service contracts the dashboard talks to.
- `ui-frame.h`, `main.cpp` – the dashboard's menus, content and logic, and the
  application lifecycle on libdesktop's `ui::shell`. The dashboard,
  `main_frame`, is the content under the menu bar: the shell's tree owns it,
  it owns its canvas, slider and numeric editor, and it knows the window by its
  id. The application makes the services before it and reaches it through
  `content()`; nothing keeps a pointer to it.
- `desktop-services.h` – adapters from those contracts to libdesktop's
  app-data, file, settings, clipboard, tray and screen-lock services.
- `win-services.h` – the only Windows code: `GetLastInputInfo`. No other file
  includes a Windows header.
- `linux-services.h`, `linux-services.cpp` – the only Linux code: an X11
  session's idle time and pointer through libX11 and libXss, loaded by name.
  Elsewhere, Wayland included, each sample says activity is unknown.

Generic GUI, tray, settings and file behavior belongs in libdesktop, not here.

## Rules

- Keep the dashboard's charts, stat cards, slider, numeric editor, keyboard
  focus, menus, tray policy and reminders; never replace them with a generic
  list or a placeholder.
- `dashboard_layout::measure()`, called from `main_frame::layout_content`, is
  the only source of control geometry.
- `usage_data::step()` detects breaks and micro-pauses and reports them to
  `daily_stats` through `step_events`; never infer one from a notification.
- `usage_data::age()` counts missed timer periods, restarts and sleep included,
  as idle. A break completed in a gap counts only when the gap began today.
- A sample whose activity is unknown records nothing and raises no reminder;
  the dashboard says so rather than counting the time as rest.
- With no tray installed the window is never hidden, since nothing could bring
  it back: Hide to tray is not offered, closing exits, and reminders and the
  tooltip's status show in the window.
- Usage and history flush every five minutes, at session end, on exit and in
  teardown. `-data:<folder>` keeps both in that folder instead of the user's;
  an agent session given made-up files there is how the README's screenshot is
  taken.
- The graph shows the whole four-hour window at any width, and the slider and
  the box always show the same interval.
- The instance lock is `Local\ergo-active-single-instance`. A second process
  sends the `ergo-active-show-window` signal and exits; never find the running
  instance by its window.
