#ifndef ISERE_WATCHDOG_H_
#define ISERE_WATCHDOG_H_

#ifdef __cplusplus
extern "C" {
#endif

// Resets a board that can't serve any more: when the httpd task hangs or ends, when a fault
// stops the board, and when no JS engine can be started. Everything here is for the httpd task.
//
// Whatever can hold that task up for seconds and is no hang has to feed: running JS (up to its
// own deadline), DNS lookups and flash erases do.

// starts it (main.c); ISERE_WATCHDOG_MS in the environment sets how long it waits, 0 for never
void isere_watchdog_start(void);
// the device is getting on; cheap enough to call often
void isere_watchdog_feed(void);
// While the device can't do its work, feeding has no effect, so it is reset unless it can
// again in time.
void isere_watchdog_set_working(int working);

#ifdef __cplusplus
}
#endif

#endif /* ISERE_WATCHDOG_H_ */
