# ergo-active

A break reminder for Windows, Linux and macOS that samples keyboard and mouse activity and reminds the user to take
breaks: a C17 application on libdesktop's platform and views UI, with the prefix `ea_`. The workspace's shared rules
are in [dd's docs](../dd/README.md); this file holds what is particular to ergo-active.

## Commands

Run from the repository root: `.\dd.ps1 <command>` in PowerShell on Windows, `./dd <command>` on Linux and macOS.
Arguments after a build command go to `cmake --build`, and after a test command to `ctest`.

| Task | Command |
| --- | --- |
| Build Debug and Release | `.\dd.ps1 build` (`debug` or `release` for one) |
| Test, headless | `.\dd.ps1 test-debug` (`test-release`, `test` for both) |
| This repository's tests | `.\dd.ps1 test-debug -L ergo-active` |
| One test, after a build | `ctest --preset debug -R ergo-active-dashboard` (`linux-debug`, `macos-debug` elsewhere) |
| One case | `build\debug\ergo-active_tests.exe --data tests "dashboard.unknown_activity"`; `--list` names them |
| Sanitizers | `.\dd.ps1 asan -L headless` (AddressSanitizer, and fatal UBSan with GCC) |
| Format | `.\dd.ps1 fmt` (`src` and `tests`) |
| Analysis, after a Debug build | `pwsh ..\tools\analyze.ps1 -Project ergo-active`; `-Tidy` runs `.clang-tidy` instead |
| Icons | `python tools\generate_icon.py` rewrites `src\res`'s icons; `--check` compares without writing |
| Remove the builds | `.\dd.ps1 clean` |
| MSVC's environment in this shell | `.\dd.ps1 env` (Windows only) |

## Layout

- `src/app.c` owns state, the timer, tray and instance lock; `src/main.c` starts the platform.
- `src/views.c` owns view definitions, commands and the tray menu; `src/agent.c` owns the MCP tools.
- `src/dashboard.c` owns reminder policy; `src/model.c` owns the input model, storage and scoring; `src/chart.c` draws
  the charts.
- `src/saver.c` is the writer: the periodic saves, made on a strand and posted back to the dashboard.
- `src/services.c` fills `ea_host` for persistence and time; `src/native.h` is the platform-specific input seam.
- `tests/`: one program, `ergo-active_tests`, runs the suites `usage`, `dashboard` and `input` over `memory_host.h`, an
  `ea_host` in memory. `test_mcp_session.py` drives an agent session; `run-until-term.sh` and `manifest.cmake` are the
  offscreen and manifest tests.
- `tools/generate_icon.py` generates `src/res` with `iconlib.py`; `include/dd.h` and `tests/dd_test.h` are dd's copies.

## Rules

- **One state**: `ea_app_state()` returns the run's static state. Restore `scratch` and `agent_arena` after use and
  free them in `stop`; allocate through `sys_heap_allocator()` ([memory.md](../dd/docs/memory.md#the-rules)).
- **Policy is pure**: `dashboard.c` and `model.c` reach files, the clock, the setting and the log only through
  `ea_host`, which `services.c` fills and `tests/memory_host.h` fakes. Put behaviour there, and test it there.
- **System calls are fenced** in `native_*.c`, the only files with a system header or a platform test; what any
  application could use belongs in libdesktop ([c.md](../dd/docs/c.md#the-operating-system-and-fenced-files)).
- **Thread hand-off**: `receive_signal` only posts to the dashboard; it never calls the UI. The writer in `saver.c` posts
  each save's outcome to the dashboard's view, and the loop applies it ([design.md](docs/design.md#lifetime-and-storage)).
- **Sampling**: `ea_period` samples only once a period has elapsed. Keep missed periods, unknown input and lock
  distinct ([design.md](docs/design.md#from-activity-to-reminders)).
- **One instance**: the lock is `ergo-active`, and a second copy sends `ergo-active-show-window` and quits. Never look
  for the running copy by its window.
- **An agent session** takes no lock, shows no tray, saves no history (`ea_services_open` with `saves` false) and keeps
  its settings in memory; Exit is refused to agents ([apps.md](../dd/docs/apps.md#agent-mode)).
- **Views**: `views.c`'s definitions are the only control geometry, with one callback per view; the slider and the box
  show one interval, `ea_delay` ([apps.md](../dd/docs/apps.md#views-in-slots)).
- **A call a library lacks** is worked around in the application and marked at the work-around with a comment,
  `NEEDS <lib>: <the call's signature> - <what it does>`, as `ea_tray_heard` in `app.c` is.
- **Warnings are errors** under `cmake/dd-c.cmake` ([c.md](../dd/docs/c.md#warnings)).
- **Tests** touch only folders of their own ([testing.md](../dd/docs/testing.md#what-a-test-may-touch)).

## Boundaries

- **Always:** keep policy in `dashboard.c` or `model.c` and test it through `tests/memory_host.h`; give a session you
  start a folder of its own with `-data:<folder>`.
- **Ask first:** changing the layout of `usage.dat` or `history.csv`, the `Delay` or `window_rect` settings, the lock
  or signal names, an MCP tool's name, tier or arguments, the libdesktop pin in `cmake/dd-dependencies.json`, or
  `include/dd.h`.
- **Never:** launch the application (`.\dd.ps1 run`, or its executable) unattended: it signals the user's running
  reminder to show itself, or becomes the reminder and saves to the user's data. Use the headless tests, or an agent
  session (`-mcp`), which takes no lock and saves no history.
- **Never:** call the operating system outside `native_*.c`; declare the call in `native.h`, or add it to libdesktop
  when every application could use it.
- **Never:** edit dd's copies; change the master and sync ([dd-h.md](../dd/docs/dd-h.md#changing-it)).

## Before finishing

1. Build: `.\dd.ps1 build`. Warnings are errors.
2. Test what the change touches: `.\dd.ps1 test-debug -R ergo-active-dashboard` (`-usage`, `-input`, `-agent`, `-mcp`);
   then `.\dd.ps1 test`.
3. Sanitizers, which CI does not run: `.\dd.ps1 asan -L headless`.
4. Format: `.\dd.ps1 fmt`.
5. A change to an MCP tool, the view's fields or a command updates [docs/mcp.md](docs/mcp.md) and
   `tests/test_mcp_session.py`.
6. Report the commands you ran, what failed, and the platforms you did not check: CI builds Windows Release alone.

## Documents

| Read | When |
| --- | --- |
| [README.md](README.md) | for what the application does, and the Linux, macOS and icon notes |
| [docs/design.md](docs/design.md) | before changing sampling, reminders, lifecycle, tray behavior or storage |
| [docs/mcp.md](docs/mcp.md) | before changing an MCP tool, the view's fields or a command's tier |
| [../libdesktop/docs/mcp.md](../libdesktop/docs/mcp.md) | for the agent session's switches, tiers and generic tools |
| [../libdesktop/docs/ui.md](../libdesktop/docs/ui.md) | before changing a view, a command or the tray menu |
| [../libdesktop/docs/platform.md](../libdesktop/docs/platform.md) | before changing the window, the tray or the run |
| [../dd/docs/apps.md](../dd/docs/apps.md) | before changing how the application is put together |
| [../dd/docs/memory.md](../dd/docs/memory.md) | before allocating, or handing data to another thread |
| [../dd/docs/threads.md](../dd/docs/threads.md) | before adding work off the UI thread |
| [../dd/docs/testing.md](../dd/docs/testing.md) | before adding a test |
| [../dd/docs/build.md](../dd/docs/build.md) | for the wrappers, the checks and analysis |
| [../dd/docs/c.md](../dd/docs/c.md) | for the C rules |
