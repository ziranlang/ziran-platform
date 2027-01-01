#ifndef ZIRAN_ANDROID_GRAPHICS_MEMORY_H
#define ZIRAN_ANDROID_GRAPHICS_MEMORY_H
#include <stdint.h>
#include <unistd.h>

typedef struct {
  size_t pictures, textures;
} AndroidGraphicsBudget;

/* Only idle images count. On phones up to 4 GiB split at most 48 MiB between
 * recently visited pages and one 16 MiB figure with its mipmaps. */
static inline AndroidGraphicsBudget android_graphics_budget(uint64_t ram) {
  const size_t mib = 1u << 20;
  if (ram > (UINT64_C(4) << 30)) {
    return (AndroidGraphicsBudget){44 * mib, 48 * mib};
  }
  size_t total = ram / 64;
  if (total > 48 * mib) {
    total = 48 * mib;
  }
  size_t textures = total * 3 / 4;
  if (textures > 24 * mib) {
    textures = 24 * mib;
  }
  return (AndroidGraphicsBudget){total - textures, textures};
}

static inline AndroidGraphicsBudget android_graphics_memory(void) {
  long pages = sysconf(_SC_PHYS_PAGES), size = sysconf(_SC_PAGESIZE);
  return android_graphics_budget(pages > 0 && size > 0 ? (uint64_t)pages * size : 0);
}
#endif
