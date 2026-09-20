/* saver.h - the writer: the periodic saves of usage.dat and history.csv, made on a strand of the platform's scheduler rather
   than the loop's thread. A save is a snapshot of the dashboard, taken on the loop's thread and owned by its job. The writer
   publishes it, history.csv first, and posts the outcome back to the dashboard's view, which applies it only while it is the
   latest save made. Stopping the writer discards the saves waiting and waits for the one being written, after which the
   loop's thread saves. */

#ifndef EA_SAVER_H
#define EA_SAVER_H

#include "dashboard.h"
#include "model.h"

#include "libdesktop/base.h"
#include "libdesktop/sys/tasks.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum
{
	/* The jobs the queue holds: a save made while one waits replaces it, so one waits and one is being written. */
	EA_SAVER_SLOTS = 2,
	EA_SAVE_MAGIC = 0x45415356, /* 'EASV' */
	EA_SAVE_VERSION = 1
};

/* What the writer posts back: a save's outcome, in a block from the allocator the writer was started with. */
typedef struct ea_save_block
{
	dd_block header;
	ea_outcome outcome;
} ea_save_block;

/* Where the writer's outcomes go: the dashboard's view in the application, a recorder in the tests. post takes the block with
   DD_OK, and the receiver frees it; with any other status the block stays the writer's, and the writer frees it. */
typedef struct ea_saver_sink
{
	void* ctx;
	dd_status (*post)(void* ctx, uint64_t generation, const dd_block* block);
} ea_saver_sink;

/* The writer. Zeroed is stopped. Only the thread that started it submits saves to it and stops it. */
typedef struct ea_saver
{
	const ea_host* host;
	ea_saver_sink sink;
	const dd_allocator* alloc;
	uint64_t owner;
	sys_tasks* tasks;
	sys_queue queue;
	sys_task slots[EA_SAVER_SLOTS];
	sys_queue* queues[1];
	sys_strand strand;
	bool started;
} ea_saver;

/* Starts the writer's thread and its strand, publishing through host. False, with why in error, where they cannot be had: the
   saves are then made on the loop's thread. */
bool ea_saver_start(ea_saver* s, const ea_host* host, const ea_saver_sink* sink, const dd_allocator* alloc,
                    dd_error* error);
/* Snapshots the dashboard now and queues the save, replacing one still waiting. Its outcome is posted with generation,
   the view's. False where the save was not queued: the caller saves on the loop's thread only where no writer runs, see
   ea_saver_running, and otherwise the save is taken at a later period. */
bool ea_saver_submit(ea_saver* s, ea_dashboard* d, uint64_t generation);
/* Whether the writer is started: it takes saves until ea_saver_stop. */
bool ea_saver_running(const ea_saver* s);
/* Discards the saves waiting and waits for the one being written: once it returns, the writer writes nothing more. */
void ea_saver_stop(ea_saver* s);

#endif
