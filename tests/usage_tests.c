/* usage_tests.c - behavioural checks for the rolling activity window and the daily statistics in model.h. No window and no
   real file is touched: the files, the clock and the day are in memory. */

#include "ergo-active_tests.h"
#include "memory_host.h"
#include "model.h"

#include "dd.h"
#include "dd_test.h"

#include <string.h>

enum
{
	TEST_UNITS_PER_SECOND = 10000000,
	/* Where usage.dat keeps the first use, and the two counters: after the version, the uses and the markers. */
	USAGE_FIRST_USE = 4,
	USAGE_LAST_BREAK = 4 + EA_MAX_USES * 16 + EA_MAX_USES,
	USAGE_NOW_BREAK = USAGE_LAST_BREAK + 4
};

static memory_store store;
static ea_host host;
static dd_arena scratch;

/* A fresh store at its fixed instant, and a scratch arena from the test's allocator, which done gives back. */
static void begin(dd_test* t)
{
	memset(&store, 0, sizeof store);
	host = memory_host(&store);
	dd_arena_init_growable(&scratch, t->alloc, 0);
}

static void done(void)
{
	dd_arena_free(&scratch);
}

static void work(ea_usage* usage, const int32_t minutes)
{
	for (int32_t i = 0; i < minutes * EA_TICKS_PER_MINUTE; ++i)
	{
		(void)ea_usage_step(usage, 1, 0);
	}
}

static bool same_local_day(const int64_t a, const int64_t b)
{
	const ea_day da = host.local_day(host.ctx, a);
	const ea_day db = host.local_day(host.ctx, b);
	return da.year == db.year && da.month == db.month && da.day == db.day;
}

/* Puts a value into the stored usage.dat, little-endian, as the file holds it. */
static void put_stored(const size_t offset, const uint64_t value, const size_t bytes)
{
	for (size_t i = 0; i < bytes; ++i)
	{
		store.usage[offset + i] = (uint8_t)(value >> (8 * i));
	}
}

/* Time the timer never saw. */
static void test_gaps_count_as_time_away(dd_test* t)
{
	static ea_usage usage;
	begin(t);
	ea_usage_open(&usage, &host, false, &scratch);
	work(&usage, 10);
	DD_EXPECT_EQ_I64(t, 10, ea_usage_last_break_minutes(&usage));

	(void)ea_usage_age(&usage, 2 * EA_TICKS_PER_MINUTE);
	/* a gap shorter than a break extends the stretch, and moves the earlier activity back by the gap */
	DD_EXPECT_EQ_I64(t, 12, ea_usage_last_break_minutes(&usage));
	DD_EXPECT(t, usage.uses[2 * EA_TICKS_PER_MINUTE].mouse == 1 && usage.uses[0].mouse == 0);

	/* a gap that makes three idle minutes is a break, and the break band covers it */
	(void)ea_usage_age(&usage, EA_THREE_MINUTES);
	DD_EXPECT_EQ_I64(t, 0, ea_usage_last_break_minutes(&usage));
	DD_EXPECT(t, usage.break_markers[0] == 1 && usage.break_markers[EA_THREE_MINUTES - 1] == 1);

	work(&usage, 1);
	DD_EXPECT_EQ_I64(t, 1, ea_usage_last_break_minutes(&usage));
	done();
}

/* A break that starts before a gap completes once the idle run reaches three minutes, and resets the stretch. */
static void test_a_break_can_straddle_a_gap(dd_test* t)
{
	static ea_usage usage;
	bool completed = false;
	begin(t);
	ea_usage_open(&usage, &host, false, &scratch);
	work(&usage, 5);
	(void)ea_usage_age(&usage, 2 * EA_TICKS_PER_MINUTE);

	for (int32_t i = 0; i < EA_TICKS_PER_MINUTE && !completed; ++i)
	{
		completed = ea_usage_step(&usage, 0, 0).break_completed;
	}
	DD_EXPECT(t, completed);
	DD_EXPECT_EQ_I64(t, 0, ea_usage_last_break_minutes(&usage));
	done();
}

static void test_long_gaps(dd_test* t)
{
	static ea_usage usage;
	bool empty = true;
	begin(t);
	ea_usage_open(&usage, &host, false, &scratch);
	work(&usage, 30);
	/* ten years away is a break, and leaves no old activity on the graph */
	(void)ea_usage_age(&usage, INT64_C(3650) * 24 * 60 * EA_TICKS_PER_MINUTE);
	DD_EXPECT_EQ_I64(t, 0, ea_usage_last_break_minutes(&usage));
	for (size_t i = 0; i < EA_MAX_USES; ++i)
	{
		empty = empty && usage.uses[i].mouse == 0 && usage.uses[i].keyboard == 0;
	}
	DD_EXPECT(t, empty);

	/* the next stretch counts normally */
	work(&usage, 1);
	DD_EXPECT_EQ_I64(t, 1, ea_usage_last_break_minutes(&usage));
	DD_EXPECT_EQ_I64(t, 19, ea_usage_minutes_until_warning(&usage, 20));

	/* an empty or negative gap changes nothing */
	(void)ea_usage_age(&usage, 0);
	(void)ea_usage_age(&usage, -5);
	DD_EXPECT_EQ_I64(t, 1, ea_usage_last_break_minutes(&usage));
	done();
}

static void test_a_gap_reports_the_break_it_completes(dd_test* t)
{
	static ea_usage usage;
	ea_step_events lunch;
	begin(t);
	ea_usage_open(&usage, &host, false, &scratch);
	work(&usage, 10);
	/* a gap one tick short of a break reports none; the tick that makes three idle minutes reports it, once */
	DD_EXPECT(t, !ea_usage_age(&usage, EA_THREE_MINUTES - 1).break_completed);
	DD_EXPECT(t, ea_usage_age(&usage, 1).break_completed);
	DD_EXPECT(t, !ea_usage_age(&usage, 60 * EA_TICKS_PER_MINUTE).break_completed);

	/* an hour away after work is a break, not a micro-pause */
	work(&usage, 1);
	lunch = ea_usage_age(&usage, 60 * EA_TICKS_PER_MINUTE);
	DD_EXPECT(t, lunch.break_completed);
	DD_EXPECT(t, !lunch.micro_pause);

	DD_EXPECT(t, !ea_usage_age(&usage, 0).break_completed && !ea_usage_age(&usage, -1).break_completed);
	done();
}

/* Which day a gap belongs to: a moment is on its own day, and two days ago is another. */
static void test_only_a_gap_that_began_today_counts_today(dd_test* t)
{
	int64_t now;
	begin(t);
	now = host.utc_now(host.ctx);
	DD_EXPECT(t, same_local_day(now, now));
	DD_EXPECT(t, !same_local_day(now - INT64_C(2) * 24 * 60 * 60 * TEST_UNITS_PER_SECOND, now));
	done();
}

/* A day with no ticks yet scores 100, not 0, which is the score compute_score gives it, and the record is today's: the
   day of the store's instant in UTC, wherever the test runs. */
static void test_a_new_day_opens_with_its_score(dd_test* t)
{
	static ea_daily stats;
	const ea_daily_record* today;
	begin(t);
	ea_daily_open(&stats, &host, false, &scratch);
	today = ea_daily_today(&stats);
	DD_EXPECT_EQ_I64(t, 100, today->score);
	DD_EXPECT_EQ_I64(t, ea_daily_compute_score(today, 0), today->score);
	DD_EXPECT(t, ea_daily_is_current_day(&stats));
	DD_EXPECT(t, strcmp(today->date, "2026-03-04") == 0);
	done();
}

static void test_history_rows(dd_test* t)
{
	static const char* const damaged[] = {
		("date,active_minutes,break_count,longest_stretch,score,keyboard_ticks,mouse_ticks,idle_ticks,locked_ticks,"
	     "micro_pauses\n"),
		"garbage line without commas\n",
		",,,,,,,,,\n",
		"2026-1-01,1,2,3,4,5,6,7,8,9\n",
		"2026-10-01x,1,2,3,4,5,6,7,8,9\n",
		/* figures no day holds: negative, a score past 100, a stretch past what the window counts */
		"2026-10-03,-1,2,3,4,5,6,7,8,9\n",
		"2026-10-03,1,2,3,101,5,6,7,8,9\n",
		"2026-10-03,1,2,357913942,4,5,6,7,8,9\n",
		"2026-10-03,1,2,3,4,5,6,7,8,-9\n",
	};
	ea_daily_record r;

	/* a row this version writes is read back */
	memset(&r, 0, sizeof r);
	DD_EXPECT(t, ea_daily_parse_record(dd_string_cstr("2026-10-02,10,1,5,100,1,2,3,4,5\n"), &r));
	DD_EXPECT(t, strcmp(r.date, "2026-10-02") == 0);
	DD_EXPECT_EQ_I64(t, 10, r.active_minutes);
	DD_EXPECT_EQ_I64(t, 5, r.micro_pauses);

	/* a row from before micro-pauses is still read */
	memset(&r, 0, sizeof r);
	DD_EXPECT(t, ea_daily_parse_record(dd_string_cstr("2026-08-19,23,1,20,100,18,125,37,0\n"), &r));
	DD_EXPECT_EQ_I64(t, 0, r.micro_pauses);

	/* a row with a non-ASCII date is skipped: a date save could not write back would fail every later save */
	memset(&r, 0, sizeof r);
	DD_EXPECT(t, !ea_daily_parse_record(dd_string_cstr("\xC3\xBC"
	                                                   "n"
	                                                   "\xC3\xAF"
	                                                   "c"
	                                                   "\xC3\xB6"
	                                                   "d"
	                                                   "\xC3\xA9"
	                                                   ",1,2,3,4,5,6,7,8,9\n"),
	                                    &r));

	/* a row with the largest figures is read, and scored without overflow */
	memset(&r, 0, sizeof r);
	DD_EXPECT(t, ea_daily_parse_record(dd_string_cstr("2026-10-04,357913941,357913941,357913941,0,357913941,357913941,"
	                                                  "357913941,357913941,357913941\n"),
	                                   &r));
	DD_EXPECT_EQ_I64(t, 0, ea_daily_compute_score(&r, EA_MIN_DELAY));

	/* the header, garbage, malformed dates and figures out of range are skipped */
	for (size_t i = 0; i < sizeof damaged / sizeof damaged[0]; ++i)
	{
		memset(&r, 0, sizeof r);
		DD_EXPECT(t, !ea_daily_parse_record(dd_string_cstr(damaged[i]), &r));
	}
}

/* A window file with a count this version never writes is damaged and not loaded; the largest counts it holds stop there
   rather than overflow. */
static void test_a_damaged_window_file_is_not_loaded(dd_test* t)
{
	static ea_usage usage;
	static ea_usage reopened;
	begin(t);
	ea_usage_open(&usage, &host, true, &scratch);
	work(&usage, 5);

	/* a negative use: the window starts empty */
	(void)ea_usage_flush(&usage, &scratch);
	put_stored(USAGE_FIRST_USE, UINT64_MAX, 8);
	ea_usage_open(&reopened, &host, true, &scratch);
	DD_EXPECT_EQ_I64(t, 0, ea_usage_last_break_minutes(&reopened));
	DD_EXPECT_EQ_I64(t, 0, reopened.uses[1].mouse);

	/* a negative count since the last break: likewise */
	(void)ea_usage_flush(&usage, &scratch);
	put_stored(USAGE_LAST_BREAK, UINT32_MAX, 4);
	ea_usage_open(&reopened, &host, true, &scratch);
	DD_EXPECT_EQ_I64(t, 0, ea_usage_last_break_minutes(&reopened));
	DD_EXPECT_EQ_I64(t, 0, reopened.uses[1].mouse);

	/* the largest counts load, and a step leaves them at their largest */
	(void)ea_usage_flush(&usage, &scratch);
	put_stored(USAGE_LAST_BREAK, INT32_MAX, 4);
	ea_usage_open(&reopened, &host, true, &scratch);
	DD_EXPECT_EQ_I64(t, 1, reopened.uses[1].mouse);
	(void)ea_usage_step(&reopened, 1, 0);
	DD_EXPECT_EQ_I64(t, INT32_MAX / EA_TICKS_PER_MINUTE, ea_usage_last_break_minutes(&reopened));

	/* an idle run at its largest stays a break */
	put_stored(USAGE_NOW_BREAK, INT32_MAX, 4);
	ea_usage_open(&reopened, &host, true, &scratch);
	DD_EXPECT(t, !ea_usage_step(&reopened, 0, 0).break_completed);
	DD_EXPECT_EQ_I64(t, 0, ea_usage_last_break_minutes(&reopened));
	done();
}

static void test_storage_round_trip(dd_test* t)
{
	static ea_usage usage;
	static ea_daily stats;
	static ea_usage reopened_usage;
	static ea_daily reopened_stats;
	static ea_usage failed_usage;
	static ea_daily failed_stats;
	const ea_tick_sample typed = {.keyboard = true, .stretch_minutes = 1, .break_interval = 50};
	int32_t writes;
	begin(t);
	ea_usage_open(&usage, &host, true, &scratch);
	work(&usage, 5);
	(void)ea_usage_flush(&usage, &scratch);

	ea_daily_open(&stats, &host, true, &scratch);
	for (int32_t i = 0; i < EA_TICKS_PER_MINUTE; ++i)
	{
		ea_daily_record_tick(&stats, &typed);
	}
	(void)ea_daily_flush(&stats, &scratch);

	/* the rolling activity window and the daily statistics survive a storage round trip */
	ea_usage_open(&reopened_usage, &host, true, &scratch);
	DD_EXPECT_EQ_I64(t, 5, ea_usage_last_break_minutes(&reopened_usage));
	ea_daily_open(&reopened_stats, &host, true, &scratch);
	DD_EXPECT_EQ_I64(t, 1, ea_daily_today(&reopened_stats)->active_minutes);
	DD_EXPECT_EQ_I64(t, EA_TICKS_PER_MINUTE, ea_daily_today(&reopened_stats)->keyboard_ticks);

	/* a publication failure is returned and retained for notification */
	store.fail_writes = true;
	DD_EXPECT(t, !ea_usage_flush(&usage, &scratch));
	DD_EXPECT(t, strcmp(usage.error, "test publication failure") == 0);
	DD_EXPECT(t, !ea_daily_flush(&stats, &scratch));
	DD_EXPECT(t, strcmp(stats.error, "test publication failure") == 0);
	store.fail_writes = false;

	/* a read failure other than a missing file is retained for the startup notice */
	store.fail_reads = true;
	ea_usage_open(&failed_usage, &host, true, &scratch);
	ea_daily_open(&failed_stats, &host, true, &scratch);
	DD_EXPECT(t, strcmp(failed_usage.error, "test read failure") == 0);
	DD_EXPECT(t, strcmp(failed_stats.error, "test read failure") == 0);
	store.fail_reads = false;

	/* regression: a window and days whose files could not be read write nothing over them, so no history is lost */
	writes = store.file_writes;
	work(&failed_usage, 1);
	ea_daily_record_tick(&failed_stats, &typed);
	DD_EXPECT(t, ea_usage_flush(&failed_usage, &scratch));
	DD_EXPECT(t, ea_daily_flush(&failed_stats, &scratch));
	DD_EXPECT_EQ_I64(t, writes, store.file_writes);
	ea_usage_open(&reopened_usage, &host, true, &scratch);
	DD_EXPECT_EQ_I64(t, 5, ea_usage_last_break_minutes(&reopened_usage));
	ea_daily_open(&reopened_stats, &host, true, &scratch);
	DD_EXPECT_EQ_I64(t, 1, ea_daily_today(&reopened_stats)->active_minutes);
	done();
}

/* The 20-20-20 rule: a twenty-minute mark is due until shown, wherever the stretch passes it, and a break starts the
   marks again. */
static void test_an_eye_mark_stays_due_until_shown(dd_test* t)
{
	static ea_usage usage;
	begin(t);
	ea_usage_open(&usage, &host, false, &scratch);
	work(&usage, 19);
	(void)ea_usage_step(&usage, 1, 0);
	DD_EXPECT(t, !ea_usage_should_show_eye_reminder(&usage));
	/* a gap passes the mark; the mark is still due once the input is active again */
	(void)ea_usage_age(&usage, EA_TICKS_PER_MINUTE);
	work(&usage, 1);
	DD_EXPECT(t, ea_usage_should_show_eye_reminder(&usage));
	work(&usage, 1);
	DD_EXPECT(t, ea_usage_should_show_eye_reminder(&usage));
	ea_usage_eye_reminder_shown(&usage);
	DD_EXPECT(t, !ea_usage_should_show_eye_reminder(&usage));
	work(&usage, 17);
	DD_EXPECT(t, !ea_usage_should_show_eye_reminder(&usage));
	work(&usage, 1);
	DD_EXPECT(t, ea_usage_should_show_eye_reminder(&usage));
	/* a break clears what was due */
	(void)ea_usage_age(&usage, EA_THREE_MINUTES);
	work(&usage, 1);
	DD_EXPECT(t, !ea_usage_should_show_eye_reminder(&usage));
	done();
}

static const dd_test_case cases[] = {
	{"an_eye_mark_stays_due_until_shown", test_an_eye_mark_stays_due_until_shown},
	{"gaps_count_as_time_away", test_gaps_count_as_time_away},
	{"a_break_can_straddle_a_gap", test_a_break_can_straddle_a_gap},
	{"long_gaps", test_long_gaps},
	{"a_gap_reports_the_break_it_completes", test_a_gap_reports_the_break_it_completes},
	{"only_a_gap_that_began_today_counts_today", test_only_a_gap_that_began_today_counts_today},
	{"a_new_day_opens_with_its_score", test_a_new_day_opens_with_its_score},
	{"history_rows", test_history_rows},
	{"a_damaged_window_file_is_not_loaded", test_a_damaged_window_file_is_not_loaded},
	{"storage_round_trip", test_storage_round_trip},
};

const dd_test_suite ea_usage_suite = {"usage", cases, sizeof cases / sizeof cases[0]};
