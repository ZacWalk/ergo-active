/* native_linux.c - Linux: the X server's account of the session's input, through libX11 and libXss loaded by name, and the screen
   saver that holds the screen locked. Without their headers at build time, or the libraries at run time, every sample says the
   input is unknown. Wayland reports none of it to an application, so there the same holds. Nothing else includes an X header. */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif

#include "native.h"

#include "model.h"

#include "libdesktop/sys/time.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if __has_include(<X11/Xlib.h>) && __has_include(<X11/extensions/scrnsaver.h>) && __has_include(<dlfcn.h>)
#define EA_NATIVE_X11 1
#include <X11/Xlib.h>
#include <X11/extensions/scrnsaver.h>
#include <dlfcn.h>
#endif

#ifdef EA_NATIVE_X11

typedef Display* (*open_display_fn)(const char*);
typedef int (*close_display_fn)(Display*);
typedef Window (*default_root_fn)(Display*);
typedef Bool (*query_pointer_fn)(Display*, Window, Window*, Window*, int*, int*, int*, int*, unsigned int*);
typedef Bool (*query_extension_fn)(Display*, int*, int*);
typedef Status (*query_info_fn)(Display*, Drawable, XScreenSaverInfo*);

static struct
{
	void* xlib;
	void* xss;
	open_display_fn open_display;
	close_display_fn close_display;
	default_root_fn default_root;
	query_pointer_fn query_pointer;
	query_extension_fn query_extension;
	query_info_fn query_info;
	Display* display;
	Window root;
	bool open;
	bool has_last_input;
	int64_t last_input_ns;
	int pointer_x;
	int pointer_y;
	bool has_pointer;
} x11;

static void* symbol_of(void* library, const char* name)
{
	return dlsym(library, name);
}

static bool x11_session(void)
{
	const char* type = getenv("XDG_SESSION_TYPE");
	if (type != NULL && type[0] != '\0')
	{
		return strcmp(type, "x11") == 0;
	}
	const char* wayland = getenv("WAYLAND_DISPLAY");
	const char* display = getenv("DISPLAY");
	return (wayland == NULL || wayland[0] == '\0') && display != NULL && display[0] != '\0';
}

static void x11_close(void)
{
	if (x11.display != NULL && x11.close_display != NULL)
	{
		x11.close_display(x11.display);
	}
	if (x11.xss != NULL)
	{
		dlclose(x11.xss);
	}
	if (x11.xlib != NULL)
	{
		dlclose(x11.xlib);
	}
	memset(&x11, 0, sizeof x11);
}

static bool x11_open(void)
{
	if (!x11_session())
	{
		return false;
	}
	x11.xlib = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
	x11.xss = dlopen("libXss.so.1", RTLD_NOW | RTLD_LOCAL);
	if (x11.xlib == NULL || x11.xss == NULL)
	{
		x11_close();
		return false;
	}

	void* open_display = symbol_of(x11.xlib, "XOpenDisplay");
	void* close_display = symbol_of(x11.xlib, "XCloseDisplay");
	void* default_root = symbol_of(x11.xlib, "XDefaultRootWindow");
	void* query_pointer = symbol_of(x11.xlib, "XQueryPointer");
	void* query_extension = symbol_of(x11.xss, "XScreenSaverQueryExtension");
	void* query_info = symbol_of(x11.xss, "XScreenSaverQueryInfo");
	if (open_display == NULL || close_display == NULL || default_root == NULL || query_pointer == NULL ||
	    query_extension == NULL || query_info == NULL)
	{
		x11_close();
		return false;
	}
	/* dlsym hands back an object pointer; the function pointers it names are stored through a union, which C allows. */
	union
	{
		void* object;
		open_display_fn open;
		close_display_fn close;
		default_root_fn root;
		query_pointer_fn pointer;
		query_extension_fn extension;
		query_info_fn info;
	} convert;
	convert.object = open_display;
	x11.open_display = convert.open;
	convert.object = close_display;
	x11.close_display = convert.close;
	convert.object = default_root;
	x11.default_root = convert.root;
	convert.object = query_pointer;
	x11.query_pointer = convert.pointer;
	convert.object = query_extension;
	x11.query_extension = convert.extension;
	convert.object = query_info;
	x11.query_info = convert.info;

	x11.display = x11.open_display(NULL);
	if (x11.display == NULL)
	{
		x11_close();
		return false;
	}
	int event_base = 0;
	int error_base = 0;
	if (!x11.query_extension(x11.display, &event_base, &error_base))
	{
		x11_close();
		return false;
	}
	x11.root = x11.default_root(x11.display);
	x11.open = true;
	return true;
}

/* The server's idle time, and whether its screen saver is running. */
static bool x11_idle(uint64_t* idle_ms, bool* saver_on)
{
	XScreenSaverInfo info;
	memset(&info, 0, sizeof info);
	if (!x11.open || x11.query_info(x11.display, x11.root, &info) == 0)
	{
		return false;
	}
	*idle_ms = (uint64_t)info.idle;
	*saver_on = info.state == ScreenSaverOn;
	return true;
}

static bool x11_pointer(int* x, int* y)
{
	Window root = 0;
	Window child = 0;
	int window_x = 0;
	int window_y = 0;
	unsigned int buttons = 0;
	if (!x11.open || !x11.query_pointer(x11.display, x11.root, &root, &child, x, y, &window_x, &window_y, &buttons))
	{
		return false;
	}
	return true;
}

#endif

uint64_t ea_native_elapsed_ms(void)
{
	struct timespec now;
	LD_CHECK(clock_gettime(CLOCK_BOOTTIME, &now) == 0);
	return (uint64_t)now.tv_sec * UINT64_C(1000) + (uint64_t)now.tv_nsec / UINT64_C(1000000);
}

bool ea_native_input_open(void)
{
#ifdef EA_NATIVE_X11
	if (!x11_open())
	{
		return false;
	}
	int x = 0;
	int y = 0;
	if (x11_pointer(&x, &y))
	{
		x11.pointer_x = x;
		x11.pointer_y = y;
		x11.has_pointer = true;
	}
	return true;
#else
	return false;
#endif
}

void ea_native_input_close(void)
{
#ifdef EA_NATIVE_X11
	x11_close();
#endif
}

ea_input_sample ea_native_input_sample(void)
{
	ea_input_sample sample = {0, 0, false};
#ifdef EA_NATIVE_X11
	uint64_t idle_ms = 0;
	bool saver_on = false;
	if (!x11_idle(&idle_ms, &saver_on))
	{
		return sample;
	}

	/* When the server last saw input, on this process's clock: now, less how long it has been idle. */
	const int64_t latest = (int64_t)sys_monotonic_ns() - (int64_t)(idle_ms * 1000000u);
	const bool had_previous = x11.has_last_input;
	const int64_t previous = x11.last_input_ns;
	x11.has_last_input = true;
	x11.last_input_ns = latest;

	/* As on Windows: the first sample has nothing to compare with, so it is unknown rather than idle. */
	if (!had_previous)
	{
		return sample;
	}

	/* Input since the last sample is counted once, and as the mouse's only if the pointer moved. */
	const int64_t margin = 20000000;
	if (latest <= previous + margin)
	{
		int x = 0;
		int y = 0;
		if (!x11.has_pointer && x11_pointer(&x, &y))
		{
			x11.pointer_x = x;
			x11.pointer_y = y;
			x11.has_pointer = true;
		}
		sample.known = true;
		return sample;
	}

	/* Input arrived: where the pointer cannot be read, or was not read before, which device it came from is unknown,
	   and the sample is unknown rather than idle. */
	int x = 0;
	int y = 0;
	if (!x11_pointer(&x, &y))
	{
		x11.has_pointer = false;
		return sample;
	}
	const bool had_pointer = x11.has_pointer;
	const bool moved = had_pointer && (x != x11.pointer_x || y != x11.pointer_y);
	x11.pointer_x = x;
	x11.pointer_y = y;
	x11.has_pointer = true;
	if (!had_pointer)
	{
		return sample;
	}
	const ea_input_counts counts = ea_classify_input(true, moved, true, false);
	sample.mouse = counts.mouse;
	sample.keyboard = counts.keyboard;
	sample.known = true;
#endif
	return sample;
}

bool ea_native_screen_locked(void)
{
#ifdef EA_NATIVE_X11
	uint64_t idle_ms = 0;
	bool saver_on = false;
	return x11_idle(&idle_ms, &saver_on) && saver_on;
#else
	return false;
#endif
}

bool ea_native_tray_supported(void)
{
	return false;
}
