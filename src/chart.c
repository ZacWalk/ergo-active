#include "chart.h"

#include "model.h"

#include "libdesktop/base.h"
#include "libdesktop/draw/surface.h"

#include <math.h>
#include <string.h>

const ea_rgb ea_colors[EA_COLOR_COUNT] = {
	[EA_COLOR_BACKGROUND] = {0x1A, 0x1A, 0x2E},
	[EA_COLOR_SURFACE] = {0x24, 0x24, 0x3A},
	[EA_COLOR_ACCENT] = {0x3A, 0x9B, 0xDC},
	[EA_COLOR_TEXT] = {0xE0, 0xE0, 0xE0},
	[EA_COLOR_DIM_TEXT] = {0x80, 0x80, 0x98},
	[EA_COLOR_GREEN] = {0x4E, 0xC9, 0x6F},
	[EA_COLOR_YELLOW] = {0xE0, 0xA0, 0x20},
	[EA_COLOR_RED] = {0xE0, 0x40, 0x40},
	[EA_COLOR_MOUSE] = {0xE8, 0x8D, 0x2A},
	/* A quarter of the way from the background to green: the break band, and its legend's swatch. */
	[EA_COLOR_BREAK_BAND] = {0x27, 0x46, 0x3E},
};

static uint8_t channel_lerp(const uint8_t a, const uint8_t b, const float t)
{
	const float value = (float)a + ((float)b - (float)a) * t;
	return (uint8_t)(value < 0.0f ? 0.0f : value > 255.0f ? 255.0f : value);
}

ea_rgb ea_color_blend(const ea_rgb a, const ea_rgb b, const float t)
{
	const float clamped = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
	ea_rgb out;
	out.r = channel_lerp(a.r, b.r, clamped);
	out.g = channel_lerp(a.g, b.g, clamped);
	out.b = channel_lerp(a.b, b.b, clamped);
	return out;
}

/* A picture's pixel as memory holds it: BGRA or BGRX, blue first. */
static void put_pixel(uint8_t* row, const int32_t x, const ea_rgb color, const uint8_t alpha)
{
	uint8_t* p = row + (size_t)x * 4;
	p[0] = color.b;
	p[1] = color.g;
	p[2] = color.r;
	p[3] = alpha;
}

static dd_image_view picture_view(const uint8_t* pixels, const int32_t width, const int32_t height,
                                  const dd_pixel_format format)
{
	dd_image_view view;
	memset(&view, 0, sizeof view);
	view.pixels = pixels;
	view.stride = (ptrdiff_t)width * 4;
	view.width = width;
	view.height = height;
	view.format = format;
	view.orientation = DD_ORIENTATION_TOP_LEFT;
	return view;
}

/* The mean of the ticks each column covers, smoothed by a box filter of the given radius. */
static void smooth_columns(const float* values, float* out, const int32_t width, const int32_t radius)
{
	for (int32_t i = 0; i < width; ++i)
	{
		float sum = 0.0f;
		int32_t count = 0;
		const int32_t from = i - radius > 0 ? i - radius : 0;
		const int32_t to = i + radius < width - 1 ? i + radius : width - 1;
		for (int32_t j = from; j <= to; ++j)
		{
			sum += values[j];
			++count;
		}
		out[i] = sum / (float)count;
	}
}

bool ea_chart_graph(const ea_tick* uses, const uint8_t* break_markers, const int32_t width, const int32_t height,
                    dd_arena* arena, dd_image_view* out)
{
	if (width <= 0 || height <= 0)
	{
		return false;
	}

	/* The plot holds the four hours the window shows, however wide it is: each column is the mean of the
	   ticks it covers, the newest on the right, smoothed by two passes of a box filter. */
	const size_t columns = (size_t)width;
	float* column_mouse = dd_arena_alloc_uninit(arena, columns * sizeof(float), 1);
	float* column_keyboard = NULL;
	float* column_breaks = NULL;
	float* mouse = NULL;
	float* keyboard = NULL;
	float* breaks = NULL;
	float* scratch = NULL;
	if (column_mouse == NULL)
	{
		return false;
	}
	column_keyboard = dd_arena_alloc_uninit(arena, columns * sizeof(float), 1);
	column_breaks = dd_arena_alloc_uninit(arena, columns * sizeof(float), 1);
	mouse = dd_arena_alloc_uninit(arena, columns * sizeof(float), 1);
	keyboard = dd_arena_alloc_uninit(arena, columns * sizeof(float), 1);
	breaks = dd_arena_alloc_uninit(arena, columns * sizeof(float), 1);
	scratch = dd_arena_alloc_uninit(arena, columns * sizeof(float), 1);
	if (column_keyboard == NULL || column_breaks == NULL || mouse == NULL || keyboard == NULL || breaks == NULL ||
	    scratch == NULL)
	{
		return false;
	}

	const int32_t ticks = EA_WINDOW_TICKS;
	for (int32_t i = 0; i < width; ++i)
	{
		const int32_t first = (int32_t)((int64_t)i * ticks / width);
		int32_t last = (int32_t)((int64_t)(i + 1) * ticks / width);
		if (last < first + 1)
		{
			last = first + 1;
		}
		float sum_mouse = 0.0f;
		float sum_keyboard = 0.0f;
		float sum_break = 0.0f;
		for (int32_t tick = first; tick < last; ++tick)
		{
			sum_mouse += (float)uses[tick].mouse;
			sum_keyboard += (float)uses[tick].keyboard;
			sum_break += (float)break_markers[tick];
		}
		const float count = (float)(last - first);
		column_mouse[i] = sum_mouse / count;
		column_keyboard[i] = sum_keyboard / count;
		column_breaks[i] = sum_break / count;
	}

	int32_t smooth_radius = width / 80;
	smooth_radius = smooth_radius < 3 ? 3 : smooth_radius > 12 ? 12 : smooth_radius;
	smooth_columns(column_mouse, scratch, width, smooth_radius);
	smooth_columns(scratch, mouse, width, smooth_radius);
	smooth_columns(column_keyboard, scratch, width, smooth_radius);
	smooth_columns(scratch, keyboard, width, smooth_radius);
	smooth_columns(column_breaks, breaks, width, smooth_radius);

	float max_value = 0.001f;
	for (int32_t i = 0; i < width; ++i)
	{
		const float total = mouse[i] + keyboard[i];
		if (total > max_value)
		{
			max_value = total;
		}
	}

	const size_t bytes = (size_t)width * (size_t)height * 4;
	uint8_t* pixels = dd_arena_alloc_uninit(arena, bytes, 4);
	if (pixels == NULL)
	{
		return false;
	}
	const ea_rgb background = ea_colors[EA_COLOR_BACKGROUND];
	for (int32_t y = 0; y < height; ++y)
	{
		for (int32_t x = 0; x < width; ++x)
		{
			put_pixel(pixels + (size_t)y * (size_t)width * 4, x, background, 0);
		}
	}

	const ea_rgb grid = ea_color_blend(background, ea_colors[EA_COLOR_TEXT], 0.08f);
	for (int32_t g = 1; g <= 4; ++g)
	{
		const int32_t y = height - (int32_t)((float)height * (float)g / 4.0f);
		if (y < 0 || y >= height)
		{
			continue;
		}
		for (int32_t x = 0; x < width; ++x)
		{
			put_pixel(pixels + (size_t)y * (size_t)width * 4, x, grid, 0);
		}
	}

	const ea_rgb outline = ea_color_blend(ea_colors[EA_COLOR_ACCENT], ea_colors[EA_COLOR_TEXT], 0.3f);
	for (int32_t i = 0; i < width; ++i)
	{
		const int32_t x = width - 1 - i;
		if (breaks[i] > 0.01f)
		{
			const float amount = breaks[i] < 1.0f ? breaks[i] : 1.0f;
			const ea_rgb band = ea_color_blend(background, ea_colors[EA_COLOR_BREAK_BAND], amount);
			for (int32_t y = 0; y < height; ++y)
			{
				put_pixel(pixels + (size_t)y * (size_t)width * 4, x, band, 0);
			}
		}

		const float mouse_value = mouse[i];
		const float keyboard_value = keyboard[i];
		const float total = mouse_value + keyboard_value;
		if (total <= 0.001f)
		{
			continue;
		}
		const int32_t mouse_height = (int32_t)(mouse_value * (float)height / max_value);
		const int32_t total_height = (int32_t)(total * (float)height / max_value);
		for (int32_t dy = 0; dy < mouse_height && dy < height; ++dy)
		{
			put_pixel(pixels + (size_t)(height - 1 - dy) * (size_t)width * 4, x, ea_colors[EA_COLOR_MOUSE], 0);
		}
		for (int32_t dy = mouse_height; dy < total_height && dy < height; ++dy)
		{
			put_pixel(pixels + (size_t)(height - 1 - dy) * (size_t)width * 4, x, ea_colors[EA_COLOR_ACCENT], 0);
		}
		const int32_t top = height - total_height;
		for (int32_t dy = 0; dy < 2; ++dy)
		{
			if (top + dy >= 0 && top + dy < height)
			{
				put_pixel(pixels + (size_t)(top + dy) * (size_t)width * 4, x, outline, 0);
			}
		}
	}

	for (size_t i = 3; i < (size_t)width * (size_t)height * 4; i += 4)
	{
		pixels[i] = 0xFF;
	}
	*out = picture_view(pixels, width, height, DD_PIXEL_BGRA8);
	return true;
}

/* The ring's dither, which lights the rim a little differently in each pixel. */
static const float pie_dither[4][4] = {
	{1.0f / 64, 9.0f / 64, 3.0f / 64, 11.0f / 64},
	{13.0f / 64, 5.0f / 64, 15.0f / 64, 7.0f / 64},
	{4.0f / 64, 12.0f / 64, 2.0f / 64, 10.0f / 64},
	{16.0f / 64, 8.0f / 64, 14.0f / 64, 6.0f / 64},
};

enum
{
	EA_PIE_SLOTS = 64,
	EA_PIE_SEGMENTS = 5
};

/* The ring of a day with nothing in it yet, which no segment's colour may claim. */
static const ea_rgb pie_empty = {0x30, 0x30, 0x42};

static ea_rgb pie_lerp(const ea_rgb a, const ea_rgb b, const int32_t t256)
{
	return ea_color_blend(a, b, (float)t256 / 255.0f);
}

bool ea_chart_pie(const float* segments, const ea_rgb* colors, const size_t count, const int32_t size, dd_arena* arena,
                  dd_image_view* out)
{
	const int32_t width = size;
	const int32_t height = size;
	const int32_t radius = size / 2 - 2;
	if (width <= 0 || height <= 0 || radius < 8 || count > EA_PIE_SEGMENTS)
	{
		return false;
	}

	const int32_t cx = width / 2;
	const int32_t cy = height / 2;
	ea_rgb ring[EA_PIE_SLOTS];
	float total = 0.0f;
	size_t last = 0;
	for (size_t i = 0; i < count; ++i)
	{
		total += segments[i];
		if (segments[i] > 0.0f)
		{
			last = i;
		}
	}
	int32_t slot = 0;
	/* The last segment with a share takes what rounding leaves, so one without a share is never drawn. */
	for (size_t i = 0; total > 0.0f && i <= last && slot < EA_PIE_SLOTS; ++i)
	{
		const int32_t slots = i == last ? EA_PIE_SLOTS - slot
		                                : (int32_t)roundf(segments[i] / total * (float)EA_PIE_SLOTS);
		for (int32_t j = 0; j < slots && slot < EA_PIE_SLOTS; ++j)
		{
			ring[slot++] = colors[i];
		}
	}
	for (; slot < EA_PIE_SLOTS; ++slot)
	{
		ring[slot] = pie_empty;
	}

	const int32_t outer_r1 = (radius - 1) * (radius - 1);
	const int32_t outer_r2 = radius * radius;
	const int32_t outer_diff = outer_r2 - outer_r1 > 1 ? outer_r2 - outer_r1 : 1;
	const int32_t inner_radius = radius / 2;
	const int32_t inner_r1 = (inner_radius - 1) * (inner_radius - 1);
	const int32_t inner_r2 = inner_radius * inner_radius;
	const int32_t inner_diff = inner_r2 - inner_r1 > 1 ? inner_r2 - inner_r1 : 1;

	/* Clear but for the ring, so the hole and the corners show the panel under it: zeroed pixels are transparent. */
	const size_t bytes = (size_t)width * (size_t)height * 4;
	uint8_t* pixels = dd_arena_alloc(arena, bytes, 4);
	if (pixels == NULL)
	{
		return false;
	}

	const double pi = 3.14159265358979323846;
	for (int32_t y = 0; y < height; ++y)
	{
		uint8_t* row = pixels + (size_t)y * (size_t)width * 4;
		const int32_t dy = y - cy;
		for (int32_t x = 0; x < width; ++x)
		{
			const int32_t dx = x - cx;
			const int32_t distance = dx * dx + dy * dy;
			if (distance < inner_r1 || distance >= outer_r2)
			{
				continue;
			}

			const double index1 = (pi + atan2((double)dy, (double)dx)) / pi * 32.0;
			const double index2 = (pi + atan2((double)(dy + 1), (double)(dx + 1))) / pi * 32.0;
			const ea_rgb c1 = ring[(int32_t)index1 % EA_PIE_SLOTS];
			const ea_rgb c2 = ring[(int32_t)index2 % EA_PIE_SLOTS];
			const double step = fabs(index2 - index1);
			ea_rgb color = c1;
			if (c1.r != c2.r || c1.g != c2.g || c1.b != c2.b)
			{
				const double clamped = step < 0.0 ? 0.0 : step > 1.0 ? 1.0 : step;
				color = pie_lerp(c1, c2, (int32_t)(clamped * 255));
			}

			/* The ring is lit towards its rim. */
			const float d = ((float)distance / (float)outer_r2 + pie_dither[x % 4][y % 4]) * 0.25f;
			const int32_t lighten = (int32_t)(d * 40.0f);
			color.r = (uint8_t)(color.r + lighten > 255 ? 255 : color.r + lighten);
			color.g = (uint8_t)(color.g + lighten > 255 ? 255 : color.g + lighten);
			color.b = (uint8_t)(color.b + lighten > 255 ? 255 : color.b + lighten);

			/* Its edges fade into what is under it. */
			float coverage = 1.0f;
			if (distance > outer_r1)
			{
				coverage = 1.0f - (float)(distance - outer_r1) / (float)outer_diff;
			}
			else if (distance < inner_r2)
			{
				coverage = (float)(distance - inner_r1) / (float)inner_diff;
			}
			const float clamped = coverage < 0.0f ? 0.0f : coverage > 1.0f ? 1.0f : coverage;
			const uint8_t alpha = (uint8_t)(clamped * 255.0f + 0.5f);
			put_pixel(row, x, color, alpha);
		}
	}

	*out = picture_view(pixels, width, height, DD_PIXEL_BGRA8);
	return true;
}
