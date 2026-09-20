/* saver.c - the writer: the periodic saves on a strand of their own, each published in order, and its outcome posted back. */

#include "saver.h"

#include "libdesktop/base/check.h"
#include "libdesktop/sys/thread.h"

#include <string.h>

/* A save as the job carries it: one allocation, which the writer frees once the save is published, or the strand discards
   it. The job's files point into its own arrays. */
typedef struct ea_save_job
{
	const dd_allocator* alloc;
	size_t size;
	uint64_t generation;
	uint64_t sequence;
	ea_files files;
	uint8_t history[EA_HISTORY_MAX_BYTES];
	uint8_t usage[EA_USAGE_FILE_BYTES];
} ea_save_job;

static void free_job(ea_save_job* job)
{
	dd_free(job->alloc, job, job->size);
}

/* The job's address, as a task's payload carries it: the task owns the job until it runs or is discarded. */
static ea_save_job* job_of(const dd_view_u8 payload)
{
	ea_save_job* job = NULL;
	LD_CHECK(payload.len == sizeof job);
	memcpy(&job, payload.p, sizeof job);
	return job;
}

static void discard_job(void* ctx, dd_view_u8 payload)
{
	(void)ctx;
	free_job(job_of(payload));
}

/* Publishes the job's files, and posts what came of it. The outcome is posted whether or not the files were saved: a failure
   is what the dashboard reports. */
static void save_job(void* ctx, dd_view_u8 payload)
{
	ea_saver* s = ctx;
	ea_save_job* job = job_of(payload);
	ea_save_block* block = dd_alloc(s->alloc, sizeof *block);
	ea_outcome outcome;
	ea_publish(s->host, &job->files, job->sequence, &outcome);
	if (block == NULL)
	{
		s->host->log(s->host->ctx, dd_string_cstr("ergo-active could not post a save's outcome: out of memory"));
	}
	else
	{
		memset(block, 0, sizeof *block);
		block->header.magic = (uint32_t)EA_SAVE_MAGIC;
		block->header.version = (uint32_t)EA_SAVE_VERSION;
		block->header.size = (uint32_t)sizeof *block;
		block->outcome = outcome;
		if (s->sink.post(s->sink.ctx, job->generation, &block->header) != DD_OK)
		{
			dd_free(s->alloc, block, sizeof *block);
			s->host->log(s->host->ctx, dd_string_cstr("ergo-active could not post a save's outcome: it was refused"));
		}
	}
	free_job(job);
}

bool ea_saver_start(ea_saver* s, const ea_host* host, const ea_saver_sink* sink, const dd_allocator* alloc,
                    dd_error* error)
{
	memset(s, 0, sizeof *s);
	s->host = host;
	s->sink = *sink;
	s->alloc = alloc;
	const sys_tasks_config config = {.threads = 1, .max_strands = 1};
	if (sys_tasks_create(&config, alloc, &s->tasks, error) != DD_OK)
	{
		s->tasks = NULL;
		return false;
	}
	sys_queue_init(&s->queue, s->tasks, (sys_task_slice){s->slots, EA_SAVER_SLOTS});
	s->queues[0] = &s->queue;
	sys_strand_options options;
	memset(&options, 0, sizeof options);
	options.priority = SYS_PRIORITY_BACKGROUND;
	options.max_concurrency = 1;
	const dd_status status = sys_strand_start(s->tasks, (sys_queue_list){s->queues, 1}, &options, &s->strand);
	if (status != DD_OK)
	{
		sys_queue_close(&s->queue);
		sys_tasks_destroy(s->tasks, alloc);
		s->tasks = NULL;
		(void)dd_fail(error, status, dd_string_cstr("the saves' strand could not be started"));
		return false;
	}
	s->owner = sys_thread_id();
	s->started = true;
	return true;
}

bool ea_saver_submit(ea_saver* s, ea_dashboard* d, const uint64_t generation)
{
	if (!s->started)
	{
		return false;
	}
	LD_CHECK(sys_thread_id() == s->owner);
	ea_save_job* job = dd_alloc(s->alloc, sizeof *job);
	if (job == NULL)
	{
		return false;
	}
	job->alloc = s->alloc;
	job->size = sizeof *job;
	job->generation = generation;
	ea_dashboard_snapshot(d, dd_slice_u8_make(job->history, sizeof job->history),
	                      dd_slice_u8_make(job->usage, sizeof job->usage), &job->files, &job->sequence);
	const dd_view_u8 payload = dd_view_of(&job, sizeof job);
	if (sys_queue_replace_owned(&s->queue, save_job, s, payload, discard_job) != DD_OK)
	{
		free_job(job);
		return false;
	}
	return true;
}

bool ea_saver_running(const ea_saver* s)
{
	return s->started;
}

void ea_saver_stop(ea_saver* s)
{
	if (!s->started)
	{
		return;
	}
	LD_CHECK(sys_thread_id() == s->owner);
	s->started = false;
	/* The strand discards what waits, and waits for the save in progress, whose outcome is posted before it returns. */
	sys_strand_stop(&s->strand);
	sys_queue_close(&s->queue);
	sys_tasks_destroy(s->tasks, s->alloc);
	s->tasks = NULL;
}
