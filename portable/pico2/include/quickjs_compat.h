#ifndef ISERE_QUICKJS_COMPAT_H_
#define ISERE_QUICKJS_COMPAT_H_

#include <inttypes.h>

// some arm-none-eabi toolchains ship a freestanding stdint.h that hides newlib's format macros
#ifndef PRId64
#define PRId64 "lld"
#endif
#ifndef PRIu64
#define PRIu64 "llu"
#endif
#ifndef PRIx64
#define PRIx64 "llx"
#endif

#include <time.h>

// Newlib's headers hide this declaration on this target.
int clock_gettime(clockid_t clock_id, struct timespec *time);

#endif /* ISERE_QUICKJS_COMPAT_H_ */
