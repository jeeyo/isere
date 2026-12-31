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
    // forwards by isere_cron_first() and backwards by isere_cron_last(): both must find the
    // minutes that match, and no others
    int64_t next = isere_cron_first(&crons[i], first - 1, first + count - 1);
    int64_t previous = -1;
    for (int64_t m = first; m < first + count; m++) {
      if (isere_cron_matches(&crons[i], m)) {
        printf("%" PRId64 "\n", m);
        if (next != m || isere_cron_last(&crons[i], first - 1, m) != m ||
            isere_cron_last(&crons[i], first - 1, m - 1) != previous) {
          printf("first or last is wrong at %" PRId64 "\n", m);
          return 1;
        }
        previous = m;
        next = isere_cron_first(&crons[i], m, first + count - 1);
      }
    }
    if (next != -1) {
      printf("first is wrong at the end\n");
      return 1;
    }
  }
  return 0;
}
