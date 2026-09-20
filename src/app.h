/* app.h - ergo-active's state and what its views, agent and tests share. The state is one struct, defined once in app.c
   and never allocated: the dashboard's view is a block in it, the day's records are fixed tables, and the arenas hold
   what a call makes while it runs, restored when it returns. */

#ifndef EA_APP_H
#define EA_APP_H

#include "dashboard.h"
#include "saver.h"
#include "services.h"

#include "libdesktop/draw/textures.h"
#include "libdesktop/platform.h"
#include "libdesktop/sys/instance.h"
#include "libdesktop/ui.h"
#include "libdesktop/ui/agent.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum
{
	EA_WINDOW = 1,
	EA_SLOT_DASHBOARD = 1,
	/* The tray icon's square, as the system shows it at 100%. */
	EA_TRAY_SIZE = 16,
	/* The application's window: its size and the least the user may make it. */
	EA_WINDOW_WIDTH = 880,
	EA_WINDOW_HEIGHT = 500,
	EA_MIN_WIDTH = 700,
	EA_MIN_HEIGHT = 460,
	EA_APP_ICON_SIZE = 96,
	EA_PIE_SEGMENTS = 4,
	EA_CARDS = 4,
	EA_GRAPH_LEGEND = 3,
	EA_DELAY_TEXT_BYTES = 64,
	EA_CARD_TEXT_BYTES = 32,
	EA_LEGEND_TEXT_BYTES = 48,
	EA_NAME_BYTES = 160
};

/* The commands, in the order of their table and their state bytes; and the menus. */
enum
{
	EA_CMD_HIDE = 1, /* Hide to tray button */
	EA_CMD_EXIT,     /* Exit button and tray menu */
	EA_CMD_RESTORE,  /* the tray menu's Restore */
	EA_COMMAND_COUNT = 3
};

enum
{
	EA_MENU_TRAY = 3,
	EA_MENU_COUNT = 1
};

/* What reaches the dashboard's view through pf_post, and its timer. */
enum
{
	EA_POST_SHOW = 1, /* a second launch asked for the window */
	EA_POST_TRAY,     /* the tray icon: its payload is platform's (shell.h) */
	EA_POST_SAVED,    /* the writer's outcome of a periodic save: an ea_save_block */
	EA_TIMER_PERIOD = 1
};

/* The controls the application names. */
enum
{
	EA_ID_NOTICE = 2,
	EA_ID_SCORE,
	EA_ID_CARD_VALUE,                                       /* EA_CARDS of them */
	EA_ID_RING = EA_ID_CARD_VALUE + EA_CARDS,               /* today's pie */
	EA_ID_PIE_SWATCH,                                       /* EA_PIE_SEGMENTS of them */
	EA_ID_PIE_LABEL = EA_ID_PIE_SWATCH + EA_PIE_SEGMENTS,   /* EA_PIE_SEGMENTS of them */
	EA_ID_GRAPH_SWATCH = EA_ID_PIE_LABEL + EA_PIE_SEGMENTS, /* keyboard, mouse and break */
	EA_ID_GRAPH = EA_ID_GRAPH_SWATCH + EA_GRAPH_LEGEND,
	EA_ID_SLIDER,
	EA_ID_EDIT,
	EA_ID_MICRO,
	EA_ID_QUESTION_ICON,
	EA_ID_QUESTION_TEXT,
	EA_ID_QUESTION_HIDE,
	EA_ID_QUESTION_EXIT,
	EA_ID_QUESTION_CANCEL,
	EA_ID_HIDE,
	EA_ID_EXIT,
	EA_ID_APP_ICON,
	EA_ID_APP_NAME
};

/* The rows of the dashboard's definition that have no name, counted. */
enum
{
	EA_DASHBOARD_BOXES = 22,
	EA_DASHBOARD_SPACERS = 34,
	EA_DASHBOARD_LABELS = 27,
	EA_DASHBOARD_SWATCHES = EA_PIE_SEGMENTS + EA_GRAPH_LEGEND
};

/* The dashboard's view: its header, each control's state and the buffers of the text it changes. */
typedef struct ea_dashboard_view
{
	ui_view view;
	ui_box_state box[EA_DASHBOARD_BOXES];
	ui_spacer_state spacer[EA_DASHBOARD_SPACERS];
	ui_label_state label[EA_DASHBOARD_LABELS];
	ui_canvas_state swatch[EA_DASHBOARD_SWATCHES];
	ui_picture_state app_icon;
	ui_button_state hide;
	ui_button_state exit;
	ui_canvas_state ring;
	ui_canvas_state graph;
	ui_slider_state slider;
	ui_edit_state edit;
	char notice_text[EA_NOTICE_BYTES];
	char score_text[EA_CARD_TEXT_BYTES];
	char card_text[EA_CARDS][EA_CARD_TEXT_BYTES];
	char legend_text[EA_PIE_SEGMENTS][EA_LEGEND_TEXT_BYTES];
	char micro_text[EA_CARD_TEXT_BYTES];
	char edit_text[EA_DELAY_TEXT_BYTES];
	char pie_name[EA_NAME_BYTES]; /* what the ring says to the agent and a screen reader */
} ea_dashboard_view;

/* The close question, shown over the dashboard. */
typedef struct ea_question_view
{
	ui_view view;
	ui_box_state root;
	ui_box_state body;
	ui_icon_state icon;
	ui_box_state row;
	ui_label_state text;
	ui_spacer_state spacer;
	ui_button_state hide;
	ui_button_state exit;
	ui_button_state cancel;
} ea_question_view;

/* A picture the canvases draw from the platform's texture table: its texture, the size it was rendered at, and the
   version of the data it shows. A texture of generation 0 is none. */
typedef struct ea_picture
{
	draw_texture_ref texture;
	ld_size size;
	uint64_t version;
} ea_picture;

typedef struct ea_app
{
	bool agent_session;   /* an agent session serves the run: no lock, no tray, no saves */
	bool window_open;     /* the window is open */
	bool tray_installed;  /* the tray icon is on the system's tray */
	bool asking_close;    /* the close question is open over the window */
	bool session_ending;  /* the system is ending the session */
	bool instance_locked; /* this run holds the single-instance lock */
	bool receiving;       /* this run answers a second launch */
	bool arenas_ready;
	uint32_t signal_gate;        /* whether a second launch is taken, read and written atomically: see receive_signal */
	int32_t tray_level;          /* the urgency the tray icon shows, -1 before any */
	uint64_t data_version;       /* moves whenever the activity data moves: the pictures are drawn again from it */
	uint64_t edit_version;       /* the delay's version the edit last showed */
	bool edit_shown;             /* the edit has shown the delay's text once */
	char title[EA_NOTICE_BYTES]; /* the window's title as last set */
	uint8_t tray_pixels[EA_TRAY_SIZE * EA_TRAY_SIZE * 4];
	uint8_t command_states[EA_COMMAND_COUNT];
	ea_picture graph;
	ea_picture pie;
	sys_instance_lock instance_lock;
	sys_instance_receiver receiver;
	ea_services services;
	ea_saver saver;
	ea_dashboard dashboard;
	dd_arena scratch;     /* file I/O, saves and the dashboard's own words: restored when each call returns */
	dd_arena agent_arena; /* what an agent call makes: restored when it returns */
	ea_dashboard_view dashboard_view;
	ea_question_view question_view;
} ea_app;

/* The one state, for the views, the agent and the tests. */
ea_app* ea_app_state(void);
/* The callbacks the platform runs the application with, and its tables: commands, menus and theme. */
pf_app ea_pf_app(void);
const ui_app_def* ea_tables(void);

/* The views, in views.c: their tables, the dashboard's block made ready to show, and what it shows brought up to
   date from the dashboard. */
extern const ui_command ea_commands[EA_COMMAND_COUNT];
extern const ui_menu ea_menus[EA_MENU_COUNT];
extern const ui_theme ea_theme;
void ea_views_init(ea_dashboard_view* v);
void ea_views_sync(void);
uint32_t ea_dashboard_heard(void* ctx, ui_view* view, const ui_event* e, ui_reply* reply);
/* Puts the dashboard's view in the window's one slot. */
dd_status ea_dashboard_open_view(ui_window* w);
/* The close question over the window. */
void ea_ask_close(void);
/* The pie's figures: the share of each segment, and its rounded percent. */
void ea_pie_figures(const ea_dashboard* d, float* segments, int32_t* percents);

/* The agent's description and tools, in agent.c. */
const ui_agent_app* ea_agent_app(void);

/* The window's lifecycle shared with the views and the tests, in app.c: what each timer period and each command does. */
void ea_period(void);
void ea_show_window(void);
void ea_hide_window(void);
void ea_request_exit(void);
/* The user asked for the window to close: whether it may now; where not, the question is shown. */
bool ea_close_requested(void);
void ea_apply_tray(void);
void ea_update_commands(void);
/* The tray told the view something: its payload as platform's shell.h lays it out. */
void ea_tray_heard(dd_view_u8 payload);
/* The writer posted a save's outcome to the view: its payload is the block, which the dashboard applies while current. */
void ea_saved_heard(dd_view_u8 payload);

#endif
