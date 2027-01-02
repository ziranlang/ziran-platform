#ifndef ZIRAN_X11_SCENE3D_H
#define ZIRAN_X11_SCENE3D_H
#include "../../app.h"

typedef struct {
  void *(*retain)(const AppImage *);
  void (*release)(void *);
  int (*draw)(void *, unsigned framebuffer, int width, int height);
  void (*close)(void);
  void (*dispose)(void);
  uint64_t (*serial)(void *);
  int (*draw_region)(void *, unsigned framebuffer, int width, int height,
                     const int rect[4]);
} X11Three;

void x11_scene3d_host(const X11Three *);
void x11_scene3d_prepare(void);
#endif
