# Ergo Active design

The platform owns the event loop; `app.c` owns the dashboard, window and tray for the run. The dashboard policy never
calls the operating system. It gets input from the application and reaches storage, the clock and logging through
`ea_host`, which the unit tests can replace in memory.

## From activity to reminders

The dashboard view's timer calls `ea_period`, and it keeps running while the window is hidden or minimised. Once a full
ten-second period has elapsed, `ea_period` samples native input and screen lock, then calls `ea_dashboard_apply` with the
periods that have passed. A late callback delivers its periods at once: they are one sample, and the window ages over
their whole span.

A missed period is judged by the sample that follows it. Where that sample is known, the missed periods were idle: they
age the rolling window as idle, and a break they complete counts on the local day it completed in. Where it is unknown,
they are neither use nor rest, and no break can come of them. A known locked sample records locked time and counts as
rest, not keyboard or mouse activity. An unknown current sample records nothing and cannot raise a reminder. The day's
ticks, score and pie count the sampled periods only.

Every platform classifies its input with one pure model in `model.c`. `ea_input_observe` decides whether an account of
input is new, `ea_input_split` tells mouse from keyboard where the system gives one last-input time (Windows: the pointer
moved, so it was the mouse; otherwise the keyboard), and `ea_input_classify` gives the sample. The platform files only
read the system and pass those facts on. A sample is unknown where either kind is: the first sample, which has nothing to
compare with; a failed read; and new input whose pointer cannot be read. Otherwise it is known, and idle where nothing is
new. Windows consumes each tick once, and after a failed read it drops the pointer's place, so movement across the gap is
not counted as activity. Linux and macOS ignore a repeated report of one event within a short jitter margin.

The model maintains a four-hour window and up to 30 days of daily records; the window keeps three minutes more than
the four hours, to find the start of a break, and the charts and the agent show the four hours. Each period rolls the
day forward at midnight, whether or not its input is known. A break counts on the local day it completed in, whether a
live sample completed it, missed periods did, or it completed while the application was closed. The dashboard uses the
last break, current interval and activity state to choose its reminder; an overdue break takes precedence over an eye
reminder. An eye reminder is due at each twenty minutes of a stretch and stays due until shown, so a mark passed during a
coalesced period or while reminders are throttled is shown at the next check. A balloon waits until more than three
whole minutes of known input have passed since the last one, and the periods a coalesced callback covers count as that
time. Changing the interval rescores today at once.
The application applies the resulting notice and urgency to the tray when available, or to the dashboard and window
title otherwise. The interval slider and text box edit the same dashboard state.

## Lifetime and storage

A normal launch takes the instance lock. A second launch sends the show-window signal and exits; the receiver posts
`EA_POST_SHOW` to the dashboard instead of calling the UI from its thread. A running instance that is shutting down
declines the signal, and the second launch retries for up to ten seconds, taking the lock once the first has released
it. The timer's period starts when the dashboard attaches, before the window opens. The tray uses posted events too.
Closing asks whether to hide or exit only when the tray is installed and the session is not ending.

Every five minutes of timer periods, coalesced ones included, a save is due. The writer (`src/saver.c`) makes it on a strand
of the platform's task scheduler, so the loop does not wait for the disk: the loop takes a snapshot of the dashboard, which
the save's job owns, and hands it over; a job still waiting is replaced by the newer one. The writer publishes
`history.csv` first and `usage.dat` only once `history.csv` has saved, then posts the outcome to the dashboard's view. The
loop applies an outcome only while it is the latest save made, so an older save cannot report over a newer one. The
`Delay` setting is saved with a save when it has changed. A save the writer cannot take while it runs waits for the next
save point; where no writer runs, the loop saves it itself. Stopping the application, or a session ending, stops the
writer, waits for the save in progress, and then saves on the loop: a bounded write of two small files.

`usage.dat` saved after `history.csv` marks what the days have counted: where `usage.dat` is older than `history.csv`, a
save stopped between the two, and loading moves the window on over the time between them as a stretch without a break,
counting only the time since `history.csv` as time away, so a break is neither counted twice nor lost. The storage host
stages file writes next to their destination and replaces each file only after its write succeeds.

Days are kept by date, and a clock set back to a day already held takes that day's record up again, so no day is
repeated. A history row that is damaged or repeats a day is not loaded, and a damaged `usage.dat` starts an empty window.
The dashboard logs each of these once as it opens, and it logs a failing save once until that store saves again. An agent
session takes no instance lock, installs no tray and disables persistence; see [the agent tools](mcp.md).

## Where this lives

- `src/app.c`: `start`, `stop`, `ea_period` and `receive_signal`; `src/views.c`: the timer, commands and posted events.
- `src/dashboard.c`: `ea_dashboard_apply`, the save's snapshot, outcome and flush, and `ea_close_decision`.
- `src/model.c`: the input model (`ea_input_observe`, `ea_input_split`, `ea_input_classify`), the usage window, the daily
  history and `ea_publish`.
- `src/saver.c`: the writer, which makes the periodic saves off the loop's thread.
- `src/services.c`: `ea_services_open` and the production `ea_host`; `tests/memory_host.h`: the in-memory host.
- `src/native.h` and `src/native_*.c`: the platform's reads of input and the lock, passed on to the model.
