/* agent.c - the agent's description and tools: the three the dashboard offers, with the names, arguments, words and JSON the
   documentation describes. Each tool reads the dashboard's state and answers with its words and its structured JSON. Every
   string a call makes lives in the agent arena, which the call restores when it returns. */

#include "app.h"

#include "dashboard.h"

#include "libdesktop/text/json_write.h"
#include "libdesktop/ui/agent.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

enum
{
	EA_AGENT_TEXT_BYTES = 4096,
	EA_DEFAULT_BUCKET_MINUTES = 15,
	EA_DEFAULT_DAYS = 30
};

static const char summary_description[] =
	"Returns today's ergonomic score, active/keyboard/mouse/idle/locked minutes, break count, longest stretch, "
	"micro-pauses, next-break countdown, urgency and the rolling 4-hour timeline aggregated into buckets (default 15 "
	"minutes).";

static const char summary_schema[] =
	"{\"type\":\"object\",\"properties\":{\"bucket_minutes\":{\"type\":\"integer\",\"minimum\":5,\"maximum\":60,"
	"\"description\":\"Minutes per timeline bucket across the 4-hour window (default 15)\"}},"
	"\"additionalProperties\":false}";

static const char history_description[] =
	"Returns up to 30 days of stored daily records (date, score, active/keyboard/mouse/idle/locked minutes, breaks, "
	"longest stretch, micro-pauses) plus period averages.";

static const char history_schema[] =
	"{\"type\":\"object\",\"properties\":{\"days\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":30,"
	"\"description\":\"Maximum recent days to return (default 30)\"}},\"additionalProperties\":false}";

static const char interval_description[] =
	"Sets the dashboard's break reminder interval in minutes (clamped to 20..120), syncing both the slider and numeric "
	"box. Kept in memory for the agent session without modifying the user's saved settings.";

static const char interval_schema[] =
	"{\"type\":\"object\",\"properties\":{\"minutes\":{\"type\":\"integer\",\"minimum\":20,\"maximum\":120,"
	"\"description\":\"Break interval in minutes (20..120)\"}},\"required\":[\"minutes\"],\"additionalProperties\":false}";

static const char overview_topic[] =
	"Using ergo-active over MCP:\n"
	"- activity_summary returns today's score, active/keyboard/mouse/idle/locked minutes, break urgency, next break "
	"countdown and bucketed 4-hour activity timeline.\n"
	"- activity_history returns up to 30 days of daily records from history.csv plus period averages.\n"
	"- break_interval_set sets the break reminder interval in minutes (20..120, kept in memory during the session; "
	"requires write).\n"
	"- ui_state reports live dashboard cards and break interval; screenshot captures the dashboard.\n"
	"- Pass -data:<folder> on the command line to inspect a specific or synthetic history folder.";

static const char agent_instructions[] =
	"ergo-active's break-reminder dashboard: today's activity, breaks and score, 30-day history and the last four hours of "
	"keyboard and mouse use. Use activity_summary for today's breakdown and 4-hour timeline, activity_history for "
	"multi-day trends, and break_interval_set (20..120 minutes) to adjust the reminder interval. A session reads the "
	"user's history (or -data:<folder>) without taking the instance lock, saves nothing and shows no tray icon.";

/* ---- The tools -------------------------------------------------------------------------------------------------------- */

static void run_summary(void* ctx, ui_agent_call* call)
{
	ea_app* a = ea_app_state();
	const dd_arena_mark mark = dd_arena_save(&a->agent_arena);
	ui_agent_result* r = ui_agent_call_result(call);
	txt_json_writer* json = ui_agent_result_json(r);
	ld_string_buf text = ld_string_buf_make(dd_arena_bytes(&a->agent_arena, EA_AGENT_TEXT_BYTES));
	double bucket = EA_DEFAULT_BUCKET_MINUTES;
	(void)ctx;
	if (!ui_agent_arg_number(call, dd_string_cstr("bucket_minutes"), &bucket))
	{
		bucket = EA_DEFAULT_BUCKET_MINUTES;
	}
	txt_json_writer_object(json);
	ea_dashboard_agent_summary(&a->dashboard, (int32_t)bucket, json, &text);
	txt_json_writer_end_object(json);
	ui_agent_result_say(r, ld_string_buf_text(&text));
	dd_arena_restore(&a->agent_arena, mark);
}

static void run_history(void* ctx, ui_agent_call* call)
{
	ea_app* a = ea_app_state();
	const dd_arena_mark mark = dd_arena_save(&a->agent_arena);
	ui_agent_result* r = ui_agent_call_result(call);
	txt_json_writer* json = ui_agent_result_json(r);
	ld_string_buf text = ld_string_buf_make(dd_arena_bytes(&a->agent_arena, EA_AGENT_TEXT_BYTES));
	double days = EA_DEFAULT_DAYS;
	(void)ctx;
	if (!ui_agent_arg_number(call, dd_string_cstr("days"), &days))
	{
		days = EA_DEFAULT_DAYS;
	}
	txt_json_writer_object(json);
	ea_dashboard_agent_history(&a->dashboard, (int32_t)days, json, &text);
	txt_json_writer_end_object(json);
	ui_agent_result_say(r, ld_string_buf_text(&text));
	dd_arena_restore(&a->agent_arena, mark);
}

static void run_interval(void* ctx, ui_agent_call* call)
{
	ea_app* a = ea_app_state();
	const dd_arena_mark mark = dd_arena_save(&a->agent_arena);
	ui_agent_result* r = ui_agent_call_result(call);
	txt_json_writer* json = ui_agent_result_json(r);
	ld_string_buf view = ld_string_buf_make(dd_arena_bytes(&a->agent_arena, EA_AGENT_TEXT_BYTES));
	ld_string_buf text = ld_string_buf_make(dd_arena_bytes(&a->agent_arena, EA_AGENT_TEXT_BYTES));
	double minutes = EA_MIN_DELAY;
	int32_t applied;
	char lead[64];
	(void)ctx;
	(void)ui_agent_arg_number(call, dd_string_cstr("minutes"), &minutes);
	applied = ea_dashboard_set_break_interval(&a->dashboard, (int32_t)minutes);
	ea_views_sync();

	txt_json_writer_object(json);
	ea_dashboard_agent_view(&a->dashboard, json, &view);
	txt_json_writer_end_object(json);

	(void)snprintf(lead, sizeof lead, "Break interval set to %" PRId32 " minutes. ", applied);
	ld_string_buf_add(&text, dd_string_cstr(lead));
	ld_string_buf_add(&text, ld_string_buf_text(&view));
	ui_agent_result_say(r, ld_string_buf_text(&text));
	dd_arena_restore(&a->agent_arena, mark);
}

static const ui_agent_tool ea_tools[] = {
	{.name = DD_STR("activity_summary"),
     .title = DD_STR("Read today's activity and 4-hour timeline"),
     .description = {(const uint8_t*)summary_description, sizeof summary_description - 1},
     .input_schema = {(const uint8_t*)summary_schema, sizeof summary_schema - 1},
     .tier = UI_AGENT_TIER_READ,
     .flags = UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_NEEDS_WINDOW,
     .run = run_summary},
	{.name = DD_STR("activity_history"),
     .title = DD_STR("Read multi-day activity history"),
     .description = {(const uint8_t*)history_description, sizeof history_description - 1},
     .input_schema = {(const uint8_t*)history_schema, sizeof history_schema - 1},
     .tier = UI_AGENT_TIER_READ,
     .flags = UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_IDEMPOTENT | UI_AGENT_TOOL_NEEDS_WINDOW,
     .run = run_history},
	{.name = DD_STR("break_interval_set"),
     .title = DD_STR("Set break reminder interval"),
     .description = {(const uint8_t*)interval_description, sizeof interval_description - 1},
     .input_schema = {(const uint8_t*)interval_schema, sizeof interval_schema - 1},
     .tier = UI_AGENT_TIER_WRITE,
     .flags = UI_AGENT_TOOL_NEEDS_WINDOW,
     .run = run_interval},
};

static const ui_agent_topic ea_topics[] = {
	{.name = DD_STR("overview"), .text = {(const uint8_t*)overview_topic, sizeof overview_topic - 1}},
};

/* The commands' states before the windows are read: Hide to tray shows only where there is a tray. Exit's tier, in the
   command table, refuses it to a session: it stays the watching user's way to close the window. */
static void update(void* ctx)
{
	(void)ctx;
	ea_update_commands();
}

static void view(void* ctx, ui_agent_out* out, size_t listed)
{
	(void)ctx;
	(void)listed;
	ea_dashboard_agent_view(&ea_app_state()->dashboard, out->json, out->text);
}

static const ui_agent_app ea_agent = {
	.name = DD_STR("ergo-active"),
	.version = DD_STR("1.2.0"),
	.instructions = {(const uint8_t*)agent_instructions, sizeof agent_instructions - 1},
	.topics = ea_topics,
	.topic_count = sizeof ea_topics / sizeof ea_topics[0],
	.tools = ea_tools,
	.tool_count = sizeof ea_tools / sizeof ea_tools[0],
	.update = update,
	.view = view,
};

const ui_agent_app* ea_agent_app(void)
{
	return &ea_agent;
}
