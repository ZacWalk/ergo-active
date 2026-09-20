/* memory_host.h - the model's host for the tests: its files, the break interval and the log are kept in memory, and any of them can
   be made to fail. The clock is the store's, a fixed instant unless a test sets one, and the day of an instant is UTC's, so no
   test depends on when it runs or on the zone it runs in. A file's age is what the test sets, 0 unless it sets one. */

#ifndef EA_TESTS_MEMORY_HOST_H
#define EA_TESTS_MEMORY_HOST_H

#include "model.h"

#include "dd.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum
{
	MEMORY_HISTORY_BYTES = 16384,
	MEMORY_USAGE_BYTES = 32768,
	MEMORY_LOG_BYTES = 512
};

typedef struct memory_store
{
	uint8_t history[MEMORY_HISTORY_BYTES];
	size_t history_len;
	bool has_history;
	uint8_t usage[MEMORY_USAGE_BYTES];
	size_t usage_len;
	bool has_usage;
	bool fail_writes;   /* every file write fails with "test publication failure" */
	bool fail_usage;    /* writing usage.dat alone fails, as a save that stops after history.csv */
	bool fail_reads;    /* every file read fails with "test read failure" */
	bool fail_settings; /* saving the break interval fails */
	bool has_delay;
	int32_t delay;
	int64_t now;         /* the clock, in the system's time unit; 0 is memory_default_now */
	int64_t usage_age;   /* seconds since usage.dat was written, as the host reports it */
	int64_t history_age; /* seconds since history.csv was written, as the host reports it */
	int32_t file_writes;
	int32_t delay_writes;
	int32_t log_lines;
	char writes[8]; /* each write attempted, in order: 'h' for history.csv, 'u' for usage.dat; a NUL-terminated run */
	char last_log[MEMORY_LOG_BYTES];
} memory_store;

/* 2026-03-04 12:00 UTC, in the system's time unit (100 ns since 1601 UTC). */
static const int64_t memory_default_now = INT64_C(134170992000000000);

/* A failure with its words, where the caller asked for them. */
static inline dd_status memory_fail(dd_error* error, const dd_status status, const char* message)
{
	if (error != NULL)
	{
		error->status = status;
		(void)snprintf(error->text, sizeof error->text, "%s", message);
	}
	return status;
}

static inline dd_status memory_read(void* ctx, const dd_string name, dd_arena* arena, dd_view_u8* out, dd_error* error)
{
	memory_store* memory = ctx;
	const bool history = dd_string_eq(name, dd_string_cstr("history.csv"));
	const uint8_t* bytes = history ? memory->history : memory->usage;
	const size_t length = history ? memory->history_len : memory->usage_len;
	dd_slice_u8 copy;
	*out = dd_view_u8_make(NULL, 0);
	if (memory->fail_reads)
	{
		return memory_fail(error, DD_IO, "test read failure");
	}
	if (!(history ? memory->has_history : memory->has_usage))
	{
		return DD_NOT_FOUND;
	}
	copy = dd_arena_bytes(arena, length);
	if (copy.p == NULL && length != 0)
	{
		return memory_fail(error, DD_NO_MEMORY, "test read refused");
	}
	if (length != 0)
	{
		memcpy(copy.p, bytes, length);
	}
	*out = dd_slice_u8_view(copy);
	return DD_OK;
}

static inline dd_status memory_write(void* ctx, const dd_string name, const dd_view_u8 bytes, dd_error* error)
{
	memory_store* memory = ctx;
	const bool history = dd_string_eq(name, dd_string_cstr("history.csv"));
	uint8_t* target = history ? memory->history : memory->usage;
	const size_t capacity = history ? MEMORY_HISTORY_BYTES : MEMORY_USAGE_BYTES;
	const size_t attempts = strlen(memory->writes);
	if (attempts + 1 < sizeof memory->writes)
	{
		memory->writes[attempts] = history ? 'h' : 'u';
		memory->writes[attempts + 1] = '\0';
	}
	if (memory->fail_writes || (memory->fail_usage && !history))
	{
		return memory_fail(error, DD_IO, "test publication failure");
	}
	if (bytes.len > capacity)
	{
		return DD_TOO_SMALL;
	}
	if (bytes.len != 0)
	{
		memcpy(target, bytes.p, bytes.len);
	}
	if (history)
	{
		memory->history_len = bytes.len;
		memory->has_history = true;
	}
	else
	{
		memory->usage_len = bytes.len;
		memory->has_usage = true;
	}
	memory->file_writes += 1;
	return DD_OK;
}

static inline int64_t memory_seconds(void* ctx, const dd_string name)
{
	const memory_store* memory = ctx;
	return dd_string_eq(name, dd_string_cstr("history.csv")) ? memory->history_age : memory->usage_age;
}

static inline int64_t memory_utc_now(void* ctx)
{
	const memory_store* memory = ctx;
	return memory->now != 0 ? memory->now : memory_default_now;
}

static inline ea_day memory_local_day(void* ctx, const int64_t utc)
{
	(void)ctx;
	return ea_calendar_day(utc);
}

static inline int32_t memory_load_delay(void* ctx, const int32_t minimum, const int32_t maximum, const int32_t fallback)
{
	const memory_store* memory = ctx;
	if (!memory->has_delay)
	{
		return fallback;
	}
	return memory->delay < minimum ? minimum : memory->delay > maximum ? maximum : memory->delay;
}

static inline dd_status memory_save_delay(void* ctx, const int32_t delay, dd_error* error)
{
	memory_store* memory = ctx;
	if (memory->fail_settings)
	{
		return memory_fail(error, DD_IO, "Could not save the Delay setting.");
	}
	memory->delay = delay;
	memory->has_delay = true;
	memory->delay_writes += 1;
	return DD_OK;
}

static inline void memory_log(void* ctx, const dd_string message)
{
	memory_store* memory = ctx;
	memory->log_lines += 1;
	(void)snprintf(memory->last_log, sizeof memory->last_log, "%.*s", (int)message.len, (const char*)message.p);
}

/* The memory store's host: the files, the break interval, the log, the clock and the day, all in memory. */
static inline ea_host memory_host(memory_store* memory)
{
	ea_host host;
	host.ctx = memory;
	host.read = memory_read;
	host.write = memory_write;
	host.seconds_since_written = memory_seconds;
	host.utc_now = memory_utc_now;
	host.local_day = memory_local_day;
	host.load_delay = memory_load_delay;
	host.save_delay = memory_save_delay;
	host.log = memory_log;
	return host;
}

#endif
