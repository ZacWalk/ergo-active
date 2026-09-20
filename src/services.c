#include "services.h"

#include "model.h"

#include "libdesktop/base.h"
#include "libdesktop/platform.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/known.h"
#include "libdesktop/sys/log.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/settings.h"
#include "libdesktop/sys/time.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

enum
{
	/* 100 ns intervals in a second, the system's time unit. */
	EA_TICKS_PER_SECOND = 10000000
};

static const char default_folder_name[] = "ergo-active";

static bool ascii_equal_fold(const uint8_t* text, const char* prefix, const size_t length)
{
	for (size_t i = 0; i < length; ++i)
	{
		uint8_t c = text[i];
		if (c >= 'A' && c <= 'Z')
		{
			c = (uint8_t)(c - 'A' + 'a');
		}
		if (c != (uint8_t)prefix[i])
		{
			return false;
		}
	}
	return true;
}

static bool is_absolute(const dd_string path)
{
	if (path.len == 0)
	{
		return false;
	}
	if (path.p[0] == '/' || path.p[0] == '\\')
	{
		return true;
	}
	return path.len >= 3 && path.p[1] == ':' && (path.p[2] == '\\' || path.p[2] == '/');
}

/* Makes each folder on the way to path that is missing, as create_directories does; one already there is kept. */
static void make_folders(const dd_string path)
{
	for (size_t i = 1; i <= path.len; ++i)
	{
		if (i != path.len && path.p[i] != '/' && path.p[i] != '\\')
		{
			continue;
		}
		if (path.p[i - 1] == ':')
		{
			continue;
		}
		/* A folder already there fails its creation, and is what is wanted. */
		(void)sys_dir_create(dd_string_make(path.p, i), NULL);
	}
}

static bool is_folder(const dd_string path)
{
	sys_file_info info;
	memset(&info, 0, sizeof info);
	return sys_path_info(path, &info, NULL) == DD_OK && info.kind == SYS_KIND_DIRECTORY;
}

/* Writes text into storage, which is cut where it does not fit, and returns what was written. */
static dd_string copy_into(dd_slice_u8 storage, const dd_string text)
{
	size_t length = text.len;
	if (length > storage.len)
	{
		length = storage.len;
	}
	if (length != 0)
	{
		memcpy(storage.p, text.p, length);
	}
	return dd_string_make(storage.p, length);
}

dd_string ea_services_data_folder(const dd_view_string args, const dd_slice_u8 storage)
{
	static const char* const prefixes[] = {"-data:", "--data:", "/data:"};
	for (size_t i = 0; i < args.len; ++i)
	{
		const dd_string arg = ld_view_string_at(args, i);
		for (size_t p = 0; p < sizeof prefixes / sizeof prefixes[0]; ++p)
		{
			const size_t length = strlen(prefixes[p]);
			if (arg.len <= length || !ascii_equal_fold(arg.p, prefixes[p], length))
			{
				continue;
			}
			const dd_string named = ld_string_sub(arg, length, arg.len - length);
			if (is_absolute(named))
			{
				return copy_into(storage, named);
			}

			char current[EA_SERVICES_PATH_BYTES];
			dd_string folder = {NULL, 0};
			if (sys_folder_path(SYS_FOLDER_CURRENT, dd_slice_u8_make((uint8_t*)current, sizeof current), &folder,
			                    NULL) != DD_OK)
			{
				return copy_into(storage, named);
			}
			char joined[EA_SERVICES_PATH_BYTES];
			const int length_joined = snprintf(joined, sizeof joined, "%.*s/%.*s", (int)folder.len,
			                                   (const char*)folder.p, (int)named.len, (const char*)named.p);
			/* A join that does not fit would name another folder; the name as given finds the same one. */
			if (length_joined <= 0 || (size_t)length_joined >= sizeof joined)
			{
				return copy_into(storage, named);
			}
			return copy_into(storage, dd_string_make((const uint8_t*)joined, (size_t)length_joined));
		}
	}
	return dd_string_make(NULL, 0);
}

static void set_diagnostic(ea_services* s, const char* text)
{
	(void)snprintf(s->diagnostic, sizeof s->diagnostic, "%s", text);
}

static void describe_path(dd_slice_u8 storage, dd_string prefix, dd_string path)
{
	ld_string_buf message = ld_string_buf_make(storage);
	ld_string_buf_add(&message, prefix);
	ld_string_buf_add(&message, path);
}

static void file_error(dd_error* error, dd_status status, dd_string prefix, dd_string path)
{
	error->status = status;
	describe_path(dd_slice_u8_make((uint8_t*)error->text, sizeof error->text), prefix, path);
}

/* The file's path in the folder: "/" joins them, which Windows takes as well as "\". */
static bool file_path(const ea_services* s, const dd_string name, char* out, const size_t size)
{
	if (!s->ready)
	{
		return false;
	}
	const int length = snprintf(out, size, "%s/%.*s", s->root, (int)name.len, (const char*)name.p);
	return length > 0 && (size_t)length < size;
}

static dd_status host_read(void* ctx, const dd_string name, dd_arena* arena, dd_view_u8* out, dd_error* error)
{
	ea_services* s = ctx;
	*out = dd_view_u8_make(NULL, 0);
	char path[EA_SERVICES_PATH_BYTES + 64];
	if (!file_path(s, name, path, sizeof path))
	{
		(void)snprintf(error->text, sizeof error->text, "The activity-data folder is unavailable.");
		return DD_IO;
	}

	sys_file file;
	memset(&file, 0, sizeof file);
	sys_open_mode mode;
	memset(&mode, 0, sizeof mode);
	mode.access = SYS_ACCESS_READ;
	mode.disposition = SYS_OPEN_EXISTING;
	mode.share = SYS_SHARE_ALL;
	mode.sequential = true;
	const dd_status opened = sys_file_open(dd_string_make((const uint8_t*)path, strlen(path)), mode, &file, error);
	if (opened != DD_OK)
	{
		if (opened == DD_NOT_FOUND)
		{
			return DD_NOT_FOUND;
		}
		file_error(error, DD_IO, dd_string_cstr("Could not read "), dd_string_cstr(path));
		return DD_IO;
	}

	uint64_t size = 0;
	dd_status status = sys_file_size(&file, &size, error);
	if (status == DD_OK && size > SIZE_MAX)
	{
		status = DD_IO;
	}
	if (status == DD_OK)
	{
		const dd_slice_u8 bytes = dd_arena_bytes(arena, (size_t)size);
		if (bytes.p == NULL && size != 0)
		{
			file_error(error, DD_NO_MEMORY, dd_string_cstr("Not enough memory to read "), dd_string_cstr(path));
			status = DD_NO_MEMORY;
		}
		uint64_t offset = 0;
		while (status == DD_OK && offset < size)
		{
			size_t done = 0;
			status = sys_file_read_at(&file, offset, ld_slice_u8_sub(bytes, (size_t)offset, (size_t)(size - offset)),
			                          &done, error);
			if (status == DD_OK && done == 0)
			{
				(void)snprintf(error->text, sizeof error->text, "Could not read the complete activity-data file.");
				status = DD_IO;
			}
			offset += done;
		}
		if (status == DD_OK)
		{
			*out = dd_slice_u8_view(bytes);
		}
	}
	sys_file_close(&file);
	if (status != DD_OK && error->text[0] == '\0')
	{
		file_error(error, status, dd_string_cstr("Could not read "), dd_string_cstr(path));
	}
	return status;
}

/* Publishes the bytes beside the file and moves them over it: a save is all or nothing, as the store always was. */
static dd_status host_write(void* ctx, const dd_string name, const dd_view_u8 bytes, dd_error* error)
{
	ea_services* s = ctx;
	if (!s->saves)
	{
		return DD_OK;
	}

	char path[EA_SERVICES_PATH_BYTES + 64];
	if (!file_path(s, name, path, sizeof path))
	{
		(void)snprintf(error->text, sizeof error->text, "%s",
		               s->diagnostic[0] != '\0' ? s->diagnostic : "The activity-data folder is unavailable.");
		return DD_IO;
	}

	char stage_storage[EA_SERVICES_PATH_BYTES + 64];
	dd_string stage = {NULL, 0};
	sys_file file;
	memset(&file, 0, sizeof file);
	dd_status status = sys_temp_file_beside(dd_string_make((const uint8_t*)path, strlen(path)), dd_string_cstr(".tmp"),
	                                        dd_slice_u8_make((uint8_t*)stage_storage, sizeof stage_storage), &stage,
	                                        &file, error);
	if (status != DD_OK)
	{
		if (error->text[0] == '\0')
		{
			file_error(error, status, dd_string_cstr("Could not stage "), dd_string_cstr(path));
		}
		return status;
	}

	uint64_t offset = 0;
	while (status == DD_OK && offset < bytes.len)
	{
		size_t done = 0;
		status = sys_file_write_at(&file, offset, ld_view_u8_sub(bytes, (size_t)offset, bytes.len - (size_t)offset),
		                           &done, error);
		offset += done;
	}
	if (status == DD_OK)
	{
		status = sys_file_flush(&file, error);
	}
	sys_file_close(&file);
	if (status == DD_OK)
	{
		status = sys_path_replace(stage, dd_string_make((const uint8_t*)path, strlen(path)), error);
		if (status != DD_OK && error->text[0] == '\0')
		{
			file_error(error, status, dd_string_cstr("Could not publish "), dd_string_cstr(path));
		}
	}
	if (status != DD_OK)
	{
		/* The stage may already be gone; the write's own failure is what is reported. */
		(void)sys_path_delete(stage, NULL);
		if (error->text[0] == '\0')
		{
			file_error(error, status, dd_string_cstr("Could not write "), dd_string_cstr(path));
		}
	}
	return status;
}

static int64_t host_seconds_since_written(void* ctx, const dd_string name)
{
	const ea_services* s = ctx;
	char path[EA_SERVICES_PATH_BYTES + 64];
	if (!file_path(s, name, path, sizeof path))
	{
		return 0;
	}
	sys_file_info info;
	memset(&info, 0, sizeof info);
	if (sys_path_info(dd_string_make((const uint8_t*)path, strlen(path)), &info, NULL) != DD_OK)
	{
		return 0;
	}
	if (info.modified == SYS_TIME_UNSET)
	{
		return 0;
	}
	const int64_t age = (sys_utc_now() - info.modified) / EA_TICKS_PER_SECOND;
	return age > 0 ? age : 0;
}

static int64_t host_utc_now(void* ctx)
{
	(void)ctx;
	return sys_utc_now();
}

/* The calendar day of an instant in the local zone; where the zone is unknown the day is UTC's. */
static ea_day host_local_day(void* ctx, const int64_t utc)
{
	(void)ctx;
	int64_t local = utc;
	(void)sys_utc_to_local(utc, &local);
	return ea_calendar_day(local);
}

static int32_t host_load_delay(void* ctx, const int32_t minimum, const int32_t maximum, const int32_t fallback)
{
	(void)ctx;
	int32_t delay = 0;
	if (!sys_settings_get_i32(pf_settings(), dd_string_cstr(""), dd_string_cstr("Delay"), &delay))
	{
		return fallback;
	}
	return delay < minimum ? minimum : delay > maximum ? maximum : delay;
}

static dd_status host_save_delay(void* ctx, const int32_t delay, dd_error* error)
{
	(void)ctx;
	if (sys_settings_set_i32(pf_settings(), dd_string_cstr(""), dd_string_cstr("Delay"), delay))
	{
		return DD_OK;
	}
	(void)snprintf(error->text, sizeof error->text, "Could not save the Delay setting.");
	return DD_IO;
}

static void host_log(void* ctx, const dd_string message)
{
	(void)ctx;
	sys_log* log = pf_log();
	if (log != NULL)
	{
		sys_log_write(log, SYS_LOG_MESSAGE, dd_string_cstr("ergo-active"), message);
	}
}

void ea_services_open(ea_services* s, const dd_string folder, const bool saves)
{
	memset(s, 0, sizeof *s);
	s->saves = saves;

	if (folder.len != 0)
	{
		const int length = snprintf(s->root, sizeof s->root, "%.*s", (int)folder.len, (const char*)folder.p);
		s->ready = length > 0 && (size_t)length < sizeof s->root;
		if (!s->ready)
		{
			set_diagnostic(s, "The activity-data folder is too long.");
		}
	}
	else
	{
		char storage[EA_SERVICES_PATH_BYTES];
		dd_string app_data = {NULL, 0};
		if (sys_known_folder_path(SYS_KNOWN_ROAMING_APP_DATA, dd_slice_u8_make((uint8_t*)storage, sizeof storage),
		                          &app_data, NULL) != DD_OK ||
		    app_data.len == 0)
		{
			set_diagnostic(s, "The roaming application-data folder is unavailable.");
		}
		else
		{
			const int length = snprintf(s->root, sizeof s->root, "%.*s/%s", (int)app_data.len, (const char*)app_data.p,
			                            default_folder_name);
			s->ready = length > 0 && (size_t)length < sizeof s->root;
			if (!s->ready)
			{
				set_diagnostic(s, "The roaming application-data folder is too long.");
			}
		}
	}

	if (s->ready && saves && !is_folder(dd_string_cstr(s->root)))
	{
		make_folders(dd_string_cstr(s->root));
		if (!is_folder(dd_string_cstr(s->root)))
		{
			describe_path(dd_slice_u8_make((uint8_t*)s->diagnostic, sizeof s->diagnostic),
			              dd_string_cstr("Could not create "), dd_string_cstr(s->root));
			s->ready = false;
		}
	}

	s->host.ctx = s;
	s->host.read = host_read;
	s->host.write = host_write;
	s->host.seconds_since_written = host_seconds_since_written;
	s->host.utc_now = host_utc_now;
	s->host.local_day = host_local_day;
	s->host.load_delay = host_load_delay;
	s->host.save_delay = host_save_delay;
	s->host.log = host_log;
}
