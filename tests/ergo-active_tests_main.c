/* ergo-active_tests_main.c - the test program: the usage and dashboard suites, run headless, then the run's folder
   removed. */

#include "ergo-active_tests.h"

int main(int argc, char** argv)
{
	static const dd_test_suite* const suites[] = {&ea_usage_suite, &ea_dashboard_suite};
	const int result = dd_test_main(argc, argv, suites, sizeof suites / sizeof suites[0]);
	return ea_dashboard_tests_end() ? result : 1;
}

/* The crash handlers, which need the system's headers. */
#define DD_TEST_MAIN 1
#include "dd_test.h"
