/* model.h - ergo-active's activity model: the rolling window of the last four hours, the daily records and the break interval,
   and the policies that read them. Pure: the files, the clock, the settings and the log come in through ea_host, which the
   application fills from the system and a test fills with fakes. */

#ifndef EA_MODEL_H
#define EA_MODEL_H

#include "libdesktop/base.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum
{
	/* Input is sampled on a timer; this many samples make one minute. */
	EA_TICKS_PER_MINUTE = 6,
	/* The rolling window keeps this many minutes of input, one sample a tick. */
	EA_MAX_MINUTES = 240,
	EA_THREE_MINUTES = 3 * EA_TICKS_PER_MINUTE,
	EA_MAX_USES = EA_THREE_MINUTES + EA_MAX_MINUTES * EA_TICKS_PER_MINUTE,
	/* The four hours the charts and the agent show: the window's newest ticks. It keeps EA_THREE_MINUTES more than it
	   shows. */
	EA_WINDOW_TICKS = EA_MAX_MINUTES * EA_TICKS_PER_MINUTE,
	/* About twenty seconds of no input is a micro-pause. */
	EA_MICRO_PAUSE_TICKS = 2,
	EA_SECONDS_PER_TICK = 60 / EA_TICKS_PER_MINUTE,
	/* The system's time units, 100 ns each, in a tick. */
	EA_UNITS_PER_TICK = EA_SECONDS_PER_TICK * 10000000,
	EA_MAX_HISTORY = 30,
	EA_MIN_DELAY = 20,
	EA_MAX_DELAY = 120,
	EA_DEFAULT_DELAY = 50,
	EA_ERROR_BYTES = 256,
	/* usage.dat: a version, the window's uses and markers, and the two counters. */
	EA_USAGE_FILE_BYTES = 4 + EA_MAX_USES * 16 + EA_MAX_USES + 4 + 4,
	/* history.csv: a header, then at most EA_MAX_HISTORY rows of at most EA_HISTORY_ROW_BYTES each. */
	EA_HISTORY_ROW_BYTES = 256,
	EA_HISTORY_HEADER_BYTES = 128,
	EA_HISTORY_MAX_BYTES = EA_HISTORY_HEADER_BYTES + EA_MAX_HISTORY * EA_HISTORY_ROW_BYTES
};

/* The day an instant falls on, in the local time zone. */
typedef struct ea_day
{
	int32_t year;
	int32_t month;
	int32_t day;
} ea_day;

/* The calendar day of an instant in the system's time unit, read in the zone the instant is already in: the proleptic
   Gregorian calendar, the days counted from 1970 as civil_from_days counts them. */
ea_day ea_calendar_day(int64_t instant);

/* The edge the model reads and writes through. The files are the activity folder's, named "history.csv" and "usage.dat".
   Where a file is read, its bytes are copied into the arena the caller gives, which the caller restores. Where a call fails
   and says why, the words are in error. write may run on the application's writer thread, one call at a time; the other
   calls run on the loop's thread. */
typedef struct ea_host
{
	void* ctx;
	/* DD_NOT_FOUND where the file does not exist, DD_NO_MEMORY where the arena refuses its bytes; any other failure is
	   DD_IO or the system's status, with its words. */
	dd_status (*read)(void* ctx, dd_string name, dd_arena* arena, dd_view_u8* out, dd_error* error);
	/* Publishes bytes as the file name, all or nothing. */
	dd_status (*write)(void* ctx, dd_string name, dd_view_u8 bytes, dd_error* error);
	/* Whole seconds since the file was last written; 0 where that is unknown or the file is missing. */
	int64_t (*seconds_since_written)(void* ctx, dd_string name);
	/* The current instant, in the system's time unit (100 ns since 1601 UTC). */
	int64_t (*utc_now)(void* ctx);
	/* The local calendar day an instant falls on. */
	ea_day (*local_day)(void* ctx, int64_t utc);
	/* The break interval the settings hold, clamped to minimum..maximum; fallback where none is saved. */
	int32_t (*load_delay)(void* ctx, int32_t minimum, int32_t maximum, int32_t fallback);
	/* Saves the break interval. Where it cannot, the error holds the words. */
	dd_status (*save_delay)(void* ctx, int32_t delay, dd_error* error);
	/* A line for the application's log. */
	void (*log)(void* ctx, dd_string message);
} ea_host;

/* What one kind of input showed in a sample. UNKNOWN where the system did not say, or where there was no earlier sample to
   compare with; NONE where nothing new happened; NEW where input happened since the earlier sample. */
typedef enum ea_seen
{
	EA_SEEN_UNKNOWN = 0,
	EA_SEEN_NONE,
	EA_SEEN_NEW
} ea_seen;

/* The newest moment an account of input was seen to hold, as the earlier sample saw it, in nanoseconds on one clock. has is
   false before any sample has been compared. */
typedef struct ea_input_stamp
{
	bool has;
	int64_t ns;
} ea_input_stamp;

/* Where the pointer was at the earlier sample. has is false where it was not read then. */
typedef struct ea_input_pointer
{
	bool has;
	int64_t x;
	int64_t y;
} ea_input_pointer;

/* What a platform read for one sample of an account of input and the pointer. Each platform fills it from its own calls, and
   nothing else about the system reaches the model. */
typedef struct ea_input_reading
{
	bool reported;     /* the system's account of input was read */
	int64_t newest_ns; /* when its newest input happened, on the platform's clock; meaningful only when reported */
	bool pointer_read; /* the pointer's place was read */
	int64_t x;
	int64_t y;
} ea_input_reading;

/* The state one account of input and the pointer keep between samples. Zeroed is the start: no sample seen yet. */
typedef struct ea_input_track
{
	ea_input_stamp activity;
	ea_input_pointer pointer;
} ea_input_track;

/* The input of one sample: what changed since the last, as a count of ticks' worth of mouse and keyboard use. */
typedef struct ea_input_sample
{
	int64_t mouse;
	int64_t keyboard;
	bool known;
} ea_input_sample;

/* What changed since the last sample, as a count of ticks' worth of mouse and keyboard use. */
typedef struct ea_tick
{
	int64_t mouse;
	int64_t keyboard;
} ea_tick;

typedef struct ea_step_events
{
	bool break_completed;
	bool micro_pause;
	/* Where a break completed within aged time: the whole ticks of that time after the tick that completed it. */
	int64_t ticks_after_break;
} ea_step_events;

/* The rolling window: what happened in each of the last four hours' ticks, and which of them lie in a break. Kept whole
   in the state, so it is one value, saved and loaded as one file. */
typedef struct ea_usage
{
	const ea_host* host; /* the clock, and the files when stored */
	/* whether it loads and saves; a transient window touches no file, nor does one whose file could not be read, so the
	   file keeps what it holds */
	bool stored;
	ea_tick uses[EA_MAX_USES];
	uint8_t break_markers[EA_MAX_USES];
	int32_t last_break;
	int32_t now_break;
	/* A break completed while the application was closed, and the instant it completed; reported once. */
	bool break_while_closed;
	int64_t break_closed_utc;
	/* usage.dat was damaged, or from another version, so the window started empty: the application logs it. */
	bool damaged;
	/* The 20-20-20 rule: the twenty-minute marks of the stretch since the last break already passed, and whether the
	   last of them is still to be shown. Kept until shown, so a mark a coalesced period or a throttled check passes over
	   is not lost. */
	int32_t eye_mark;
	bool eye_due;
	char error[EA_ERROR_BYTES]; /* the last storage error, empty when none */
} ea_usage;

/* One day's figures. The date is the local day as YYYY-MM-DD. */
typedef struct ea_daily_record
{
	char date[16];
	int32_t active_minutes;
	int32_t break_count;
	int32_t longest_stretch; /* minutes without a qualifying break */
	int32_t score;
	int32_t keyboard_ticks;
	int32_t mouse_ticks;
	int32_t idle_ticks;
	int32_t locked_ticks;
	int32_t micro_pauses;
} ea_daily_record;

typedef struct ea_tick_sample
{
	bool keyboard;
	bool mouse;
	bool locked;
	int32_t stretch_minutes; /* minutes since the last qualifying break */
	int32_t break_interval;  /* the break interval the user chose, in minutes */
} ea_tick_sample;

/* The last EA_MAX_HISTORY days, in the order their records were made: each day has one record, and today's is the one
   today names, the newest unless the clock has been set back to a day already held. */
typedef struct ea_daily
{
	const ea_host* host;
	bool stored; /* as the window's: no file is touched when transient, nor when history.csv could not be read */
	ea_daily_record records[EA_MAX_HISTORY];
	size_t count;
	size_t today; /* the index of today's record */
	/* Rows of history.csv that were damaged or repeated a day, and were not loaded: the application logs them. */
	int32_t skipped;
	int32_t tick_accumulator;
	int32_t break_interval;
	char error[EA_ERROR_BYTES];
} ea_daily;

/* The break interval as the edit box and the slider show it. The text is what the edit holds, which may be digits the value
   does not take yet; the version moves whenever the application sets the text, so the build hands the edit the new text. */
typedef struct ea_delay
{
	int32_t minimum;
	int32_t maximum;
	int32_t value;
	char text[64];
	size_t text_len;
	uint64_t version;
} ea_delay;

typedef enum ea_reminder
{
	EA_REMINDER_NONE = 0,
	EA_REMINDER_BREAK_WARNING,
	EA_REMINDER_EYE_STRAIN
} ea_reminder;

/* ---- The rolling window ---------------------------------------------------------------------------------------------- */

/* Starts a window; a stored one loads the file the host holds, into scratch, unless it is damaged, and where the file
   cannot be read it is no longer stored, so the file is kept as it is. The time since usage.dat was written is aged as
   time away; where history.csv was written after it, a save whose usage.dat did not follow, the days already count the
   time between the two, so only the time since history.csv is away. */
void ea_usage_open(ea_usage* usage, const ea_host* host, bool stored, dd_arena* scratch);
ea_step_events ea_usage_step(ea_usage* usage, int64_t mouse, int64_t keyboard);
/* Advances over time the timer never saw, as idle ticks. */
ea_step_events ea_usage_age(ea_usage* usage, int64_t ticks);
/* Advances over time the timer never saw, as idle ticks. Where a break completes within it, the ticks after that break are
   reported, so the caller can say when the break was. */
ea_step_events ea_usage_age(ea_usage* usage, int64_t ticks);
/* A break completed while the application was closed, reported once with the instant it completed. */
bool ea_usage_take_break_while_closed(ea_usage* usage, int64_t* completed_utc);
int32_t ea_usage_last_break_minutes(const ea_usage* usage);
bool ea_usage_is_active(const ea_usage* usage);
int32_t ea_usage_urgency(const ea_usage* usage, int32_t delay_minutes);
int32_t ea_usage_minutes_until_warning(const ea_usage* usage, int32_t delay_minutes);
/* Whether an eye reminder is due: a twenty-minute mark of the stretch has passed since the last was shown, and the
   input is active now. */
bool ea_usage_should_show_eye_reminder(const ea_usage* usage);
/* The eye reminder was shown: the next is due at the next twenty-minute mark. */
void ea_usage_eye_reminder_shown(ea_usage* usage);

/* ---- The day's figures ----------------------------------------------------------------------------------------------- */

/* Starts the days; stored ones load history.csv, into scratch, as the window loads its file. */
void ea_daily_open(ea_daily* daily, const ea_host* host, bool stored, dd_arena* scratch);
/* Starts today's record where the local day has changed since the last, whether or not any input was recorded. A day
   the history already holds is taken up again, not repeated. */
void ea_daily_roll(ea_daily* daily);
/* The break interval the score is measured against changed: today's score is measured again. */
void ea_daily_set_break_interval(ea_daily* daily, int32_t break_interval);
void ea_daily_record_tick(ea_daily* daily, const ea_tick_sample* sample);
void ea_daily_record_break(ea_daily* daily);
/* A break that completed at utc counts once, on the local day it completed in. */
void ea_daily_record_break_at(ea_daily* daily, int64_t utc);
void ea_daily_record_micro_pause(ea_daily* daily);
const ea_daily_record* ea_daily_today(const ea_daily* daily);
/* Score 0 to 100, measured against the break interval the user chose. */
int32_t ea_daily_compute_score(const ea_daily_record* record, int32_t break_interval);
/* One row of history.csv; false for a header, garbage, a damaged row, or a figure no day holds: a negative one, a score
   past 100, or one past the longest stretch the window counts. */
bool ea_daily_parse_record(dd_string line, ea_daily_record* record);

/* ---- Saving ---------------------------------------------------------------------------------------------------------- */

/* The files of one save: the bytes formatted from the window and the days as they stand. A store that is not stored is not
   written, so its bytes are not needed. */
typedef struct ea_files
{
	dd_view_u8 history;
	dd_view_u8 usage;
	bool history_stored;
	bool usage_stored;
} ea_files;

/* What a save came to: the sequence it was made with, and each file's status with its words. history.csv is saved first,
   and usage.dat is attempted only once it has saved. A status of DD_OK is saved, or not stored. */
typedef struct ea_outcome
{
	uint64_t sequence;
	dd_status history_status;
	dd_status usage_status;
	bool usage_attempted;
	char history_error[EA_ERROR_BYTES];
	char usage_error[EA_ERROR_BYTES];
} ea_outcome;

/* Formats the window into out, which holds EA_USAGE_FILE_BYTES, and returns the length. */
size_t ea_usage_format(const ea_usage* usage, dd_slice_u8 out);
/* Formats the days into out, which holds EA_HISTORY_MAX_BYTES, and returns the length. */
size_t ea_daily_format(const ea_daily* daily, dd_slice_u8 out);
/* Publishes files through host: history.csv, then usage.dat only once history.csv has saved. The outcome is filled in. */
void ea_publish(const ea_host* host, const ea_files* files, uint64_t sequence, ea_outcome* out);

/* ---- The break interval -------------------------------------------------------------------------------------------- */

void ea_delay_init(ea_delay* delay, int32_t minimum, int32_t maximum, int32_t initial);
void ea_delay_set_value(ea_delay* delay, int32_t value);
void ea_delay_nudge(ea_delay* delay, int32_t delta);
/* The edit's text changed: the value takes the number it spells, clamped, and the text stays as typed until commit. */
void ea_delay_text_changed(ea_delay* delay, dd_string text);
/* Shows the value's digits as the text, and moves the version so the edit takes it. */
void ea_delay_commit(ea_delay* delay);

/* ---- Input ----------------------------------------------------------------------------------------------------------- */

/* Compares an account's newest moment with the earlier sample's: UNKNOWN where it was not reported or there is no earlier
   sample, where a failed report leaves the stamp as it was; NEW where the moment is later by more than margin_ns, else
   NONE. */
ea_seen ea_input_observe(ea_input_stamp* stamp, bool reported, int64_t newest_ns, int64_t margin_ns);
/* Splits an account's activity into mouse and keyboard by whether the pointer moved since the earlier sample, and keeps the
   pointer's place for the next. Input needs the earlier place: without one, or without a place now, it is UNKNOWN. A failed
   read of the pointer drops its place, so the next sample starts again without counting movement across the gap. */
void ea_input_split(ea_input_pointer* pointer, ea_seen activity, bool pointer_read, int64_t x, int64_t y,
                    ea_seen* mouse, ea_seen* keyboard);
/* The sample from what each kind of input showed: UNKNOWN where either is unknown, which is neither use nor rest. */
ea_input_sample ea_input_classify(ea_seen mouse, ea_seen keyboard);
/* One sample of an account of input and the pointer, through the whole model: what each platform reads goes in, and the
   sample comes out. margin_ns is how much later than the earlier moment a new input must be. */
ea_input_sample ea_input_track_step(ea_input_track* track, const ea_input_reading* read, int64_t margin_ns);
/* Extends a 32-bit tick count that wraps (Windows' tick since boot) into a total that only grows: total is the total at
   previous, and the result is the total at current. */
int64_t ea_tick_unwrap(int64_t total, uint32_t previous, uint32_t current);

/* ---- Policy ---------------------------------------------------------------------------------------------------------- */

ea_reminder ea_choose_reminder(bool can_show, int32_t last_break_minutes, int32_t delay_minutes, bool eye_due);
/* Tray urgency: 0 green, 1 amber, 2 red. */
int32_t ea_urgency_level(int32_t last_break_minutes, int32_t delay_minutes);
/* How many whole periods lie between previous and now. */
uint64_t ea_elapsed_periods(double now, double previous, double period);

#endif
