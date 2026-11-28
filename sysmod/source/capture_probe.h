#ifndef LIVE_CAPTURE_PROBE_H
#define LIVE_CAPTURE_PROBE_H
#include <3ds.h>

/* Main-thread control. Reap releases the readback buffer after the worker
 * exits. */
Result capture_probe_start(void);
bool capture_probe_busy(void);
void capture_probe_cancel(void);
bool capture_probe_reap(bool wait, Result *result);
#endif
