// lets dqlite's test sources, written for glibc, compile on macOS
#include <mach/mach_time.h>
// munit reads mach_timebase_info's numerator by a wrong name
#define number numer
__attribute__((noreturn)) void __assert_fail(const char *assertion, const char *file,
  unsigned line, const char *function);
