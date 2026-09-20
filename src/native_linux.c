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

/* A second report of the same input within this much is jitter, not new input. */
enum
{
	EA_NATIVE_JITTER_NS = 20000000
};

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
	ea_input_track track;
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
	/* The pointer's place now is the baseline the first input is compared with. */
	int x = 0;
	int y = 0;
	const bool pointer_read = x11_pointer(&x, &y);
	ea_seen mouse = EA_SEEN_UNKNOWN;
	ea_seen keyboard = EA_SEEN_UNKNOWN;
	ea_input_split(&x11.track.pointer, EA_SEEN_UNKNOWN, pointer_read, x, y, &mouse, &keyboard);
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

/* The server's idle time is one account of input: a failed read is unknown, and drops the pointer's place. */
ea_input_sample ea_native_input_sample(void)
{
#ifdef EA_NATIVE_X11
	uint64_t idle_ms = 0;
	bool saver_on = false;
	ea_input_reading read;
	int x = 0;
	int y = 0;
	memset(&read, 0, sizeof read);
	read.reported = x11_idle(&idle_ms, &saver_on);
	/* When the server last saw input, on this process's clock: now, less how long it has been idle. */
	if (read.reported)
	{
		read.newest_ns = (int64_t)sys_monotonic_ns() - (int64_t)(idle_ms * 1000000u);
		read.pointer_read = x11_pointer(&x, &y);
		read.x = x;
		read.y = y;
	}
	return ea_input_track_step(&x11.track, &read, EA_NATIVE_JITTER_NS);
#else
	return (ea_input_sample){0, 0, false};
#endif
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
