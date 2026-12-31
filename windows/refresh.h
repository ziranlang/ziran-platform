#ifndef ZIRAN_WINDOWS_REFRESH_H
#define ZIRAN_WINDOWS_REFRESH_H
#include <stdint.h>

/* Windows uses 0 and 1 for unspecified display frequencies. Preserve fractional
 * rates such as 24000/1001 and high refresh rates without rounding to whole Hz. */
static inline double windows_frame_ms(unsigned numerator, unsigned denominator) {
  return denominator && numerator > denominator ? 1000.0 * denominator / numerator : 0;
}

/* Count consecutive, distinct compositor refreshes in the original counter
 * units. Converting the same sample to the frame clock twice introduces jitter. */
typedef struct {
  uint64_t last;
  unsigned matches;
} WindowsRefresh;

static inline int windows_refresh_sample(WindowsRefresh *r, uint64_t blank,
                                         uint64_t period) {
  if (!blank || !period || blank < r->last) {
    *r = (WindowsRefresh){0};
    return 0;
  }
  if (blank == r->last) {
    return -1;
  }
  uint64_t delta = blank - r->last, off = delta % period;
  if (!r->last || delta < period - period / 8 ||
      (off >= period / 8 && period - off >= period / 8)) {
    r->matches = 0;
  } else if (r->matches < 2) {
    r->matches++;
  }
  r->last = blank;
  return r->matches == 2;
}

/* A nonblocking poll between short waits need not change timer resolution. */
static inline int windows_fine_wait(int timeout_ms, int held) {
  return timeout_ms == 0 ? held : timeout_ms > 0 && timeout_ms <= 50;
}
#endif
