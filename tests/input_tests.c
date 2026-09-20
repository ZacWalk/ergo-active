/* input_tests.c - behavioural checks for the shared input model in model.h: how the facts a platform reads for one sample become a
   sample of keyboard and mouse input, what the next sample compares with, and how a wrapping tick count keeps growing. No system
   call is made: each case states the facts a platform would report. */

#include "ergo-active_tests.h"
#include "model.h"

#include "dd.h"
#include "dd_test.h"

#include <string.h>

enum
{
	/* The margin the X11 source allows for jitter, and a stamp a little later than it. */
	INPUT_MARGIN_NS = 20000000
};

/* The first sample of an account has nothing to compare with, so it is unknown; the samples after it compare. */
static void test_the_first_sample_is_unknown(dd_test* t)
{
	ea_input_stamp stamp;
	memset(&stamp, 0, sizeof stamp);
	DD_EXPECT(t, ea_input_observe(&stamp, true, 1000, 0) == EA_SEEN_UNKNOWN);
	DD_EXPECT(t, ea_input_observe(&stamp, true, 1000, 0) == EA_SEEN_NONE);
	DD_EXPECT(t, ea_input_observe(&stamp, true, 1001, 0) == EA_SEEN_NEW);
	DD_EXPECT(t, ea_input_observe(&stamp, true, 1001, 0) == EA_SEEN_NONE);
}

/* A failed report says nothing and leaves the stamp as it was, so the next report compares with the last one read. */
static void test_a_failed_report_leaves_the_stamp(dd_test* t)
{
	ea_input_stamp stamp;
	memset(&stamp, 0, sizeof stamp);
	(void)ea_input_observe(&stamp, true, 1000, 0);
	DD_EXPECT(t, ea_input_observe(&stamp, false, 0, 0) == EA_SEEN_UNKNOWN);
	DD_EXPECT_EQ_I64(t, 1000, stamp.ns);
	DD_EXPECT(t, ea_input_observe(&stamp, true, 2000, 0) == EA_SEEN_NEW);
}

/* Input no later than the margin is the same input: the margin absorbs a clock's jitter, and more than it is new. */
static void test_the_margin_absorbs_jitter(dd_test* t)
{
	ea_input_stamp stamp;
	memset(&stamp, 0, sizeof stamp);
	(void)ea_input_observe(&stamp, true, 1000, INPUT_MARGIN_NS);
	DD_EXPECT(t, ea_input_observe(&stamp, true, 1000 + INPUT_MARGIN_NS, INPUT_MARGIN_NS) == EA_SEEN_NONE);
	DD_EXPECT(t, ea_input_observe(&stamp, true, 1001 + INPUT_MARGIN_NS, INPUT_MARGIN_NS) == EA_SEEN_NEW);
}

/* Windows' tick since boot wraps every 49.7 days; the unwrapped total keeps growing, and an unchanged tick adds nothing. */
static void test_a_wrapped_tick_count_still_grows(dd_test* t)
{
	DD_EXPECT_EQ_I64(t, INT64_C(4294967306), ea_tick_unwrap(INT64_C(4294967290), UINT32_MAX - 5u, 10u));
	DD_EXPECT_EQ_I64(t, 500, ea_tick_unwrap(500, 7u, 7u));
}

/* Input the pointer moved with is mouse; input with no movement is keyboard; no input is idle, and is known. */
static void test_movement_tells_mouse_from_keyboard(dd_test* t)
{
	ea_input_track track;
	ea_input_sample sample;
	memset(&track, 0, sizeof track);
	sample = ea_input_track_step(&track, &(ea_input_reading){true, 1000, true, 5, 5}, 0);
	DD_EXPECT(t, !sample.known);

	sample = ea_input_track_step(&track, &(ea_input_reading){true, 2000, true, 9, 5}, 0);
	DD_EXPECT(t, sample.known && sample.mouse == 1 && sample.keyboard == 0);

	sample = ea_input_track_step(&track, &(ea_input_reading){true, 3000, true, 9, 5}, 0);
	DD_EXPECT(t, sample.known && sample.mouse == 0 && sample.keyboard == 1);

	sample = ea_input_track_step(&track, &(ea_input_reading){true, 3000, true, 9, 5}, 0);
	DD_EXPECT(t, sample.known && sample.mouse == 0 && sample.keyboard == 0);
}

/* New input whose pointer has no earlier place, or whose place cannot be read now, is unknown: the device is not known. A
   failed read of the pointer drops its place, so the next sample starts again without counting movement across the gap. */
static void test_new_input_without_a_pointer_place_is_unknown(dd_test* t)
{
	ea_input_track track;
	ea_input_sample sample;
	memset(&track, 0, sizeof track);
	sample = ea_input_track_step(&track, &(ea_input_reading){true, 1000, false, 0, 0}, 0);
	DD_EXPECT(t, !sample.known);

	sample = ea_input_track_step(&track, &(ea_input_reading){true, 2000, true, 3, 3}, 0);
	DD_EXPECT(t, !sample.known);

	sample = ea_input_track_step(&track, &(ea_input_reading){true, 3000, true, 4, 3}, 0);
	DD_EXPECT(t, sample.known && sample.mouse == 1);

	sample = ea_input_track_step(&track, &(ea_input_reading){true, 4000, false, 0, 0}, 0);
	DD_EXPECT(t, !sample.known);

	sample = ea_input_track_step(&track, &(ea_input_reading){true, 4000, true, 4, 3}, 0);
	DD_EXPECT(t, sample.known && sample.mouse == 0 && sample.keyboard == 0);

	sample = ea_input_track_step(&track, &(ea_input_reading){true, 5000, true, 4, 3}, 0);
	DD_EXPECT(t, sample.known && sample.keyboard == 1);
}

/* A failed report is unknown whatever the pointer says, and the pointer's place is dropped with it. */
static void test_a_failed_report_is_unknown_and_drops_the_pointer(dd_test* t)
{
	ea_input_track track;
	ea_input_sample sample;
	memset(&track, 0, sizeof track);
	(void)ea_input_track_step(&track, &(ea_input_reading){true, 1000, true, 1, 1}, 0);
	sample = ea_input_track_step(&track, &(ea_input_reading){true, 2000, true, 2, 1}, 0);
	DD_EXPECT(t, sample.known && sample.mouse == 1);

	sample = ea_input_track_step(&track, &(ea_input_reading){false, 0, true, 2, 1}, 0);
	DD_EXPECT(t, !sample.known);
	DD_EXPECT(t, !track.pointer.has);

	sample = ea_input_track_step(&track, &(ea_input_reading){true, 3000, true, 2, 1}, 0);
	DD_EXPECT(t, !sample.known);
}

/* Each kind is one account with its own newest moment, as macOS reports them: a kind the system does not report makes the
   sample unknown, and the kinds that are known classify alone. */
static void test_each_kind_is_observed_on_its_own(dd_test* t)
{
	ea_input_stamp mouse;
	ea_input_stamp keys;
	ea_input_sample sample;
	memset(&mouse, 0, sizeof mouse);
	memset(&keys, 0, sizeof keys);
	(void)ea_input_observe(&mouse, true, 1000, INPUT_MARGIN_NS);
	(void)ea_input_observe(&keys, true, 1000, INPUT_MARGIN_NS);

	sample = ea_input_classify(ea_input_observe(&mouse, true, 1000 + 2 * INPUT_MARGIN_NS, INPUT_MARGIN_NS),
	                           ea_input_observe(&keys, true, 1000, INPUT_MARGIN_NS));
	DD_EXPECT(t, sample.known && sample.mouse == 1 && sample.keyboard == 0);

	sample = ea_input_classify(ea_input_observe(&mouse, false, 0, INPUT_MARGIN_NS),
	                           ea_input_observe(&keys, true, 1000 + 4 * INPUT_MARGIN_NS, INPUT_MARGIN_NS));
	DD_EXPECT(t, !sample.known && sample.mouse == 0 && sample.keyboard == 0);
}

/* A sample is unknown where either kind is: there is no use to record, and no rest either. */
static void test_classify_is_unknown_where_either_kind_is(dd_test* t)
{
	ea_input_sample sample = ea_input_classify(EA_SEEN_UNKNOWN, EA_SEEN_NONE);
	DD_EXPECT(t, !sample.known);
	sample = ea_input_classify(EA_SEEN_NONE, EA_SEEN_UNKNOWN);
	DD_EXPECT(t, !sample.known);
	sample = ea_input_classify(EA_SEEN_NONE, EA_SEEN_NONE);
	DD_EXPECT(t, sample.known && sample.mouse == 0 && sample.keyboard == 0);
	sample = ea_input_classify(EA_SEEN_NONE, EA_SEEN_NEW);
	DD_EXPECT(t, sample.known && sample.mouse == 0 && sample.keyboard == 1);
}

static const dd_test_case cases[] = {
	{"the_first_sample_is_unknown", test_the_first_sample_is_unknown},
	{"a_failed_report_leaves_the_stamp", test_a_failed_report_leaves_the_stamp},
	{"the_margin_absorbs_jitter", test_the_margin_absorbs_jitter},
	{"a_wrapped_tick_count_still_grows", test_a_wrapped_tick_count_still_grows},
	{"movement_tells_mouse_from_keyboard", test_movement_tells_mouse_from_keyboard},
	{"new_input_without_a_pointer_place_is_unknown", test_new_input_without_a_pointer_place_is_unknown},
	{"a_failed_report_is_unknown_and_drops_the_pointer", test_a_failed_report_is_unknown_and_drops_the_pointer},
	{"each_kind_is_observed_on_its_own", test_each_kind_is_observed_on_its_own},
	{"classify_is_unknown_where_either_kind_is", test_classify_is_unknown_where_either_kind_is},
};

const dd_test_suite ea_input_suite = {"input", cases, sizeof cases / sizeof cases[0]};
