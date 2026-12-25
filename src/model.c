#include "model.h"

#include "libdesktop/base.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* The version of usage.dat, and the bytes it takes: a version, the window's uses and markers, and the two counters. */
enum
{
	EA_USAGE_VERSION = 2,
	EA_USAGE_FILE_BYTES = 4 + EA_MAX_USES * 16 + EA_MAX_USES + 4 + 4,
	EA_TWENTY_MINUTES = 20 * EA_TICKS_PER_MINUTE,
	/* One history row, at most: a date and nine integers, each in 11 characters with its comma. */
	EA_HISTORY_ROW_BYTES = 256,
	EA_HISTORY_HEADER_BYTES = 128,
	/* The largest figure a history row holds: the longest stretch the window counts, in minutes, since its ticks since a
	   break stop at INT32_MAX. Every other figure counts within one day, far below it. The score's and the pie's
	   arithmetic over figures this size stays within 32 bits. */
	EA_MAX_FIGURE = INT32_MAX / EA_TICKS_PER_MINUTE
};

static const char ea_history_header[] =
	"date,active_minutes,break_count,longest_stretch,score,keyboard_ticks,mouse_ticks,idle_ticks,locked_ticks,"
	"micro_pauses\n";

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

static bool same_day(const ea_host* host, const int64_t a, const int64_t b)
{
	const ea_day da = host->local_day(host->ctx, a);
	const ea_day db = host->local_day(host->ctx, b);
	return da.year == db.year && da.month == db.month && da.day == db.day;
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
		dd_arena_restore(scratch, mark);
		return;
	}
	dd_reader reader = dd_reader_make(bytes);
	if (dd_read_u32le(&reader) != EA_USAGE_VERSION)
	{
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
	const ea_step_events gap = ea_usage_age(usage, away_ticks);
	const int64_t away = written - counted;
	const int64_t now = usage->host->utc_now(usage->host->ctx);
	usage->break_while_closed = gap.break_completed && same_day(usage->host, now - away * 10000000, now);
}

static bool usage_save(ea_usage* usage, dd_arena* scratch)
{
	if (!usage->stored)
	{
		return true;
	}

	const dd_arena_mark mark = dd_arena_save(scratch);
	const dd_slice_u8 storage = dd_arena_bytes(scratch, EA_USAGE_FILE_BYTES);
	if (storage.p == NULL)
	{
		(void)snprintf(usage->error, EA_ERROR_BYTES, "Could not build usage.dat");
		dd_arena_restore(scratch, mark);
		return false;
	}
	dd_writer writer = dd_writer_make(storage);
	dd_write_u32le(&writer, EA_USAGE_VERSION);
	for (size_t i = 0; i < EA_MAX_USES; ++i)
	{
		write_i64le(&writer, usage->uses[i].mouse);
		write_i64le(&writer, usage->uses[i].keyboard);
	}
	dd_write_bytes(&writer, dd_view_of(usage->break_markers, sizeof usage->break_markers));
	dd_write_u32le(&writer, (uint32_t)usage->last_break);
	dd_write_u32le(&writer, (uint32_t)usage->now_break);

	dd_error error = {0};
	const dd_status status = usage->host->write(usage->host->ctx, dd_string_cstr("usage.dat"),
	                                            dd_slice_u8_view(storage), &error);
	usage->error[0] = '\0';
	if (status != DD_OK)
	{
		set_error(usage->error, &error);
	}
	dd_arena_restore(scratch, mark);
	return status == DD_OK;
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
	ea_step_events events = {false, false};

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
	ea_step_events events = {false, false};
	if (ticks <= 0)
	{
		return events;
	}

	shift_window(usage, ticks);

	/* Capped: past a full window the idle run's length no longer changes anything. */
	const int32_t idle_before = usage->now_break;
	const int64_t idle_now = (int64_t)usage->now_break + ticks;
	const int64_t cap = (int64_t)EA_MAX_USES + EA_THREE_MINUTES;
	usage->now_break = (int32_t)(idle_now < cap ? idle_now : cap);
	if (usage->now_break >= EA_THREE_MINUTES)
	{
		events.break_completed = idle_before < EA_THREE_MINUTES;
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

bool ea_usage_take_break_while_closed(ea_usage* usage)
{
	const bool taken = usage->break_while_closed;
	usage->break_while_closed = false;
	return taken;
}

bool ea_usage_flush(ea_usage* usage, dd_arena* scratch)
{
	return usage_save(usage, scratch);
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

/* A new record when the local day has changed. A new day is scored at once: the dashboard shows the score as soon as it
   opens, and an unscored day would read as a red 0 until then. */
static void ensure_today(ea_daily* daily)
{
	char today[16];
	date_text(today_of(daily->host), today);
	if (daily->count == 0 || strcmp(daily->records[daily->count - 1].date, today) != 0)
	{
		ea_daily_record record;
		memset(&record, 0, sizeof record);
		memcpy(record.date, today, sizeof record.date);
		record.score = ea_daily_compute_score(&record, daily->break_interval);
		push_record(daily, &record);
	}
}

static ea_daily_record* today_record(ea_daily* daily)
{
	ensure_today(daily);
	return &daily->records[daily->count - 1];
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
	bool first = true;
	while (line_start <= contents.len)
	{
		size_t line_end = line_start;
		while (line_end < contents.len && contents.p[line_end] != '\n')
		{
			line_end += 1;
		}
		const bool more = line_end < contents.len;
		const size_t count = line_end - line_start;
		if (!first && count > 0)
		{
			ea_daily_record record;
			memset(&record, 0, sizeof record);
			if (ea_daily_parse_record(ld_string_sub(contents, line_start, count), &record))
			{
				push_record(daily, &record);
			}
		}
		first = false;
		if (!more)
		{
			break;
		}
		line_start = line_end + 1;
	}
	dd_arena_restore(scratch, mark);
}

static bool daily_save(ea_daily* daily, dd_arena* scratch)
{
	if (!daily->stored)
	{
		return true;
	}

	const dd_arena_mark mark = dd_arena_save(scratch);
	const size_t size = EA_HISTORY_HEADER_BYTES + EA_MAX_HISTORY * EA_HISTORY_ROW_BYTES;
	const dd_slice_u8 storage = dd_arena_bytes(scratch, size);
	if (storage.p == NULL)
	{
		(void)snprintf(daily->error, EA_ERROR_BYTES, "could not format history.csv");
		dd_arena_restore(scratch, mark);
		return false;
	}
	dd_writer writer = dd_writer_make(storage);
	dd_write_bytes(&writer, dd_string_bytes(dd_string_cstr(ea_history_header)));
	for (size_t i = 0; i < daily->count; ++i)
	{
		const ea_daily_record* r = &daily->records[i];
		char row[EA_HISTORY_ROW_BYTES];
		const int length = snprintf(row, sizeof row,
		                            "%s,%" PRId32 ",%" PRId32 ",%" PRId32 ",%" PRId32 ",%" PRId32 ",%" PRId32
		                            ",%" PRId32 ",%" PRId32 ",%" PRId32 "\n",
		                            r->date, r->active_minutes, r->break_count, r->longest_stretch, r->score,
		                            r->keyboard_ticks, r->mouse_ticks, r->idle_ticks, r->locked_ticks, r->micro_pauses);
		if (length <= 0 || (size_t)length >= sizeof row)
		{
			(void)snprintf(daily->error, EA_ERROR_BYTES, "could not format history.csv");
			dd_arena_restore(scratch, mark);
			return false;
		}
		dd_write_bytes(&writer, dd_view_u8_make((const uint8_t*)row, (size_t)length));
	}
	if (writer.failed)
	{
		(void)snprintf(daily->error, EA_ERROR_BYTES, "could not format history.csv");
		dd_arena_restore(scratch, mark);
		return false;
	}

	dd_error error = {0};
	const dd_status status = daily->host->write(daily->host->ctx, dd_string_cstr("history.csv"),
	                                            dd_view_u8_make(storage.p, writer.pos), &error);
	daily->error[0] = '\0';
	if (status != DD_OK)
	{
		set_error(daily->error, &error);
	}
	dd_arena_restore(scratch, mark);
	return status == DD_OK;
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

		if (sample->keyboard)
		{
			today->keyboard_ticks++;
		}
		if (sample->mouse)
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

void ea_daily_record_micro_pause(ea_daily* daily)
{
	today_record(daily)->micro_pauses++;
}

bool ea_daily_flush(ea_daily* daily, dd_arena* scratch)
{
	return daily_save(daily, scratch);
}

bool ea_daily_is_current_day(const ea_daily* daily)
{
	char today[16];
	date_text(today_of(daily->host), today);
	return daily->count != 0 && strcmp(daily->records[daily->count - 1].date, today) == 0;
}

const ea_daily_record* ea_daily_today(const ea_daily* daily)
{
	LD_CHECK(daily->count != 0);
	return &daily->records[daily->count - 1];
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

/* As on Windows: input since the last sample is counted once, and as the mouse's only if the pointer moved. A locked
   session never counts, and a failed cursor query is not misclassified as keyboard input. */
ea_input_counts ea_classify_input(const bool last_input_changed, const bool cursor_moved,
                                  const bool cursor_query_succeeded, const bool locked)
{
	ea_input_counts counts = {0, 0};
	if (!last_input_changed || !cursor_query_succeeded || locked)
	{
		return counts;
	}
	if (cursor_moved)
	{
		counts.mouse = 1;
	}
	else
	{
		counts.keyboard = 1;
	}
	return counts;
}
