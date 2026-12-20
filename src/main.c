/* main.c - ergo-active's entry: its name, its fonts, its allocator, its tables and its agent, and the run. */

#include "app.h"

#include "libdesktop/platform.h"
#include "libdesktop/sys/heap.h"

#include <string.h>

int main(int argc, char** argv)
{
	pf_config config;
	pf_app callbacks;
	(void)argc;
	(void)argv;
	memset(&config, 0, sizeof config);
	config.name = dd_string_cstr("ergo-active");
	config.alloc = sys_heap_allocator();
	config.render = PF_RENDER_SOFTWARE_DEFAULT;
	config.ui = ea_tables();
	config.agent = ea_agent_app();
	config.fonts.text = dd_string_cstr("Calibri");
	config.fonts.code = dd_string_cstr("Consolas");
	callbacks = ea_pf_app();
	return pf_run(&config, &callbacks);
}
