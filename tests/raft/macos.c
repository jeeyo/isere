#include <stdio.h>
#include <stdlib.h>

// what glibc's assert() calls; dqlite's test runner overrides it where it can
__attribute__((weak)) void __assert_fail(const char *assertion, const char *file,
  unsigned line, const char *function)
{
  fprintf(stderr, "%s:%u: %s: assertion failed: %s\n", file, line, function, assertion);
  abort();
}
