/* services.h - the application's edge to the system, behind the model's host table: the activity files in the folder the activity
   keeps (the roaming application data folder, or the one -data: names), the clock and the local day, the saved break interval and
   the application's log. The state is the application's, held in its one static state and handed in here. */

#ifndef EA_SERVICES_H
#define EA_SERVICES_H

#include "model.h"

#include "libdesktop/base.h"

#include <stdbool.h>
#include <stddef.h>

enum
{
	EA_SERVICES_PATH_BYTES = 1024
};

typedef struct ea_services
{
	char root[EA_SERVICES_PATH_BYTES]; /* the folder the activity files are in */
	bool saves;                        /* whether writes reach the folder: an agent session reads and never writes */
	bool ready;                        /* whether the folder is known and usable */
	char diagnostic[EA_ERROR_BYTES];   /* why it is not ready, or why the last save failed */
	ea_host host;
} ea_services;

/* The folder named by a -data:<folder> argument, copied into storage: made absolute where the whole path fits, and kept
   as named where it does not, which the system finds from the current folder too. Empty where the command line names
   none. */
dd_string ea_services_data_folder(dd_view_string args, dd_slice_u8 storage);

/* Opens the services over folder, or the roaming application data folder's ergo-active when it is empty. With saves, the folder
   is made where it is missing. Where it cannot be made or named, the services are not ready: reads and saves fail with the reason
   in diagnostic, which the dashboard logs. */
void ea_services_open(ea_services* s, dd_string folder, bool saves);

#endif
