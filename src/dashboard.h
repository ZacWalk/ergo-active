/* dashboard.h - the dashboard's state and its policy: what a timer period does to the activity window, the day's figures and
   the reminders, what the edit and the slider set, and what the agent reads. No window, tray or system call is made here:
   the application applies what the calls return - the balloon to show, the urgency, the status line - and asks the window
   to build and paint. */

#ifndef EA_DASHBOARD_H
#define EA_DASHBOARD_H

#include "model.h"

#include "libdesktop/base.h"
#include "libdesktop/text/json_write.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum
{
	/* The timer period: a sample of the input is taken at this many milliseconds. */
	EA_PERIOD_MS = 10000,
	/* History and settings are saved this often while the application runs. */
	EA_FLUSH_TICKS = 5 * EA_TICKS_PER_MINUTE,
	EA_BALLOON_TITLE_BYTES = 96,
	EA_BALLOON_TEXT_BYTES = 256,
	EA_BALLOON_TIP_BYTES = 128,
	EA_NOTICE_BYTES = 256
};

/* A reminder the tray shows as a balloon: its title, its text and the tooltip it leaves behind. */
typedef struct ea_balloon
{
	bool pending;
	char title[EA_BALLOON_TITLE_BYTES];
	char text[EA_BALLOON_TEXT_BYTES];
	char tooltip[EA_BALLOON_TIP_BYTES];
} ea_balloon;

/* The stores the dashboard reports failures of, each with the last failure it logged. */
typedef enum ea_report
{
	EA_REPORT_USAGE = 0,
	EA_REPORT_HISTORY,
	EA_REPORT_SETTINGS,
	EA_REPORT_COUNT
} ea_report;

typedef struct ea_dashboard
{
	ea_usage usage;
	ea_daily daily;
	ea_delay delay;
	const ea_host* host;
	dd_arena* scratch;
	uint64_t last_timer_ms;
	int32_t last_balloon_ticks;
	int32_t posture_tip_index;
	int32_t ticks_since_flush;
	int32_t urgency;
	bool activity_known;
	bool tray_installed;
	bool save_due;          /* a periodic save is due: the application takes a snapshot with ea_dashboard_snapshot */
	uint64_t save_sequence; /* the sequence of the last save made: only its outcome is applied */
	int32_t delay_saved;    /* the break interval the settings last held */
	char notice[EA_NOTICE_BYTES]; /* the last reminder, shown in the window where there is no tray */
	char status[EA_NOTICE_BYTES]; /* the tray's tooltip and, with no tray, the window's title */
	char reported[EA_REPORT_COUNT][EA_NOTICE_BYTES];
	ea_balloon balloon;
} ea_dashboard;

/* Starts the dashboard: loads the window, the day and the break interval from the host, with stored set where the files
   are kept. Storage errors, and damage that was not loaded, are logged. */
void ea_dashboard_open(ea_dashboard* d, const ea_host* host, bool stored, dd_arena* scratch);
/* The window is attached: the timer starts from now, and a break completed while the application was closed is counted. */
void ea_dashboard_attach(ea_dashboard* d, uint64_t now_ms);
/* Whether the tray is installed, which decides where a reminder shows. */
void ea_dashboard_set_tray(ea_dashboard* d, bool installed);
/* How many whole timer periods have passed since the last one taken, which are taken now. */
uint64_t ea_dashboard_take_periods(ea_dashboard* d, uint64_t now_ms);
/* One timer period, or several in a row, once the input and the lock have been read: the window is aged over the gap,
   the input recorded and the reminders decided. Balloons and status are left for the application to apply. */
void ea_dashboard_apply(ea_dashboard* d, uint64_t periods, ea_input_sample input, bool locked);
/* Whether a periodic save is due. */
bool ea_dashboard_save_due(const ea_dashboard* d);
/* Formats the window and the day as they stand, into history and usage, which hold at least EA_HISTORY_MAX_BYTES and
   EA_USAGE_FILE_BYTES. The save is sequenced: its outcome is applied only while it is the latest, see ea_dashboard_saved. */
void ea_dashboard_snapshot(ea_dashboard* d, dd_slice_u8 history, dd_slice_u8 usage, ea_files* files,
                           uint64_t* sequence);
/* A save's outcome, as the writer published it: applied where it is the latest save made, and dropped where a later one
   has been made, which reports its own. */
void ea_dashboard_saved(ea_dashboard* d, const ea_outcome* outcome);
/* Writes the break interval where it has changed since it was last written. Only the loop's thread calls it. */
void ea_dashboard_save_delay_if_changed(ea_dashboard* d);
/* Saves the window, the day and the break interval now, on the calling thread, logging what fails. */
void ea_dashboard_flush(ea_dashboard* d);
/* The dashboard is going away: it saves. */
void ea_dashboard_close(ea_dashboard* d);

/* What the edit box said: its text was typed. Keeps the digits it holds and returns true when the edit must be shown the
   digits instead, which the application does by reading the delay's text and version. */
bool ea_dashboard_edit_changed(ea_dashboard* d, dd_string typed);
/* The edit's text was accepted: the value's digits are what it shows from now on. */
void ea_dashboard_edit_committed(ea_dashboard* d);
/* The slider moved to value. */
void ea_dashboard_slider_moved(ea_dashboard* d, int32_t value);
/* The agent sets the break interval, clamped; returns what it was set to. */
int32_t ea_dashboard_set_break_interval(ea_dashboard* d, int32_t minutes);

/* What the agent reads: today's figures and the state of the reminder, as JSON and as words. */
void ea_dashboard_agent_view(const ea_dashboard* d, txt_json_writer* json, ld_string_buf* text);
void ea_dashboard_agent_summary(const ea_dashboard* d, int32_t bucket_minutes, txt_json_writer* json,
                                ld_string_buf* text);
void ea_dashboard_agent_history(const ea_dashboard* d, int32_t max_days, txt_json_writer* json, ld_string_buf* text);

/* What the window's close button does. With a tray, ask whether to hide or exit, unless the session is ending. */
typedef enum ea_close
{
	EA_CLOSE_NOW = 0,
	EA_CLOSE_ASK
} ea_close;

ea_close ea_close_decision(bool session_ending, bool tray_installed);

#endif
