/* views.c - ergo-active's views: the dashboard, a definition of rows over a block in the application's state, and the
   close question over it. The block holds each control's state and the text it shows; ea_views_sync writes that text
   from the dashboard and asks ui to draw what changed. The ring, the graph and the swatches are canvases painted from
   chart.c's pictures, which are drawn again when the data or their size moves. */

#include "app.h"

#include "chart.h"
#include "dashboard.h"
#include "model.h"

#include "libdesktop/draw/color.h"
#include "libdesktop/draw/list.h"
#include "libdesktop/draw/textures.h"
#include "libdesktop/platform.h"
#include "libdesktop/ui.h"

#include <inttypes.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

enum
{
	/* The least ring worth drawing, in dips. */
	EA_MIN_PIE_SIZE = 20,
	/* The axis under the graph: its height, and its ticks'. */
	EA_AXIS = 3,
	EA_TICK_HEIGHT = 3,
	EA_AXIS_MARKS = 4,
	EA_QUESTION_WIDTH = 420,
	EA_TITLE_WIDTH = 128,
	EA_SCORE_WIDTH = 84,
	EA_HEADER_GAP = 8,
	EA_NOTICE_WIDTH = 420,
	EA_SLIDER_WIDTH = 180,
	EA_MICRO_WIDTH = 138
};

static const char* const pie_labels[EA_PIE_SEGMENTS] = {"Keyboard", "Mouse", "Idle", "Locked", "Off"};
static const int32_t axis_marks[EA_AXIS_MARKS] = {30, 60, 120, 180};

static const char close_question[] =
	"Hide to the tray to keep getting break reminders. Exit to stop monitoring and reminders.";

/* ---- The tables ---------------------------------------------------------------------------------------------------- */

const ui_command ea_commands[EA_COMMAND_COUNT] = {
	{.id = EA_CMD_HIDE, .text = DD_STR("Hide to tray"), .name = DD_STR("file_hide_to_tray")},
	/* Exit stays the watching user's way to close the window: a session is refused it. */
	{.id = EA_CMD_EXIT,
     .text = DD_STR("Exit"),
     .name = DD_STR("file_exit"),
     .tier = UI_AGENT_TIER_REFUSED,
     .role = UI_COMMAND_ROLE_QUIT},
	{.id = EA_CMD_RESTORE, .text = DD_STR("Restore"), .name = DD_STR("tray_restore")},
};

static const ui_menu_entry tray_entries[] = {
	{.kind = UI_MENU_COMMAND, .command = EA_CMD_RESTORE},
	{.kind = UI_MENU_COMMAND, .command = EA_CMD_EXIT},
};

const ui_menu ea_menus[EA_MENU_COUNT] = {
	{.id = EA_MENU_TRAY, .entries = tray_entries, .entry_count = sizeof tray_entries / sizeof tray_entries[0]},
};

/* The dashboard's colours, as ui reads them: 0xAABBGGRR. What is zero is the dark theme's. */
const ui_theme ea_theme = {
	.dark = 1,
	.ground = 0xFF2E1A1A, /* EA_COLOR_BACKGROUND */
	.panel = 0xFF3A2424,  /* EA_COLOR_SURFACE */
	.raised = 0xFF3A2424,
	.text = 0xFFE0E0E0,       /* EA_COLOR_TEXT */
	.text_muted = 0xFF988080, /* EA_COLOR_DIM_TEXT */
	.accent = 0xFFDC9B3A,     /* EA_COLOR_ACCENT */
	.focus_ring = 0xFFDC9B3A,
	.edit = 0xFF3A2424, /* the interval's box stands on the surface, as it always did */
	.edit_text = 0xFFE0E0E0,
	.error = 0xFF4040E0,   /* EA_COLOR_RED */
	.warning = 0xFF20A0E0, /* EA_COLOR_YELLOW */
	.success = 0xFF6FC94E, /* EA_COLOR_GREEN */
};

/* ---- The dashboard's definition ------------------------------------------------------------------------------------ */

/* Its rows depth-first: the header with summary cards, pie and graph side by side, and the bar of controls and actions.
   The pie takes 28 shares of the content's width, never under 180 dips, and the graph 72. The axis's labels sit in
   shares of the graph's width that put each under its tick. */
_Static_assert(sizeof(ea_dashboard_view) <= UINT32_MAX, "ea_dashboard_view fits uint32_t");
_Static_assert(sizeof(ea_question_view) <= UINT32_MAX, "ea_question_view fits uint32_t");

static const ui_def dashboard_def[] = {
	{.kind = UI_COLUMN, .children = 6, .pad_x = 12, .state = (uint32_t)offsetof(ea_dashboard_view, box[0])},

	/* The icon shares the header with the title, reminder, score and cards. */
	{.kind = UI_ROW,
     .children = 2,
     .height = 104,
     .gap = 12,
     .align = UI_ALIGN_STRETCH,
     .state = (uint32_t)offsetof(ea_dashboard_view, box[1])},
	{.kind = UI_PICTURE,
     .id = EA_ID_APP_ICON,
     .width = EA_APP_ICON_SIZE,
     .height = EA_APP_ICON_SIZE,
     .state = (uint32_t)offsetof(ea_dashboard_view, app_icon),
     .flags = UI_DECORATIVE},
	{.kind = UI_COLUMN,
     .children = 3,
     .grow = 1,
     .pad_y = 4,
     .align = UI_ALIGN_STRETCH,
     .state = (uint32_t)offsetof(ea_dashboard_view, box[20])},
	{.kind = UI_ROW,
     .children = 3,
     .grow = 1,
     .gap = EA_HEADER_GAP,
     .state = (uint32_t)offsetof(ea_dashboard_view, box[21])},
	{.kind = UI_LABEL,
     .id = EA_ID_APP_NAME,
     .width = EA_TITLE_WIDTH,
     .state = (uint32_t)offsetof(ea_dashboard_view, label[0]),
     .text = DD_STR("ergo-active"),
     .style = UI_TEXT_HEADING},
	{.kind = UI_LABEL,
     .id = EA_ID_NOTICE,
     .width = 1,
     .grow = 1,
     .align = UI_JUSTIFY_CENTRE,
     .state = (uint32_t)offsetof(ea_dashboard_view, label[1]),
     .buffer = (uint32_t)offsetof(ea_dashboard_view, notice_text),
     .capacity = EA_NOTICE_BYTES,
     .flags = UI_WRAP},
	{.kind = UI_LABEL,
     .id = EA_ID_SCORE,
     .width = EA_SCORE_WIDTH,
     .state = (uint32_t)offsetof(ea_dashboard_view, label[2]),
     .buffer = (uint32_t)offsetof(ea_dashboard_view, score_text),
     .capacity = EA_CARD_TEXT_BYTES,
     .style = UI_TEXT_STRONG},
	{.kind = UI_SPACER, .height = 4, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[0])},

	/* The cards. */
	{.kind = UI_ROW,
     .children = EA_CARDS,
     .height = 64,
     .gap = 6,
     .align = UI_ALIGN_STRETCH,
     .state = (uint32_t)offsetof(ea_dashboard_view, box[2])},
	{.kind = UI_COLUMN,
     .children = 4,
     .width = 1,
     .grow = 1,
     .pad_x = 8,
     .state = (uint32_t)offsetof(ea_dashboard_view, box[3]),
     .flags = UI_PANEL},
	{.kind = UI_SPACER, .height = 4, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[1])},
	{.kind = UI_LABEL,
     .height = 20,
     .align = UI_JUSTIFY_CENTRE,
     .state = (uint32_t)offsetof(ea_dashboard_view, label[3]),
     .text = DD_STR("ACTIVE TODAY"),
     .style = UI_TEXT_SMALL},
	{.kind = UI_LABEL,
     .id = EA_ID_CARD_VALUE,
     .grow = 1,
     .align = UI_JUSTIFY_CENTRE,
     .state = (uint32_t)offsetof(ea_dashboard_view, label[4]),
     .buffer = (uint32_t)offsetof(ea_dashboard_view, card_text[0]),
     .capacity = EA_CARD_TEXT_BYTES,
     .style = UI_TEXT_HEADING},
	{.kind = UI_SPACER, .height = 6, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[2])},
	{.kind = UI_COLUMN,
     .children = 4,
     .width = 1,
     .grow = 1,
     .pad_x = 8,
     .state = (uint32_t)offsetof(ea_dashboard_view, box[4]),
     .flags = UI_PANEL},
	{.kind = UI_SPACER, .height = 4, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[3])},
	{.kind = UI_LABEL,
     .height = 20,
     .align = UI_JUSTIFY_CENTRE,
     .state = (uint32_t)offsetof(ea_dashboard_view, label[5]),
     .text = DD_STR("NEXT BREAK"),
     .style = UI_TEXT_SMALL},
	{.kind = UI_LABEL,
     .id = EA_ID_CARD_VALUE + 1,
     .grow = 1,
     .align = UI_JUSTIFY_CENTRE,
     .state = (uint32_t)offsetof(ea_dashboard_view, label[6]),
     .buffer = (uint32_t)offsetof(ea_dashboard_view, card_text[1]),
     .capacity = EA_CARD_TEXT_BYTES,
     .style = UI_TEXT_HEADING},
	{.kind = UI_SPACER, .height = 6, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[4])},
	{.kind = UI_COLUMN,
     .children = 4,
     .width = 1,
     .grow = 1,
     .pad_x = 8,
     .state = (uint32_t)offsetof(ea_dashboard_view, box[5]),
     .flags = UI_PANEL},
	{.kind = UI_SPACER, .height = 4, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[5])},
	{.kind = UI_LABEL,
     .height = 20,
     .align = UI_JUSTIFY_CENTRE,
     .state = (uint32_t)offsetof(ea_dashboard_view, label[7]),
     .text = DD_STR("BREAKS"),
     .style = UI_TEXT_SMALL},
	{.kind = UI_LABEL,
     .id = EA_ID_CARD_VALUE + 2,
     .grow = 1,
     .align = UI_JUSTIFY_CENTRE,
     .state = (uint32_t)offsetof(ea_dashboard_view, label[8]),
     .buffer = (uint32_t)offsetof(ea_dashboard_view, card_text[2]),
     .capacity = EA_CARD_TEXT_BYTES,
     .style = UI_TEXT_HEADING},
	{.kind = UI_SPACER, .height = 6, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[6])},
	{.kind = UI_COLUMN,
     .children = 4,
     .width = 1,
     .grow = 1,
     .pad_x = 8,
     .state = (uint32_t)offsetof(ea_dashboard_view, box[6]),
     .flags = UI_PANEL},
	{.kind = UI_SPACER, .height = 4, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[7])},
	{.kind = UI_LABEL,
     .height = 20,
     .align = UI_JUSTIFY_CENTRE,
     .state = (uint32_t)offsetof(ea_dashboard_view, label[9]),
     .text = DD_STR("MAX STRETCH"),
     .style = UI_TEXT_SMALL},
	{.kind = UI_LABEL,
     .id = EA_ID_CARD_VALUE + 3,
     .grow = 1,
     .align = UI_JUSTIFY_CENTRE,
     .state = (uint32_t)offsetof(ea_dashboard_view, label[10]),
     .buffer = (uint32_t)offsetof(ea_dashboard_view, card_text[3]),
     .capacity = EA_CARD_TEXT_BYTES,
     .style = UI_TEXT_HEADING},
	{.kind = UI_SPACER, .height = 6, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[8])},
	{.kind = UI_SPACER, .height = 8, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[9])},

	/* The content: today's pie and its legend, then the last four hours. */
	{.kind = UI_ROW, .children = 2, .grow = 1, .state = (uint32_t)offsetof(ea_dashboard_view, box[7])},
	{.kind = UI_COLUMN,
     .children = 3 + EA_PIE_SEGMENTS,
     .width = 1,
     .min_width = 180,
     .grow = 28,
     .pad = 8,
     .align = UI_ALIGN_STRETCH,
     .state = (uint32_t)offsetof(ea_dashboard_view, box[8]),
     .flags = UI_PANEL},
	{.kind = UI_LABEL,
     .height = 18,
     .state = (uint32_t)offsetof(ea_dashboard_view, label[11]),
     .text = DD_STR("Today"),
     .style = UI_TEXT_SMALL},
	{.kind = UI_CANVAS,
     .id = EA_ID_RING,
     .grow = 1,
     .state = (uint32_t)offsetof(ea_dashboard_view, ring),
     .text = DD_STR("Today's activity")},
	{.kind = UI_SPACER, .height = 6, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[10])},
	{.kind = UI_ROW, .children = 3, .height = 18, .state = (uint32_t)offsetof(ea_dashboard_view, box[9])},
	{.kind = UI_CANVAS,
     .id = EA_ID_PIE_SWATCH,
     .width = 8,
     .height = 8,
     .state = (uint32_t)offsetof(ea_dashboard_view, swatch[0]),
     .flags = UI_DECORATIVE},
	{.kind = UI_SPACER, .width = 6, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[11])},
	{.kind = UI_LABEL,
     .id = EA_ID_PIE_LABEL,
     .grow = 1,
     .state = (uint32_t)offsetof(ea_dashboard_view, label[12]),
     .buffer = (uint32_t)offsetof(ea_dashboard_view, legend_text[0]),
     .capacity = EA_LEGEND_TEXT_BYTES,
     .style = UI_TEXT_SMALL},
	{.kind = UI_ROW, .children = 3, .height = 18, .state = (uint32_t)offsetof(ea_dashboard_view, box[10])},
	{.kind = UI_CANVAS,
     .id = EA_ID_PIE_SWATCH + 1,
     .width = 8,
     .height = 8,
     .state = (uint32_t)offsetof(ea_dashboard_view, swatch[1]),
     .flags = UI_DECORATIVE},
	{.kind = UI_SPACER, .width = 6, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[12])},
	{.kind = UI_LABEL,
     .id = EA_ID_PIE_LABEL + 1,
     .grow = 1,
     .state = (uint32_t)offsetof(ea_dashboard_view, label[13]),
     .buffer = (uint32_t)offsetof(ea_dashboard_view, legend_text[1]),
     .capacity = EA_LEGEND_TEXT_BYTES,
     .style = UI_TEXT_SMALL},
	{.kind = UI_ROW, .children = 3, .height = 18, .state = (uint32_t)offsetof(ea_dashboard_view, box[11])},
	{.kind = UI_CANVAS,
     .id = EA_ID_PIE_SWATCH + 2,
     .width = 8,
     .height = 8,
     .state = (uint32_t)offsetof(ea_dashboard_view, swatch[2]),
     .flags = UI_DECORATIVE},
	{.kind = UI_SPACER, .width = 6, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[13])},
	{.kind = UI_LABEL,
     .id = EA_ID_PIE_LABEL + 2,
     .grow = 1,
     .state = (uint32_t)offsetof(ea_dashboard_view, label[14]),
     .buffer = (uint32_t)offsetof(ea_dashboard_view, legend_text[2]),
     .capacity = EA_LEGEND_TEXT_BYTES,
     .style = UI_TEXT_SMALL},
	{.kind = UI_ROW, .children = 3, .height = 18, .state = (uint32_t)offsetof(ea_dashboard_view, box[12])},
	{.kind = UI_CANVAS,
     .id = EA_ID_PIE_SWATCH + 3,
     .width = 8,
     .height = 8,
     .state = (uint32_t)offsetof(ea_dashboard_view, swatch[3]),
     .flags = UI_DECORATIVE},
	{.kind = UI_SPACER, .width = 6, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[14])},
	{.kind = UI_LABEL,
     .id = EA_ID_PIE_LABEL + 3,
     .grow = 1,
     .state = (uint32_t)offsetof(ea_dashboard_view, label[15]),
     .buffer = (uint32_t)offsetof(ea_dashboard_view, legend_text[3]),
     .capacity = EA_LEGEND_TEXT_BYTES,
     .style = UI_TEXT_SMALL},
	{.kind = UI_ROW, .children = 3, .height = 18, .state = (uint32_t)offsetof(ea_dashboard_view, box[13])},
	{.kind = UI_CANVAS,
     .id = EA_ID_PIE_SWATCH + 4,
     .width = 8,
     .height = 8,
     .state = (uint32_t)offsetof(ea_dashboard_view, swatch[4]),
     .flags = UI_DECORATIVE},
	{.kind = UI_SPACER, .width = 6, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[15])},
	{.kind = UI_LABEL,
     .id = EA_ID_PIE_LABEL + 4,
     .grow = 1,
     .state = (uint32_t)offsetof(ea_dashboard_view, label[16]),
     .buffer = (uint32_t)offsetof(ea_dashboard_view, legend_text[4]),
     .capacity = EA_LEGEND_TEXT_BYTES,
     .style = UI_TEXT_SMALL},

	/* The graph's panel, a gap's width from the pie's. */
	{.kind = UI_ROW,
     .children = 2,
     .width = 1,
     .grow = 72,
     .align = UI_ALIGN_STRETCH,
     .state = (uint32_t)offsetof(ea_dashboard_view, box[14])},
	{.kind = UI_SPACER, .width = 8, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[16])},
	{.kind = UI_COLUMN,
     .children = 4,
     .grow = 1,
     .pad = 8,
     .align = UI_ALIGN_STRETCH,
     .state = (uint32_t)offsetof(ea_dashboard_view, box[15]),
     .flags = UI_PANEL},
	{.kind = UI_ROW, .children = 3, .height = 18, .state = (uint32_t)offsetof(ea_dashboard_view, box[16])},
	{.kind = UI_LABEL,
     .state = (uint32_t)offsetof(ea_dashboard_view, label[17]),
     .text = DD_STR("Last 4 hours"),
     .style = UI_TEXT_SMALL},
	{.kind = UI_SPACER, .grow = 1, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[17])},
	{.kind = UI_ROW, .children = 11, .align = UI_ALIGN_CENTRE, .state = (uint32_t)offsetof(ea_dashboard_view, box[17])},
	{.kind = UI_CANVAS,
     .id = EA_ID_GRAPH_SWATCH,
     .width = 8,
     .height = 8,
     .state = (uint32_t)offsetof(ea_dashboard_view, swatch[5]),
     .flags = UI_DECORATIVE},
	{.kind = UI_SPACER, .width = 4, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[18])},
	{.kind = UI_LABEL,
     .state = (uint32_t)offsetof(ea_dashboard_view, label[18]),
     .text = DD_STR("Keyboard"),
     .style = UI_TEXT_SMALL},
	{.kind = UI_SPACER, .width = 12, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[19])},
	{.kind = UI_CANVAS,
     .id = EA_ID_GRAPH_SWATCH + 1,
     .width = 8,
     .height = 8,
     .state = (uint32_t)offsetof(ea_dashboard_view, swatch[6]),
     .flags = UI_DECORATIVE},
	{.kind = UI_SPACER, .width = 4, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[20])},
	{.kind = UI_LABEL,
     .state = (uint32_t)offsetof(ea_dashboard_view, label[19]),
     .text = DD_STR("Mouse"),
     .style = UI_TEXT_SMALL},
	{.kind = UI_SPACER, .width = 12, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[21])},
	{.kind = UI_CANVAS,
     .id = EA_ID_GRAPH_SWATCH + 2,
     .width = 8,
     .height = 8,
     .state = (uint32_t)offsetof(ea_dashboard_view, swatch[7]),
     .flags = UI_DECORATIVE},
	{.kind = UI_SPACER, .width = 4, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[22])},
	{.kind = UI_LABEL,
     .state = (uint32_t)offsetof(ea_dashboard_view, label[20]),
     .text = DD_STR("Break"),
     .style = UI_TEXT_SMALL},
	{.kind = UI_SPACER, .height = 4, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[23])},
	{.kind = UI_CANVAS,
     .id = EA_ID_GRAPH,
     .grow = 1,
     .state = (uint32_t)offsetof(ea_dashboard_view, graph),
     .text = DD_STR("Activity over the last four hours")},
	/* The axis's labels: 3h, 2h, 1h and 30m, each centred on its tick, at 0.741, 0.494, 0.247 and 0.123 of the plot's
       width from its right. */
	{.kind = UI_ROW, .children = 8, .height = 13, .state = (uint32_t)offsetof(ea_dashboard_view, box[18])},
	{.kind = UI_SPACER, .width = 1, .grow = 48, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[24])},
	{.kind = UI_LABEL,
     .width = 1,
     .grow = 30,
     .align = UI_JUSTIFY_CENTRE,
     .state = (uint32_t)offsetof(ea_dashboard_view, label[21]),
     .text = DD_STR("3h"),
     .style = UI_TEXT_SMALL},
	{.kind = UI_SPACER, .width = 1, .grow = 30, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[25])},
	{.kind = UI_LABEL,
     .width = 1,
     .grow = 30,
     .align = UI_JUSTIFY_CENTRE,
     .state = (uint32_t)offsetof(ea_dashboard_view, label[22]),
     .text = DD_STR("2h"),
     .style = UI_TEXT_SMALL},
	{.kind = UI_SPACER, .width = 1, .grow = 30, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[26])},
	{.kind = UI_LABEL,
     .width = 1,
     .grow = 30,
     .align = UI_JUSTIFY_CENTRE,
     .state = (uint32_t)offsetof(ea_dashboard_view, label[23]),
     .text = DD_STR("1h"),
     .style = UI_TEXT_SMALL},
	{.kind = UI_LABEL,
     .width = 1,
     .grow = 30,
     .align = UI_JUSTIFY_CENTRE,
     .state = (uint32_t)offsetof(ea_dashboard_view, label[24]),
     .text = DD_STR("30m"),
     .style = UI_TEXT_SMALL},
	{.kind = UI_SPACER, .width = 1, .grow = 15, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[27])},
	{.kind = UI_SPACER, .height = 4, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[28])},

	/* The bar: the break interval, micro-pauses, and window actions. */
	{.kind = UI_ROW, .children = 10, .height = 36, .state = (uint32_t)offsetof(ea_dashboard_view, box[19])},
	{.kind = UI_LABEL,
     .width = 130,
     .state = (uint32_t)offsetof(ea_dashboard_view, label[25]),
     .text = DD_STR("Break interval (min):"),
     .style = UI_TEXT_MUTED},
	{.kind = UI_SLIDER,
     .id = EA_ID_SLIDER,
     .grow = 1,
     .height = 28,
     .state = (uint32_t)offsetof(ea_dashboard_view, slider),
     .text = DD_STR("Break interval (minutes)"),
     .min = EA_MIN_DELAY,
     .max = EA_MAX_DELAY,
     .step = 1},
	{.kind = UI_SPACER, .width = 4, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[29])},
	{.kind = UI_EDIT,
     .id = EA_ID_EDIT,
     .width = 48,
     .height = 24,
     .state = (uint32_t)offsetof(ea_dashboard_view, edit),
     .buffer = (uint32_t)offsetof(ea_dashboard_view, edit_text),
     .capacity = EA_DELAY_TEXT_BYTES,
     .text = DD_STR("Break interval")},
	{.kind = UI_SPACER, .width = 12, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[30])},
	{.kind = UI_LABEL,
     .id = EA_ID_MICRO,
     .width = EA_MICRO_WIDTH,
     .state = (uint32_t)offsetof(ea_dashboard_view, label[26]),
     .buffer = (uint32_t)offsetof(ea_dashboard_view, micro_text),
     .capacity = EA_CARD_TEXT_BYTES,
     .style = UI_TEXT_MUTED},
	{.kind = UI_SPACER, .width = 8, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[31])},
	{.kind = UI_BUTTON,
     .id = EA_ID_HIDE,
     .width = 96,
     .height = 28,
     .state = (uint32_t)offsetof(ea_dashboard_view, hide),
     .command = EA_CMD_HIDE},
	{.kind = UI_SPACER, .width = 8, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[32])},
	{.kind = UI_BUTTON,
     .id = EA_ID_EXIT,
     .width = 56,
     .height = 28,
     .state = (uint32_t)offsetof(ea_dashboard_view, exit),
     .command = EA_CMD_EXIT},
	{.kind = UI_SPACER, .height = 8, .state = (uint32_t)offsetof(ea_dashboard_view, spacer[33])},
};

static const ui_slot window_slots[] = {
	{.slot = EA_SLOT_DASHBOARD, .dock = UI_FILL},
};

/* ---- The close question -------------------------------------------------------------------------------------------- */

static const ui_def question_def[] = {
	{.kind = UI_COLUMN, .children = 2, .pad = 16, .gap = 16, .state = (uint32_t)offsetof(ea_question_view, root)},
	{.kind = UI_ROW,
     .children = 2,
     .gap = 12,
     .align = UI_ALIGN_START,
     .state = (uint32_t)offsetof(ea_question_view, body)},
	{.kind = UI_ICON,
     .id = EA_ID_QUESTION_ICON,
     .state = (uint32_t)offsetof(ea_question_view, icon),
     .icon = 0xE897,
     .flags = UI_DECORATIVE},
	{.kind = UI_LABEL,
     .id = EA_ID_QUESTION_TEXT,
     .grow = 1,
     .state = (uint32_t)offsetof(ea_question_view, text),
     .text = {(const uint8_t*)close_question, sizeof close_question - 1},
     .flags = UI_WRAP},
	{.kind = UI_ROW,
     .children = 4,
     .gap = 8,
     .align = UI_ALIGN_CENTRE,
     .state = (uint32_t)offsetof(ea_question_view, row)},
	{.kind = UI_SPACER, .grow = 1, .state = (uint32_t)offsetof(ea_question_view, spacer)},
	{.kind = UI_BUTTON,
     .id = EA_ID_QUESTION_HIDE,
     .state = (uint32_t)offsetof(ea_question_view, hide),
     .text = DD_STR("&Hide to tray"),
     .flags = UI_PRIMARY},
	{.kind = UI_BUTTON,
     .id = EA_ID_QUESTION_EXIT,
     .state = (uint32_t)offsetof(ea_question_view, exit),
     .text = DD_STR("&Exit")},
	{.kind = UI_BUTTON,
     .id = EA_ID_QUESTION_CANCEL,
     .state = (uint32_t)offsetof(ea_question_view, cancel),
     .text = DD_STR("Cancel"),
     .flags = UI_CANCEL},
};

static uint32_t question_heard(void* ctx, ui_view* view, const ui_event* e, ui_reply* reply)
{
	ea_app* a = ctx;
	(void)reply;
	switch (e->type)
	{
	case UI_EV_PRESS:
		if (e->id == EA_ID_QUESTION_HIDE)
		{
			ui_view_close(view);
			ea_hide_window();
			return UI_DONE;
		}
		if (e->id == EA_ID_QUESTION_EXIT)
		{
			ui_view_close(view);
			ea_request_exit();
			return UI_DONE;
		}
		if (e->id == EA_ID_QUESTION_CANCEL)
		{
			ui_view_close(view);
			return UI_DONE;
		}
		return UI_DEFAULT;
	case UI_EV_CLOSED: a->asking_close = false; return UI_DONE;
	default: return UI_DEFAULT;
	}
}

static ui_theme resolved_theme(const ui_window* w)
{
	const ui_app_def* tables = w != NULL ? ui_window_tables(w) : NULL;
	const ui_theme* base = tables != NULL && tables->theme != NULL ? tables->theme : &ea_theme;
	ui_theme resolved;
	ui_theme_resolve(base, &resolved);
	return resolved;
}

void ea_ask_close(void)
{
	ea_app* a = ea_app_state();
	ea_question_view* v = &a->question_view;
	ui_window* w = a->window_open ? pf_window_ui(EA_WINDOW) : NULL;
	ui_dialog_desc desc;
	ui_theme theme;
	if (w == NULL || a->asking_close)
	{
		return;
	}
	theme = resolved_theme(w);
	memset(v, 0, sizeof *v);
	v->view.def = question_def;
	v->view.count = (uint32_t)(sizeof question_def / sizeof question_def[0]);
	v->view.size = (uint32_t)sizeof *v;
	v->view.name = dd_string_cstr("close_question");
	v->icon.color = theme.info;
	memset(&desc, 0, sizeof desc);
	desc.title = dd_string_cstr("ergo-active");
	desc.size.width = (float)EA_QUESTION_WIDTH;
	desc.flags = UI_DIALOG_MODAL;
	a->asking_close = ui_dialog_show(w, &v->view, question_heard, a, &desc) == DD_OK;
}

/* ---- What it shows ------------------------------------------------------------------------------------------------- */

void ea_pie_figures(const ea_dashboard* d, float* segments, int32_t* percents)
{
	const ea_daily_record* today = ea_daily_today(&d->daily);
	const int32_t off = EA_WINDOW_TICKS - today->keyboard_ticks - today->mouse_ticks - today->idle_ticks -
	                    today->locked_ticks;
	float total = 0.0f;
	segments[0] = (float)today->keyboard_ticks;
	segments[1] = (float)today->mouse_ticks;
	segments[2] = (float)today->idle_ticks;
	segments[3] = (float)today->locked_ticks;
	segments[4] = off > 0 ? (float)off : 0.0f;
	for (int32_t i = 0; i < EA_PIE_SEGMENTS; ++i)
	{
		total += segments[i];
		percents[i] = 0;
	}
	if (total > 0.0f)
	{
		for (int32_t i = 0; i < EA_PIE_SEGMENTS; ++i)
		{
			percents[i] = (int32_t)(segments[i] / total * 100.0f + 0.5f);
		}
	}
}

void ea_views_init(ea_dashboard_view* v)
{
	ea_app* a = ea_app_state();
	memset(v, 0, sizeof *v);
	v->view.def = dashboard_def;
	v->view.count = (uint32_t)(sizeof dashboard_def / sizeof dashboard_def[0]);
	v->view.size = (uint32_t)sizeof *v;
	v->view.name = dd_string_cstr("dashboard");
	v->ring.wants = UI_CANVAS_SNAPSHOT;
	v->graph.wants = UI_CANVAS_SNAPSHOT;
	a->edit_shown = false;
}

/* Writes what the dashboard shows into the view's block and asks ui to draw what changed. The edit is handed the
   delay's text only when the application set it - a slider's move, a clamp, the agent - so what the user types stays
   as typed. */
void ea_views_sync(void)
{
	ea_app* a = ea_app_state();
	ea_dashboard_view* v = &a->dashboard_view;
	const ea_dashboard* d = &a->dashboard;
	const ea_daily_record* today = ea_daily_today(&d->daily);
	const int32_t delay = d->delay.value;
	const int32_t until = ea_usage_minutes_until_warning(&d->usage, delay);
	ui_theme theme;
	float segments[EA_PIE_SEGMENTS];
	int32_t percents[EA_PIE_SEGMENTS];
	if (v->view.def == NULL)
	{
		return;
	}
	theme = resolved_theme(v->view.window);
	v->label[0].color = theme.accent;
	v->label[1].color = theme.warning;
	v->label[2].color = today->score < 50 ? theme.error : today->score < 75 ? theme.warning : theme.success;
	v->label[6].color = !d->activity_known ? 0 : until <= 5 ? theme.error : until <= 10 ? theme.warning : theme.success;
	v->label[8].color = theme.success;
	v->label[10].color = today->longest_stretch > delay           ? theme.error
	                     : today->longest_stretch > delay * 3 / 4 ? theme.warning
	                                                              : 0;
	(void)snprintf(v->notice_text, sizeof v->notice_text, "%s",
	               d->activity_known ? d->notice : "This desktop does not report keyboard and mouse activity");
	(void)snprintf(v->score_text, sizeof v->score_text, "Score: %" PRId32, today->score);
	(void)snprintf(v->card_text[0], sizeof v->card_text[0], "%" PRId32 "h %" PRId32 "m", today->active_minutes / 60,
	               today->active_minutes % 60);
	if (d->activity_known)
	{
		(void)snprintf(v->card_text[1], sizeof v->card_text[1], "%" PRId32 "m", until);
	}
	else
	{
		(void)snprintf(v->card_text[1], sizeof v->card_text[1], "Unavailable");
	}
	(void)snprintf(v->card_text[2], sizeof v->card_text[2], "%" PRId32, today->break_count);
	(void)snprintf(v->card_text[3], sizeof v->card_text[3], "%" PRId32 "m", today->longest_stretch);

	ea_pie_figures(d, segments, percents);
	for (int32_t i = 0; i < EA_PIE_SEGMENTS; ++i)
	{
		(void)snprintf(v->legend_text[i], sizeof v->legend_text[i], "%s %" PRId32 "%%", pie_labels[i], percents[i]);
	}
	(void)snprintf(v->pie_name, sizeof v->pie_name,
	               "Today's activity: Keyboard %" PRId32 "%%, Mouse %" PRId32 "%%, Idle %" PRId32 "%%, Locked %" PRId32
	               "%%, Off %" PRId32 "%%",
	               percents[0], percents[1], percents[2], percents[3], percents[4]);
	(void)snprintf(v->micro_text, sizeof v->micro_text, "%" PRId32 " micro-pause%s", today->micro_pauses,
	               today->micro_pauses == 1 ? "" : "s");

	v->slider.value = (double)delay;
	if (!a->edit_shown || d->delay.version != a->edit_version)
	{
		(void)ui_set_text(&v->view, EA_ID_EDIT, dd_string_make((const uint8_t*)d->delay.text, d->delay.text_len));
		a->edit_version = d->delay.version;
		a->edit_shown = true;
	}
	ui_update(&v->view, 0);
}

dd_status ea_dashboard_open_view(ui_window* w)
{
	ea_app* a = ea_app_state();
	if (w == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	ui_window_set_slots(w, (ui_slot_list){window_slots, sizeof window_slots / sizeof window_slots[0]});
	return ui_window_set_view(w, EA_SLOT_DASHBOARD, &a->dashboard_view.view, ea_dashboard_heard, a);
}

/* ---- Painting ------------------------------------------------------------------------------------------------------ */

static draw_color colour_of(const ea_rgb c)
{
	return draw_color_rgba8(c.r, c.g, c.b, 255);
}

static int32_t scaled(const float scale, const int32_t dips)
{
	return (int32_t)((float)dips * scale + 0.5f);
}

/* Puts a picture chart.c drew in the platform's texture table, in place of the one before it. */
static void publish(ea_picture* picture, const ld_size size, const uint64_t version, const dd_image_view* image)
{
	draw_textures* textures = pf_textures();
	draw_texture_ref ref;
	memset(&ref, 0, sizeof ref);
	if (textures == NULL || draw_textures_put(textures, *image, &ref) != DD_OK)
	{
		return;
	}
	if (picture->texture.generation != 0)
	{
		draw_textures_remove(textures, picture->texture);
	}
	picture->texture = ref;
	picture->size = size;
	picture->version = version;
}

static void draw_picture(draw_recorder* rec, const ea_picture* picture, const ld_rect dst)
{
	const ld_rect whole = {0, 0, 0, 0};
	if (picture->texture.generation != 0)
	{
		draw_list_image(rec, picture->texture, dst, whole, 0, 1.0f, DRAW_SAMPLER_POINT);
	}
}

/* The ring is the largest square the canvas holds, centred across it and resting on the legend, as HEAD sized it:
   the panel's width, or its height less the legend's. */
static void paint_ring(ea_app* a, const ui_paint_event* paint)
{
	const ld_rect r = paint->pixels;
	const int32_t width = r.right - r.left;
	const int32_t height = r.bottom - r.top;
	const int32_t size = width < height ? width : height;
	const ea_rgb colors[EA_PIE_SEGMENTS] = {
		ea_colors[EA_COLOR_ACCENT], ea_colors[EA_COLOR_MOUSE],   ea_colors[EA_COLOR_GREEN],
		ea_colors[EA_COLOR_YELLOW], ea_colors[EA_COLOR_PIE_OFF],
	};
	float segments[EA_PIE_SEGMENTS];
	int32_t percents[EA_PIE_SEGMENTS];
	ld_rect square;
	if (size <= scaled(paint->scale, EA_MIN_PIE_SIZE))
	{
		return;
	}
	square.left = r.left + (width - size) / 2;
	square.top = r.bottom - size;
	square.right = square.left + size;
	square.bottom = r.bottom;
	if (a->pie.texture.generation == 0 || a->pie.size.width != size || a->pie.version != a->data_version)
	{
		dd_image_view image;
		ea_pie_figures(&a->dashboard, segments, percents);
		if (ea_chart_pie(segments, colors, EA_PIE_SEGMENTS, size, paint->rec->arena, &image))
		{
			const ld_size made = {size, size};
			publish(&a->pie, made, a->data_version, &image);
		}
	}
	draw_picture(paint->rec, &a->pie, square);
}

/* The graph over its axis, with a tick under each mark the labels below name. */
static void paint_graph(ea_app* a, const ui_paint_event* paint)
{
	const ld_rect r = paint->pixels;
	const ld_rect plot = {r.left, r.top, r.right, r.bottom - scaled(paint->scale, EA_AXIS)};
	const int32_t width = plot.right - plot.left;
	const int32_t height = plot.bottom - plot.top;
	const draw_color axis = colour_of(ea_color_blend(ea_colors[EA_COLOR_TEXT], ea_colors[EA_COLOR_SURFACE], 0.5f));
	const int32_t tick_width = scaled(paint->scale, 1) > 0 ? scaled(paint->scale, 1) : 1;
	if (width <= 0 || height <= 0)
	{
		return;
	}
	if (a->graph.texture.generation == 0 || a->graph.size.width != width || a->graph.size.height != height ||
	    a->graph.version != a->data_version)
	{
		dd_image_view image;
		if (ea_chart_graph(a->dashboard.usage.uses, a->dashboard.usage.break_markers, width, height, paint->rec->arena,
		                   &image))
		{
			const ld_size made = {width, height};
			publish(&a->graph, made, a->data_version, &image);
		}
	}
	draw_picture(paint->rec, &a->graph, plot);
	for (int32_t i = 0; i < EA_AXIS_MARKS; ++i)
	{
		const int32_t x = plot.right -
		                  (int32_t)((int64_t)axis_marks[i] * EA_TICKS_PER_MINUTE * width / (int64_t)EA_WINDOW_TICKS);
		const ld_rect tick = {x, plot.bottom, x + tick_width, plot.bottom + scaled(paint->scale, EA_TICK_HEIGHT)};
		draw_list_fill_rect(paint->rec, tick, axis);
	}
}

/* A legend's swatch: its segment's colour; Off's is hollow, since nothing is drawn for that segment. */
static void paint_swatch(const uint32_t id, const ui_paint_event* paint)
{
	static const int32_t colors[EA_PIE_SEGMENTS + EA_GRAPH_LEGEND] = {
		EA_COLOR_ACCENT,   EA_COLOR_MOUSE,  EA_COLOR_GREEN, EA_COLOR_YELLOW,
		EA_COLOR_DIM_TEXT, EA_COLOR_ACCENT, EA_COLOR_MOUSE, EA_COLOR_BREAK_BAND,
	};
	uint32_t index;
	if (id >= EA_ID_PIE_SWATCH && id < EA_ID_PIE_SWATCH + EA_PIE_SEGMENTS)
	{
		index = id - EA_ID_PIE_SWATCH;
	}
	else if (id >= EA_ID_GRAPH_SWATCH && id < EA_ID_GRAPH_SWATCH + EA_GRAPH_LEGEND)
	{
		index = EA_PIE_SEGMENTS + (id - EA_ID_GRAPH_SWATCH);
	}
	else
	{
		return;
	}
	if (index == EA_PIE_SEGMENTS - 1)
	{
		draw_list_stroke_rect(paint->rec, paint->pixels, 1, colour_of(ea_colors[colors[index]]));
		return;
	}
	draw_list_fill_rect(paint->rec, paint->pixels, colour_of(ea_colors[colors[index]]));
}

/* What the ring and the graph show, for the agent and a screen reader: one node each. */
static uint32_t snapshot(ea_app* a, const uint32_t id, ui_reply* reply)
{
	ea_dashboard_view* v = &a->dashboard_view;
	const ui_canvas_state* canvas = id == EA_ID_RING ? &v->ring : &v->graph;
	ui_access_node node;
	memset(&node, 0, sizeof node);
	node.key = 1;
	node.name = id == EA_ID_RING ? dd_string_cstr(v->pie_name)
	                             : dd_string_cstr("Keyboard and mouse activity over the last four hours");
	node.bounds.width = canvas->control.bounds.width;
	node.bounds.height = canvas->control.bounds.height;
	node.role = UI_ROLE_CHART;
	node.parent = UINT32_MAX;
	(void)ui_reply_node(reply, &node);
	return UI_ANSWERED;
}

/* ---- What it hears ------------------------------------------------------------------------------------------------- */

static uint32_t command(const uint32_t id)
{
	switch (id)
	{
	case EA_CMD_HIDE: ea_hide_window(); return UI_DONE;
	case EA_CMD_EXIT: ea_request_exit(); return UI_DONE;
	case EA_CMD_RESTORE: ea_show_window(); return UI_DONE;
	default: return UI_DEFAULT;
	}
}

uint32_t ea_dashboard_heard(void* ctx, ui_view* view, const ui_event* e, ui_reply* reply)
{
	ea_app* a = ctx;
	switch (e->type)
	{
	case UI_EV_OPENED: (void)ui_view_timer(view, EA_TIMER_PERIOD, EA_PERIOD_MS); return UI_DONE;
	case UI_EV_RESIZED:
	{
		const ea_dashboard_view* v = &a->dashboard_view;
		const float header = v->box[21].control.bounds.width;
		const float controls = v->slider.control.bounds.width + v->label[26].control.bounds.width;
		/* Reserve the reminder and slider first. The tray action, when installed, already took its share. */
		ui_show(view, EA_ID_SCORE, header >= EA_NOTICE_WIDTH + EA_HEADER_GAP + EA_SCORE_WIDTH);
		ui_show(view, EA_ID_APP_NAME, header >= EA_NOTICE_WIDTH + 2 * EA_HEADER_GAP + EA_SCORE_WIDTH + EA_TITLE_WIDTH);
		ui_show(view, EA_ID_MICRO, controls >= EA_SLIDER_WIDTH + EA_MICRO_WIDTH);
		return UI_DONE;
	}
	case UI_EV_TIMER:
		if (e->id == EA_TIMER_PERIOD)
		{
			ea_period();
			return UI_DONE;
		}
		return UI_DEFAULT;
	case UI_EV_CHANGE:
	case UI_EV_COMMIT:
		if (e->id == EA_ID_SLIDER)
		{
			ea_dashboard_slider_moved(&a->dashboard, (int32_t)(e->in.number + 0.5));
			ea_views_sync();
			return UI_DONE;
		}
		if (e->id == EA_ID_EDIT)
		{
			(void)ea_dashboard_edit_changed(&a->dashboard, e->in.text);
			if (e->type == UI_EV_COMMIT)
			{
				ea_dashboard_edit_committed(&a->dashboard);
			}
			ea_views_sync();
			return UI_DONE;
		}
		return UI_DEFAULT;
	case UI_EV_COMMAND: return command(e->id);
	case UI_EV_POSTED:
		if (e->in.posted.token == EA_POST_SHOW)
		{
			ea_show_window();
			return UI_DONE;
		}
		if (e->in.posted.token == EA_POST_TRAY)
		{
			ea_tray_heard(e->in.posted.payload);
			return UI_DONE;
		}
		return UI_DEFAULT;
	case UI_EV_PAINT:
		if (e->id == EA_ID_RING)
		{
			paint_ring(a, &e->in.paint);
		}
		else if (e->id == EA_ID_GRAPH)
		{
			paint_graph(a, &e->in.paint);
		}
		else
		{
			paint_swatch(e->id, &e->in.paint);
		}
		return UI_DONE;
	case UI_Q_SNAPSHOT:
		if (e->id == EA_ID_RING || e->id == EA_ID_GRAPH)
		{
			return snapshot(a, e->id, reply);
		}
		return UI_DEFAULT;
	case UI_Q_CLOSE: ui_reply_bool(reply, ea_close_requested()); return UI_ANSWERED;
	case UI_EV_THEME: ea_views_sync(); return UI_DONE;
	default: return UI_DEFAULT;
	}
}
