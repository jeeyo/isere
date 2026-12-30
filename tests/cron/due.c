// Prints each expression, then the minutes it is due in: cron_due <first minute> <minutes>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

#include "cron_match.h"
#include "expressions.h"

int main(int argc, char **argv)
{
  if (argc != 3) {
    return 2;
  }
  int64_t first = atoll(argv[1]);
  int64_t count = atoll(argv[2]);
  for (size_t i = 0; i < sizeof(crons) / sizeof(crons[0]); i++) {
    puts(crons[i].expression);
    for (int64_t m = first; m < first + count; m++) {
      if (isere_cron_matches(&crons[i], m)) {
        printf("%" PRId64 "\n", m);
      }
    }
  }
  return 0;
}
