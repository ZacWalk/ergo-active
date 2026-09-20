/* ergo-active_tests.h - the test program's suites, and what its main does after the last test. */

#ifndef EA_TESTS_H
#define EA_TESTS_H

#include "dd.h"
#include "dd_test.h"

#include <stdbool.h>

extern const dd_test_suite ea_usage_suite;
extern const dd_test_suite ea_dashboard_suite;
extern const dd_test_suite ea_input_suite;

/* Removes the run's folder, which the dashboard's tests make in the system's temporary folder when one first asks for
   it; false, with the folder named on the console, when it cannot. */
bool ea_dashboard_tests_end(void);

#endif
