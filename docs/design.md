# Ergo Active design

The platform owns the event loop; `app.c` owns the dashboard, window and tray for the run. The dashboard policy never
calls the operating system. It gets input from the application and reaches storage, the clock and logging through
`ea_host`, which the unit tests can replace in memory.

## From activity to reminders

The dashboard view's timer calls `ea_period`. Once a full ten-second period has elapsed, it samples native input and
screen lock, then calls `ea_dashboard_apply`. Missed periods age the rolling window as idle; a break completed in the
gap counts toward the day only if its record is still for today. An unknown current sample records neither use nor
rest and cannot raise a reminder. A known locked sample records locked time, not keyboard or mouse activity.

On Windows, a successfully read, unchanged input tick is known idle. A failed tick read or a new tick whose input
cannot be classified is unknown. Windows consumes each observed tick once and refreshes the cursor baseline after
a failure without attributing movement across the gap. Linux and macOS follow the same rule: the first sample, which
has nothing to compare with, a failed idle-time read, and new input whose pointer cannot be read are unknown, not idle.

The model maintains a four-hour window and up to 30 days of daily records; the window keeps three minutes more than
the four hours, to find the start of a break, and the charts and the agent show the four hours. Each period rolls the
day forward at midnight, whether or not its input is known. The dashboard uses the last break, current interval and
activity state to choose its reminder; an overdue break takes precedence over an eye reminder. An eye reminder is due
at each twenty minutes of a stretch and stays due until shown, so a mark passed during a coalesced period or while
reminders are throttled is shown at the next check. Changing the interval rescores today at once.
The application applies the resulting notice and urgency to the tray when available, or to the dashboard and window
title otherwise. The interval slider and text box edit the same dashboard state.

## Lifetime and storage

A normal launch takes the instance lock. A second launch sends the show-window signal and exits; the receiver posts
`EA_POST_SHOW` to the dashboard instead of calling the UI from its thread. A running instance that is shutting down
declines the signal, and the second launch retries for up to ten seconds, taking the lock once the first has released
it. The timer's period starts when the dashboard attaches, before the window opens. The tray uses posted events too.
Closing asks whether to hide or exit only when the tray is installed and the session is not ending.

Policy flushes `history.csv`, then `usage.dat` once `history.csv` has saved, then the `Delay` setting, every five
minutes of timer periods, coalesced ones included, and when the session ends or closes. `usage.dat` saved after
`history.csv` marks what the days have counted: where `usage.dat` is older than `history.csv`, a save stopped between
the two, and loading moves the window on over the time between them as a stretch without a break, counting only the
time since `history.csv` as time away, so a break is neither counted twice nor lost. The storage host stages file writes
next to their destination and replaces each file only after its write succeeds. The dashboard logs failures without
repeating the same consecutive message. An agent session takes no instance lock, installs no tray and disables
persistence; see [the agent tools](mcp.md).

## Where this lives

- `src/app.c`: `start`, `stop`, `ea_period` and `receive_signal`; `src/views.c`: the timer, commands and posted events.
- `src/dashboard.c`: `ea_dashboard_apply`, `ea_dashboard_flush` and `ea_close_decision`; `src/model.c`: usage and
  daily history.
- `src/services.c`: `ea_services_open` and the production `ea_host`; `tests/memory_host.h`: the in-memory host.
- `src/native.h` and `src/native_*.c`: platform input and lock sampling.
