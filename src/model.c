#include "model.h"

#include "libdesktop/base.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* The version of usage.dat, and the largest figure a history row holds. */
enum
{
	EA_USAGE_VERSION = 2,
	EA_TWENTY_MINUTES = 20 * EA_TICKS_PER_MINUTE,
	/* The largest figure a history row holds: the longest stretch the window counts, in minutes, since its ticks since a
	   break stop at INT32_MAX. Every other figure counts within one day, far below it. The score's and the pie's
	   arithmetic over figures this size stays within 32 bits. */
	EA_MAX_FIGURE = INT32_MAX / EA_TICKS_PER_MINUTE
};

static const char ea_history_columns[] =
	"date,active_minutes,break_count,longest_stretch,score,keyboard_ticks,mouse_ticks,idle_ticks,locked_ticks,"
	"micro_pauses";

/* From 1601-01-01, the system's epoch, to 1970-01-01, in days. */
static const int64_t ea_epoch_1601_days = 134774;
/* The system's time units in a day: 86400 seconds of ten million 100 ns units. */
static const int64_t ea_day_units = INT64_C(864000000000);

ea_day ea_calendar_day(const int64_t instant)
{
	int64_t days = instant / ea_day_units - ea_epoch_1601_days;
	if (instant < 0 && instant % ea_day_units != 0)
	{
		days -= 1;
	}

	const int64_t z = days + 719468;
	const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
	const int64_t doe = z - era * 146097;
	const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	const int64_t mp = (5 * doy + 2) / 153;
	const int64_t day = doy - (153 * mp + 2) / 5 + 1;
	const int64_t month = mp < 10 ? mp + 3 : mp - 9;
	const int64_t year = yoe + era * 400 + (month <= 2 ? 1 : 0);

	ea_day out;
	out.year = (int32_t)year;
	out.month = (int32_t)month;
	out.day = (int32_t)day;
	return out;
}

static void set_error(char* dst, const dd_error* error)
{
	(void)snprintf(dst, EA_ERROR_BYTES, "%s", error->text);
}

static ea_day today_of(const ea_host* host)
{
	return host->local_day(host->ctx, host->utc_now(host->ctx));
}

static void date_text(const ea_day day, char out[16])
{
	char text[32];
	(void)snprintf(text, sizeof text, "%04d-%02d-%02d", (int)day.year, (int)day.month, (int)day.day);
	memcpy(out, text, 15);
	out[15] = '\0';
}

static int32_t read_i32le(dd_reader* reader)
{
	return (int32_t)dd_read_u32le(reader);
}

static int64_t read_i64le(dd_reader* reader)
{
	const uint64_t low = dd_read_u32le(reader);
	const uint64_t high = dd_read_u32le(reader);
	return (int64_t)(low | (high << 32));
}

static void write_i64le(dd_writer* writer, const int64_t value)
{
	const uint64_t bits = (uint64_t)value;
	dd_write_u32le(writer, (uint32_t)(bits & UINT32_MAX));
	dd_write_u32le(writer, (uint32_t)(bits >> 32));
}

static void fill_markers(ea_usage* usage, const int32_t count)
{
	for (int32_t i = 0; i < count && i < EA_MAX_USES; ++i)
	{
		usage->break_markers[i] = 1;
	}
}

/* A count of ticks, which never falls below zero, advanced: it stops at the largest it holds rather than overflow. */
static int32_t add_ticks(const int32_t count, const int64_t ticks)
{
	return ticks >= (int64_t)INT32_MAX - count ? INT32_MAX : (int32_t)(count + ticks);
}

/* The stretch since the last break moved: a twenty-minute mark it passed is due until shown, and a break starts the
   marks again. */
static void track_eye(ea_usage* usage)
{
	if (usage->last_break == 0)
	{
		usage->eye_mark = 0;
		usage->eye_due = false;
		return;
	}
	const int32_t mark = usage->last_break / EA_TWENTY_MINUTES;
	if (mark > usage->eye_mark)
	{
		usage->eye_mark = mark;
		usage->eye_due = true;
	}
}

/* ---- The rolling window ----------------------------------------------------------------------------------------------- */

/* Moves the window on by ticks it holds no input for. */
static void shift_window(ea_usage* usage, const int64_t ticks)
{
	const size_t shift = (size_t)(ticks < EA_MAX_USES ? ticks : EA_MAX_USES);
	memmove(&usage->uses[shift], &usage->uses[0], sizeof usage->uses[0] * (EA_MAX_USES - shift));
	memset(&usage->uses[0], 0, sizeof usage->uses[0] * shift);
	memmove(&usage->break_markers[shift], &usage->break_markers[0], EA_MAX_USES - shift);
	memset(&usage->break_markers[0], 0, shift);
}

static void usage_load(ea_usage* usage, dd_arena* scratch)
{
	const dd_arena_mark mark = dd_arena_save(scratch);
	dd_view_u8 bytes = {NULL, 0};
	dd_error error = {0};
	const dd_status status = usage->host->read(usage->host->ctx, dd_string_cstr("usage.dat"), scratch, &bytes, &error);
	if (status != DD_OK)
	{
		if (status != DD_NOT_FOUND)
		{
			set_error(usage->error, &error);
			/* A save would write this empty window over the file that could not be read. */
			usage->stored = false;
		}
		dd_arena_restore(scratch, mark);
		return;
	}

	if (bytes.len < EA_USAGE_FILE_BYTES)
	{
		usage->damaged = true;
		dd_arena_restore(scratch, mark);
		return;
	}
	dd_reader reader = dd_reader_make(bytes);
	if (dd_read_u32le(&reader) != EA_USAGE_VERSION)
	{
		usage->damaged = true;
		dd_arena_restore(scratch, mark);
		return;
	}
	for (size_t i = 0; i < EA_MAX_USES; ++i)
	{
		usage->uses[i].mouse = read_i64le(&reader);
		usage->uses[i].keyboard = read_i64le(&reader);
	}
	for (size_t i = 0; i < EA_MAX_USES; ++i)
	{
		usage->break_markers[i] = dd_read_u8(&reader);
	}
	usage->last_break = read_i32le(&reader);
	usage->now_break = read_i32le(&reader);
	dd_arena_restore(scratch, mark);

	/* A negative count is one this version never writes: the file is damaged, and the window starts empty. */
	bool damaged = usage->last_break < 0 || usage->now_break < 0;
	for (size_t i = 0; i < EA_MAX_USES && !damaged; ++i)
	{
		damaged = usage->uses[i].mouse < 0 || usage->uses[i].keyboard < 0;
	}
	if (damaged)
	{
		memset(usage->uses, 0, sizeof usage->uses);
		memset(usage->break_markers, 0, sizeof usage->break_markers);
		usage->last_break = 0;
		usage->now_break = 0;
		usage->damaged = true;
		return;
	}

	const int64_t usage_age = usage->host->seconds_since_written(usage->host->ctx, dd_string_cstr("usage.dat"));
	const int64_t history_age = usage->host->seconds_since_written(usage->host->ctx, dd_string_cstr("history.csv"));
	const int64_t written = usage_age > 0 ? usage_age : 0;
	/* history.csv is saved first and usage.dat after it. A usage.dat older than history.csv, by more than a tick, is a
	   save that stopped between them: the days already count the run between the two, whose input this window never
	   kept. That run moves the window on with nothing in it, as a stretch without a break, so a break it held is not
	   counted again; only the time since history.csv was written is time away. */
	const int64_t counted = history_age > 0 && written - history_age > EA_SECONDS_PER_TICK ? written - history_age : 0;
	const int64_t counted_ticks = counted / EA_SECONDS_PER_TICK;
	const int64_t away_ticks = written / EA_SECONDS_PER_TICK - counted_ticks;
	if (counted_ticks > 0)
	{
		shift_window(usage, counted_ticks);
		usage->now_break = 0;
		usage->last_break = add_ticks(usage->last_break, counted_ticks);
	}
	/* The time away ends now, so a break completed within it completed the ticks after it before now. */
	const ea_step_events gap = ea_usage_age(usage, away_ticks);
	if (gap.break_completed)
	{
		usage->break_while_closed = true;
		usage->break_closed_utc = usage->host->utc_now(usage->host->ctx) - gap.ticks_after_break * EA_UNITS_PER_TICK;
	}
}

/* usage.dat's bytes: the version, the window's uses and markers, and the two counters. */
size_t ea_usage_format(const ea_usage* usage, const dd_slice_u8 out)
{
	LD_CHECK(out.len >= EA_USAGE_FILE_BYTES);
	dd_writer writer = dd_writer_make(out);
	dd_write_u32le(&writer, EA_USAGE_VERSION);
	for (size_t i = 0; i < EA_MAX_USES; ++i)
	{
		write_i64le(&writer, usage->uses[i].mouse);
		write_i64le(&writer, usage->uses[i].keyboard);
	}
	dd_write_bytes(&writer, dd_view_of(usage->break_markers, sizeof usage->break_markers));
	dd_write_u32le(&writer, (uint32_t)usage->last_break);
	dd_write_u32le(&writer, (uint32_t)usage->now_break);
	LD_CHECK(!writer.failed);
	return writer.pos;
}

void ea_usage_open(ea_usage* usage, const ea_host* host, const bool stored, dd_arena* scratch)
{
	memset(usage, 0, sizeof *usage);
	usage->host = host;
	usage->stored = stored;
	if (stored)
	{
		usage_load(usage, scratch);
	}
	/* The marks a loaded stretch has passed were the last run's to show. */
	usage->eye_mark = usage->last_break / EA_TWENTY_MINUTES;
	usage->eye_due = false;
}

ea_step_events ea_usage_step(ea_usage* usage, const int64_t mouse, const int64_t keyboard)
{
	ea_step_events events = {false, false, 0};

	memmove(&usage->uses[1], &usage->uses[0], sizeof usage->uses[0] * (EA_MAX_USES - 1));
	memmove(&usage->break_markers[1], &usage->break_markers[0], EA_MAX_USES - 1);

	usage->last_break = add_ticks(usage->last_break, 1);

	const bool idle = (mouse + keyboard) == 0;
	if (idle)
	{
		usage->now_break = add_ticks(usage->now_break, 1);
		if (usage->now_break == EA_MICRO_PAUSE_TICKS)
		{
			events.micro_pause = true;
		}
		if (usage->now_break == EA_THREE_MINUTES)
		{
			events.break_completed = true;
		}
		if (usage->now_break >= EA_THREE_MINUTES)
		{
			usage->last_break = 0;
		}
	}
	else
	{
		usage->now_break = 0;
	}

	usage->uses[0].mouse = mouse;
	usage->uses[0].keyboard = keyboard;

	/* A break only qualifies once it reaches EA_THREE_MINUTES, so backfill the whole idle run to make the band cover the
	   break from its true start. */
	usage->break_markers[0] = 0;
	if (usage->now_break >= EA_THREE_MINUTES)
	{
		fill_markers(usage, usage->now_break);
	}
	track_eye(usage);
	return events;
}

ea_step_events ea_usage_age(ea_usage* usage, const int64_t ticks)
{
	ea_step_events events = {false, false, 0};
	if (ticks <= 0)
	{
		return events;
	}

	shift_window(usage, ticks);

	/* Capped: past a full window the idle run's length no longer changes anything. The sum is taken only where it fits. */
	const int32_t idle_before = usage->now_break;
	const int64_t cap = (int64_t)EA_MAX_USES + EA_THREE_MINUTES;
	int64_t idle_now = idle_before;
	if (idle_before < cap)
	{
		idle_now = ticks >= cap - idle_before ? cap : (int64_t)idle_before + ticks;
	}
	usage->now_break = (int32_t)idle_now;
	if (usage->now_break >= EA_THREE_MINUTES)
	{
		if (idle_before < EA_THREE_MINUTES)
		{
			/* The tick that makes the run three minutes long completes the break; the ticks after it lie within the aged time. */
			const int64_t completing = EA_THREE_MINUTES - idle_before;
			events.break_completed = true;
			events.ticks_after_break = ticks - completing;
		}
		usage->last_break = 0;
		fill_markers(usage, usage->now_break);
	}
	else
	{
		usage->last_break = add_ticks(usage->last_break, ticks);
	}
	track_eye(usage);
	return events;
}

bool ea_usage_take_break_while_closed(ea_usage* usage, int64_t* completed_utc)
{
	const bool taken = usage->break_while_closed;
	*completed_utc = usage->break_closed_utc;
	usage->break_while_closed = false;
	return taken;
}

int32_t ea_usage_last_break_minutes(const ea_usage* usage)
{
	return usage->last_break / EA_TICKS_PER_MINUTE;
}

bool ea_usage_is_active(const ea_usage* usage)
{
	return usage->uses[0].mouse > 0 || usage->uses[0].keyboard > 0;
}

int32_t ea_usage_urgency(const ea_usage* usage, const int32_t delay_minutes)
{
	return ea_urgency_level(ea_usage_last_break_minutes(usage), delay_minutes);
}

int32_t ea_usage_minutes_until_warning(const ea_usage* usage, const int32_t delay_minutes)
{
	const int32_t left = delay_minutes - ea_usage_last_break_minutes(usage);
	return left > 0 ? left : 0;
}

/* The 20-20-20 rule: due at each twenty minutes of the stretch without a break, and shown once the input is active. */
bool ea_usage_should_show_eye_reminder(const ea_usage* usage)
{
	return usage->eye_due && ea_usage_is_active(usage);
}

void ea_usage_eye_reminder_shown(ea_usage* usage)
{
	usage->eye_due = false;
}

/* ---- The day's figures ------------------------------------------------------------------------------------------------ */

static bool is_iso_date(const char* text)
{
	for (int i = 0; i < 10; i++)
	{
		const bool dash = i == 4 || i == 7;
		if (dash ? text[i] != '-' : (text[i] < '0' || text[i] > '9'))
		{
			return false;
		}
	}
	return text[10] == '\0';
}

/* An integer: an optional minus sign and digits, all of the text, within 32 bits. Trailing line ends are left out first. */
static bool parse_int(dd_string text, int32_t* value)
{
	while (text.len > 0 && (text.p[text.len - 1] == '\r' || text.p[text.len - 1] == '\n'))
	{
		text.len -= 1;
	}
	if (text.len == 0)
	{
		return false;
	}

	size_t i = 0;
	bool negative = false;
	if (text.p[0] == '-')
	{
		negative = true;
		i = 1;
	}
	if (i == text.len)
	{
		return false;
	}

	int64_t total = 0;
	for (; i < text.len; ++i)
	{
		const uint8_t c = text.p[i];
		if (c < '0' || c > '9')
		{
			return false;
		}
		total = total * 10 + (c - '0');
		if (total > (int64_t)INT32_MAX + 1)
		{
			return false;
		}
	}
	if (negative)
	{
		total = -total;
	}
	if (total < INT32_MIN || total > INT32_MAX)
	{
		return false;
	}
	*value = (int32_t)total;
	return true;
}

/* A figure of a history row: an integer from 0 to maximum. */
static bool parse_figure(const dd_string text, const int32_t maximum, int32_t* value)
{
	return parse_int(text, value) && *value >= 0 && *value <= maximum;
}

static void push_record(ea_daily* daily, const ea_daily_record* record)
{
	if (daily->count == EA_MAX_HISTORY)
	{
		memmove(&daily->records[0], &daily->records[1], sizeof daily->records[0] * (EA_MAX_HISTORY - 1));
		daily->count -= 1;
	}
	daily->records[daily->count] = *record;
	daily->count += 1;
}

/* The index of the day's record, or SIZE_MAX where the history holds none. */
static size_t find_day(const ea_daily* daily, const char* date)
{
	for (size_t i = daily->count; i > 0; --i)
	{
		if (strcmp(daily->records[i - 1].date, date) == 0)
		{
			return i - 1;
		}
	}
	return SIZE_MAX;
}

/* Adds a day's record at the end, scored at once: the dashboard shows the score as soon as it opens, and an unscored day
   would read as a red 0 until then. When the history is full, the oldest record that is not today's makes room. */
static size_t add_day(ea_daily* daily, const char* date)
{
	if (daily->count == EA_MAX_HISTORY)
	{
		const size_t drop = daily->today == 0 ? 1 : 0;
		memmove(&daily->records[drop], &daily->records[drop + 1],
		        sizeof daily->records[0] * (EA_MAX_HISTORY - drop - 1));
		daily->count -= 1;
		if (daily->today > drop)
		{
			daily->today -= 1;
		}
	}
	ea_daily_record record;
	memset(&record, 0, sizeof record);
	memcpy(record.date, date, sizeof record.date);
	record.score = ea_daily_compute_score(&record, daily->break_interval);
	daily->records[daily->count] = record;
	daily->count += 1;
	return daily->count - 1;
}

/* Today's record is the one the history holds for the local day, or a new one. A clock set back to a day already held
   takes that day's record up again, so a day is never repeated in the history. */
static void ensure_today(ea_daily* daily)
{
	char today[16];
	date_text(today_of(daily->host), today);
	if (daily->count != 0 && strcmp(daily->records[daily->today].date, today) == 0)
	{
		return;
	}
	const size_t found = find_day(daily, today);
	daily->today = found != SIZE_MAX ? found : add_day(daily, today);
}

static ea_daily_record* today_record(ea_daily* daily)
{
	ensure_today(daily);
	return &daily->records[daily->today];
}

static void daily_load(ea_daily* daily, dd_arena* scratch)
{
	const dd_arena_mark mark = dd_arena_save(scratch);
	dd_view_u8 bytes = {NULL, 0};
	dd_error error = {0};
	const dd_status status = daily->host->read(daily->host->ctx, dd_string_cstr("history.csv"), scratch, &bytes,
	                                           &error);
	if (status != DD_OK)
	{
		if (status != DD_NOT_FOUND)
		{
			set_error(daily->error, &error);
			/* A save would write today alone over the days the file holds. */
			daily->stored = false;
		}
		dd_arena_restore(scratch, mark);
		return;
	}

	const dd_string contents = dd_string_make(bytes.p, bytes.len);
	size_t line_start = 0;
	while (line_start <= contents.len)
	{
		size_t line_end = line_start;
		while (line_end < contents.len && contents.p[line_end] != '\n')
		{
			line_end += 1;
		}
		const bool more = line_end < contents.len;
		const dd_string line = ld_string_sub(contents, line_start, line_end - line_start);
		const bool crlf = line.len > 0 && line.p[line.len - 1] == '\r';
		const dd_string columns = crlf ? ld_string_sub(line, 0, line.len - 1) : line;
		if (line.len != 0 && !dd_string_eq(columns, dd_string_cstr(ea_history_columns)))
		{
			ea_daily_record record;
			memset(&record, 0, sizeof record);
			/* A row that is damaged, or repeats a day already loaded, is not loaded: the count of them is logged. */
			if (!ea_daily_parse_record(line, &record) || find_day(daily, record.date) != SIZE_MAX)
			{
				daily->skipped += 1;
			}
			else
			{
				push_record(daily, &record);
			}
		}
		if (!more)
		{
			break;
		}
		line_start = line_end + 1;
	}
	dd_arena_restore(scratch, mark);
}

/* history.csv's bytes: the header, then a row for each day in the order the days were made. */
size_t ea_daily_format(const ea_daily* daily, const dd_slice_u8 out)
{
	LD_CHECK(out.len >= EA_HISTORY_MAX_BYTES);
	dd_writer writer = dd_writer_make(out);
	dd_write_bytes(&writer, dd_string_bytes(dd_string_cstr(ea_history_columns)));
	dd_write_bytes(&writer, dd_string_bytes(dd_string_cstr("\n")));
	for (size_t i = 0; i < daily->count; ++i)
	{
		const ea_daily_record* r = &daily->records[i];
		char row[EA_HISTORY_ROW_BYTES];
		const int length = snprintf(row, sizeof row,
		                            "%s,%" PRId32 ",%" PRId32 ",%" PRId32 ",%" PRId32 ",%" PRId32 ",%" PRId32
		                            ",%" PRId32 ",%" PRId32 ",%" PRId32 "\n",
		                            r->date, r->active_minutes, r->break_count, r->longest_stretch, r->score,
		                            r->keyboard_ticks, r->mouse_ticks, r->idle_ticks, r->locked_ticks, r->micro_pauses);
		LD_CHECK(length > 0 && (size_t)length < sizeof row);
		dd_write_bytes(&writer, dd_view_u8_make((const uint8_t*)row, (size_t)length));
	}
	LD_CHECK(!writer.failed);
	return writer.pos;
}

void ea_publish(const ea_host* host, const ea_files* files, const uint64_t sequence, ea_outcome* out)
{
	memset(out, 0, sizeof *out);
	out->sequence = sequence;
	out->history_status = DD_OK;
	out->usage_status = DD_OK;
	if (files->history_stored)
	{
		dd_error error = {0};
		out->history_status = host->write(host->ctx, dd_string_cstr("history.csv"), files->history, &error);
		if (out->history_status != DD_OK)
		{
			set_error(out->history_error, &error);
		}
	}
	if (out->history_status != DD_OK || !files->usage_stored)
	{
		return;
	}
	dd_error error = {0};
	out->usage_attempted = true;
	out->usage_status = host->write(host->ctx, dd_string_cstr("usage.dat"), files->usage, &error);
	if (out->usage_status != DD_OK)
	{
		set_error(out->usage_error, &error);
	}
}

void ea_daily_open(ea_daily* daily, const ea_host* host, const bool stored, dd_arena* scratch)
{
	memset(daily, 0, sizeof *daily);
	daily->host = host;
	daily->stored = stored;
	if (stored)
	{
		daily_load(daily, scratch);
	}
	/* The newest day stands as today's until ensure_today looks, so a full history gives up its oldest day to a new one. */
	daily->today = daily->count != 0 ? daily->count - 1 : 0;
	ensure_today(daily);
}

void ea_daily_roll(ea_daily* daily)
{
	ensure_today(daily);
}

void ea_daily_set_break_interval(ea_daily* daily, const int32_t break_interval)
{
	ea_daily_record* today = today_record(daily);
	daily->break_interval = break_interval;
	today->score = ea_daily_compute_score(today, daily->break_interval);
}

void ea_daily_record_tick(ea_daily* daily, const ea_tick_sample* sample)
{
	ea_daily_record* today = today_record(daily);

	if (sample->locked)
	{
		today->locked_ticks++;
	}
	else if (sample->keyboard || sample->mouse)
	{
		daily->tick_accumulator++;
		if (daily->tick_accumulator >= EA_TICKS_PER_MINUTE)
		{
			today->active_minutes++;
			daily->tick_accumulator = 0;
		}

		/* A tick with keyboard and mouse input counts as keyboard, so the four figures add up to the sampled ticks. */
		if (sample->keyboard)
		{
			today->keyboard_ticks++;
		}
		else
		{
			today->mouse_ticks++;
		}
	}
	else
	{
		today->idle_ticks++;
	}

	if (sample->stretch_minutes > today->longest_stretch)
	{
		today->longest_stretch = sample->stretch_minutes;
	}

	daily->break_interval = sample->break_interval;
	today->score = ea_daily_compute_score(today, daily->break_interval);
}

void ea_daily_record_break(ea_daily* daily)
{
	ea_daily_record* today = today_record(daily);
	today->break_count++;
	today->score = ea_daily_compute_score(today, daily->break_interval);
}

void ea_daily_record_break_at(ea_daily* daily, const int64_t utc)
{
	char date[16];
	date_text(daily->host->local_day(daily->host->ctx, utc), date);
	const size_t found = find_day(daily, date);
	ea_daily_record* record = &daily->records[found != SIZE_MAX ? found : add_day(daily, date)];
	record->break_count++;
	record->score = ea_daily_compute_score(record, daily->break_interval);
}

void ea_daily_record_micro_pause(ea_daily* daily)
{
	today_record(daily)->micro_pauses++;
}

const ea_daily_record* ea_daily_today(const ea_daily* daily)
{
	LD_CHECK(daily->count != 0);
	return &daily->records[daily->today];
}

int32_t ea_daily_compute_score(const ea_daily_record* record, const int32_t break_interval)
{
	const int32_t limit = break_interval > 0 ? break_interval : 30;
	int32_t score = 100;

	if (record->longest_stretch > limit)
	{
		score -= (record->longest_stretch - limit) * 2;
	}

	if (record->active_minutes > limit && record->break_count == 0)
	{
		score -= 20;
	}

	score += record->break_count * 3 < 30 ? record->break_count * 3 : 30;

	return score < 0 ? 0 : score > 100 ? 100 : score;
}

/* The date must be YYYY-MM-DD: it is written back as text, and a row the file could not hold again would fail the save. */
bool ea_daily_parse_record(const dd_string input, ea_daily_record* record)
{
	dd_string fields[10];
	size_t field_count = 0;
	size_t start = 0;
	while (field_count < 10)
	{
		size_t end = start;
		while (end < input.len && input.p[end] != ',')
		{
			end += 1;
		}
		fields[field_count++] = ld_string_sub(input, start, end - start);
		if (end == input.len)
		{
			break;
		}
		start = end + 1;
	}

	if (field_count < 9 || fields[0].len >= 16)
	{
		return false;
	}

	char date[16];
	memset(date, 0, sizeof date);
	memcpy(date, fields[0].p, fields[0].len);
	if (!is_iso_date(date))
	{
		return false;
	}

	/* The fourth figure is the score, 0 to 100. */
	int32_t values[8];
	for (size_t i = 0; i < 8; ++i)
	{
		if (!parse_figure(fields[i + 1], i == 3 ? 100 : EA_MAX_FIGURE, &values[i]))
		{
			return false;
		}
	}
	int32_t micro_pauses = 0;
	if (field_count >= 10 && !parse_figure(fields[9], EA_MAX_FIGURE, &micro_pauses))
	{
		return false;
	}

	memset(record, 0, sizeof *record);
	memcpy(record->date, date, sizeof record->date);
	record->active_minutes = values[0];
	record->break_count = values[1];
	record->longest_stretch = values[2];
	record->score = values[3];
	record->keyboard_ticks = values[4];
	record->mouse_ticks = values[5];
	record->idle_ticks = values[6];
	record->locked_ticks = values[7];
	record->micro_pauses = micro_pauses;
	return true;
}

/* ---- The break interval ----------------------------------------------------------------------------------------------- */

static void write_digits(ea_delay* delay)
{
	const int length = snprintf(delay->text, sizeof delay->text, "%" PRId32, delay->value);
	delay->text_len = length > 0 ? (size_t)length : 0;
}

void ea_delay_init(ea_delay* delay, const int32_t minimum, const int32_t maximum, const int32_t initial)
{
	memset(delay, 0, sizeof *delay);
	delay->minimum = minimum;
	delay->maximum = maximum > minimum ? maximum : minimum;
	ea_delay_set_value(delay, initial);
}

void ea_delay_set_value(ea_delay* delay, const int32_t value)
{
	delay->value = value < delay->minimum ? delay->minimum : value > delay->maximum ? delay->maximum : value;
	write_digits(delay);
	delay->version += 1;
}

void ea_delay_nudge(ea_delay* delay, const int32_t delta)
{
	ea_delay_set_value(delay, delay->value + delta);
}

/* The edit's text as typed. The value takes what the text spells, clamped; text that is not a number takes the minimum.
   The text stays as typed until commit, and the edit is not told of it, since the user is typing there. */
void ea_delay_text_changed(ea_delay* delay, const dd_string text)
{
	const size_t kept = text.len < sizeof delay->text ? text.len : sizeof delay->text - 1;
	if (kept != 0)
	{
		memcpy(delay->text, text.p, kept);
	}
	delay->text_len = kept;
	delay->text[kept] = '\0';

	int32_t parsed = 0;
	if (parse_int(text, &parsed))
	{
		delay->value = parsed < delay->minimum ? delay->minimum : parsed > delay->maximum ? delay->maximum : parsed;
	}
	else
	{
		delay->value = delay->minimum;
	}
}

void ea_delay_commit(ea_delay* delay)
{
	write_digits(delay);
	delay->version += 1;
}

/* ---- Policy ----------------------------------------------------------------------------------------------------------- */

ea_reminder ea_choose_reminder(const bool can_show, const int32_t last_break_minutes, const int32_t delay_minutes,
                               const bool eye_due)
{
	if (!can_show)
	{
		return EA_REMINDER_NONE;
	}
	if (last_break_minutes > delay_minutes)
	{
		return EA_REMINDER_BREAK_WARNING;
	}
	if (eye_due)
	{
		return EA_REMINDER_EYE_STRAIN;
	}
	return EA_REMINDER_NONE;
}

int32_t ea_urgency_level(const int32_t last_break_minutes, const int32_t delay_minutes)
{
	if (last_break_minutes >= delay_minutes)
	{
		return 2;
	}
	if (last_break_minutes >= delay_minutes * 3 / 4)
	{
		return 1;
	}
	return 0;
}

uint64_t ea_elapsed_periods(const double now, const double previous, const double period)
{
	if (!(period > 0.0) || now <= previous)
	{
		return 0;
	}
	return (uint64_t)floor((now - previous) / period);
}

ea_seen ea_input_observe(ea_input_stamp* stamp, const bool reported, const int64_t newest_ns, const int64_t margin_ns)
{
	if (!reported)
	{
		return EA_SEEN_UNKNOWN;
	}
	if (!stamp->has)
	{
		stamp->has = true;
		stamp->ns = newest_ns;
		return EA_SEEN_UNKNOWN;
	}
	if (newest_ns > stamp->ns + margin_ns)
	{
		stamp->ns = newest_ns;
		return EA_SEEN_NEW;
	}
	return EA_SEEN_NONE;
}

void ea_input_split(ea_input_pointer* pointer, const ea_seen activity, const bool pointer_read, const int64_t x,
                    const int64_t y, ea_seen* mouse, ea_seen* keyboard)
{
	/* Movement is counted only against a place the earlier sample read: none, or none now, and the input is unknown. */
	const bool had_place = pointer->has;
	const bool moved = had_place && pointer_read && (x != pointer->x || y != pointer->y);
	pointer->has = pointer_read;
	if (pointer_read)
	{
		pointer->x = x;
		pointer->y = y;
	}

	*mouse = EA_SEEN_UNKNOWN;
	*keyboard = EA_SEEN_UNKNOWN;
	switch (activity)
	{
	case EA_SEEN_UNKNOWN: break;
	case EA_SEEN_NONE:
		*mouse = EA_SEEN_NONE;
		*keyboard = EA_SEEN_NONE;
		break;
	case EA_SEEN_NEW:
		if (had_place && pointer_read)
		{
			*mouse = moved ? EA_SEEN_NEW : EA_SEEN_NONE;
			*keyboard = moved ? EA_SEEN_NONE : EA_SEEN_NEW;
		}
		break;
	}
}

ea_input_sample ea_input_classify(const ea_seen mouse, const ea_seen keyboard)
{
	ea_input_sample sample = {0, 0, false};
	if (mouse == EA_SEEN_UNKNOWN || keyboard == EA_SEEN_UNKNOWN)
	{
		return sample;
	}
	sample.known = true;
	sample.mouse = mouse == EA_SEEN_NEW ? 1 : 0;
	sample.keyboard = keyboard == EA_SEEN_NEW ? 1 : 0;
	return sample;
}

ea_input_sample ea_input_track_step(ea_input_track* track, const ea_input_reading* read, const int64_t margin_ns)
{
	const ea_seen activity = ea_input_observe(&track->activity, read->reported, read->newest_ns, margin_ns);
	ea_seen mouse = EA_SEEN_UNKNOWN;
	ea_seen keyboard = EA_SEEN_UNKNOWN;
	ea_input_split(&track->pointer, activity, read->reported && read->pointer_read, read->x, read->y, &mouse,
	               &keyboard);
	return ea_input_classify(mouse, keyboard);
}

int64_t ea_tick_unwrap(const int64_t total, const uint32_t previous, const uint32_t current)
{
	return total + (int64_t)(uint32_t)(current - previous);
}
