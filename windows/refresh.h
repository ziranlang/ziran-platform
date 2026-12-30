#ifndef ZIRAN_WINDOWS_REFRESH_H
#define ZIRAN_WINDOWS_REFRESH_H

/* Windows uses 0 and 1 for unspecified display frequencies. Preserve fractional
 * rates such as 24000/1001 and high refresh rates without rounding to whole Hz. */
static inline double windows_frame_ms(unsigned numerator, unsigned denominator) {
  return denominator && numerator > denominator ? 1000.0 * denominator / numerator : 0;
}

/* A nonblocking poll between short waits need not change timer resolution. */
static inline int windows_fine_wait(int timeout_ms, int held) {
  return timeout_ms == 0 ? held : timeout_ms > 0 && timeout_ms <= 50;
}
#endif
