/* chart.h - ergo-active's two pictures, drawn on the CPU as the dashboard always drew them: the activity graph of the last four
   hours and today's pie. Each renders into pixels the caller's arena holds, which the window's texture table copies. The
   colours are the dashboard's palette, shared with the build. */

#ifndef EA_CHART_H
#define EA_CHART_H

#include "dashboard.h"
#include "model.h"

#include "libdesktop/draw/surface.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct ea_rgb
{
	uint8_t r;
	uint8_t g;
	uint8_t b;
} ea_rgb;

enum ea_color
{
	EA_COLOR_BACKGROUND,
	EA_COLOR_SURFACE,
	EA_COLOR_ACCENT,
	EA_COLOR_TEXT,
	EA_COLOR_DIM_TEXT,
	EA_COLOR_GREEN,
	EA_COLOR_YELLOW,
	EA_COLOR_RED,
	EA_COLOR_MOUSE,
	EA_COLOR_BREAK_BAND,
	EA_COLOR_COUNT
};

/* The palette, indexed by enum ea_color. */
extern const ea_rgb ea_colors[EA_COLOR_COUNT];

/* a + (b - a) * t per channel, t in 0 to 1: the blend the dashboard draws its tints with. */
ea_rgb ea_color_blend(ea_rgb a, ea_rgb b, float t);

/* The activity graph of the last four hours, width by height pixels, BGRA8 and opaque, in arena. False where there is no plot. */
bool ea_chart_graph(const ea_tick* uses, const uint8_t* break_markers, int32_t width, int32_t height, dd_arena* arena,
                    dd_image_view* out);

/* Today's pie of count segments in colors, a square of size pixels with a transparent ground, BGRA8 in arena. A
   segment without a share is not drawn, and with no share at all the ring is grey. False where it is too small to draw. */
bool ea_chart_pie(const float* segments, const ea_rgb* colors, size_t count, int32_t size, dd_arena* arena,
                  dd_image_view* out);

#endif
