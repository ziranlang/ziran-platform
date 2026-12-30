#ifndef ZIRAN_WINDOWS_CURSORS_H
#define ZIRAN_WINDOWS_CURSORS_H
/* Mouse pointers for the CSS cursor keywords, as Chrome shows them on Windows. Most are
 * the system's own. For the rest Windows has none and Chrome ships pictures of its own;
 * these are drawn here from a few boxes, lines and polygons on a grid of 32, at the
 * size of a system pointer for the display's DPI. For window.c and its test. */
#include "../../bundle_format.h"
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <windows.h>

enum { CURSOR_GRID = 32, CURSOR_SAMPLES = 4 };

enum { CURSOR_BOX, CURSOR_LINE, CURSOR_POLYGON };

enum { CURSOR_BLACK, CURSOR_WHITE };

/* A box from (X0, Y0) to (X1, Y1), a line between them R thick on each side, or a
 * polygon of COUNT points. The ink covers it and GROW more on every side. */
typedef struct {
  unsigned char kind, ink;
  float grow, x0, y0, x1, y1, r;
  const float *points;
  int count;
} CursorShape;

/* Shapes paint in order, each over the ones before. A turned picture swaps x and y. */
typedef struct {
  float hot_x, hot_y;
  const CursorShape *shapes;
  int count, turned;
} CursorPicture;

#define CURSOR_RECT(ink, grow, x0, y0, x1, y1)                                         \
  {CURSOR_BOX, ink, grow, x0, y0, x1, y1, 0, NULL, 0}
#define CURSOR_STROKE(ink, grow, x0, y0, x1, y1, r)                                    \
  {CURSOR_LINE, ink, grow, x0, y0, x1, y1, r, NULL, 0}
#define CURSOR_DISC(ink, grow, x, y, r) CURSOR_STROKE(ink, grow, x, y, x, y, r)
#define CURSOR_POLY(ink, grow, points)                                                 \
  {CURSOR_POLYGON, ink, grow, 0, 0, 0, 0, 0, points, sizeof points / sizeof *points / 2}
#define CURSOR_PICTURE(x, y, shapes, turned)                                           \
  {x, y, shapes, sizeof shapes / sizeof *shapes, turned}

/* ---- the pictures ---- */

/* Two bars with an arrow out of each side: col-resize, and turned, row-resize. Black
 * on a white edge, like the system's sizing arrows. */
static const float cursor_left_head[] = {3.5f, 16, 8.5f, 11.5f, 8.5f, 20.5f};
static const float cursor_right_head[] = {28.5f, 16, 23.5f, 11.5f, 23.5f, 20.5f};
#define CURSOR_SPLIT(ink, grow)                                                        \
  CURSOR_RECT(ink, grow, 13, 8, 14.5f, 24), CURSOR_RECT(ink, grow, 17.5f, 8, 19, 24),  \
      CURSOR_RECT(ink, grow, 8, 15.25f, 13, 16.75f),                                   \
      CURSOR_RECT(ink, grow, 19, 15.25f, 24, 16.75f),                                  \
      CURSOR_POLY(ink, grow, cursor_left_head),                                        \
      CURSOR_POLY(ink, grow, cursor_right_head)
static const CursorShape cursor_split[] = {CURSOR_SPLIT(CURSOR_WHITE, 1),
                                           CURSOR_SPLIT(CURSOR_BLACK, 0)};

/* The text beam lying on its side. */
#define CURSOR_BEAM(ink, grow)                                                         \
  CURSOR_RECT(ink, grow, 10, 15.5f, 22, 16.5f),                                        \
      CURSOR_RECT(ink, grow, 9, 12.5f, 10, 19.5f),                                     \
      CURSOR_RECT(ink, grow, 22, 12.5f, 23, 19.5f)
static const CursorShape cursor_beam[] = {CURSOR_BEAM(CURSOR_WHITE, 1),
                                          CURSOR_BEAM(CURSOR_BLACK, 0)};

/* A thick white cross on a black edge. */
#define CURSOR_CROSS(ink, grow)                                                        \
  CURSOR_RECT(ink, grow, 7, 13.5f, 25, 18.5f),                                         \
      CURSOR_RECT(ink, grow, 13.5f, 7, 18.5f, 25)
static const CursorShape cursor_cell[] = {CURSOR_CROSS(CURSOR_BLACK, 1),
                                          CURSOR_CROSS(CURSOR_WHITE, 0)};

/* A magnifying glass, white inside, with a plus or a minus in it. */
#define CURSOR_GLASS                                                                   \
  CURSOR_DISC(CURSOR_WHITE, 1, 13, 13, 8.5f),                                          \
      CURSOR_STROKE(CURSOR_WHITE, 1, 19, 19, 26, 26, 2),                               \
      CURSOR_DISC(CURSOR_BLACK, 0, 13, 13, 8.5f),                                      \
      CURSOR_STROKE(CURSOR_BLACK, 0, 19, 19, 26, 26, 2),                               \
      CURSOR_DISC(CURSOR_WHITE, 0, 13, 13, 6.5f),                                      \
      CURSOR_RECT(CURSOR_BLACK, 0, 9.5f, 12, 16.5f, 14)
static const CursorShape cursor_zoom_in[] = {
    CURSOR_GLASS, CURSOR_RECT(CURSOR_BLACK, 0, 12, 9.5f, 14, 16.5f)};
static const CursorShape cursor_zoom_out[] = {CURSOR_GLASS};

/* An open and a closed hand, white on a black edge, with lines between the fingers. */
static const float cursor_palm[] = {9.8f,  15,    22.3f, 15,    22.3f, 19.5f,
                                    20.5f, 24.5f, 12.5f, 24.5f, 9.8f,  20.5f};
static const float cursor_fist[] = {9.8f,  13.5f, 22.3f, 13.5f, 22.3f, 19.5f,
                                    20.5f, 24.5f, 12.5f, 24.5f, 9.8f,  20.5f};
#define CURSOR_OPEN(ink, grow)                                                         \
  CURSOR_POLY(ink, grow, cursor_palm),                                                 \
      CURSOR_STROKE(ink, grow, 7.2f, 15.5f, 10.2f, 19.8f, 1.7f),                       \
      CURSOR_STROKE(ink, grow, 11.4f, 8.2f, 11.4f, 16, 1.6f),                          \
      CURSOR_STROKE(ink, grow, 14.6f, 6.8f, 14.6f, 16, 1.6f),                          \
      CURSOR_STROKE(ink, grow, 17.8f, 7.8f, 17.8f, 16, 1.6f),                          \
      CURSOR_STROKE(ink, grow, 20.8f, 10.2f, 20.8f, 17, 1.5f)
#define CURSOR_CLOSED(ink, grow)                                                       \
  CURSOR_POLY(ink, grow, cursor_fist),                                                 \
      CURSOR_STROKE(ink, grow, 8.6f, 16, 11.2f, 18.5f, 1.6f),                          \
      CURSOR_STROKE(ink, grow, 11.4f, 12, 11.4f, 14, 1.6f),                            \
      CURSOR_STROKE(ink, grow, 14.6f, 11.2f, 14.6f, 14, 1.6f),                         \
      CURSOR_STROKE(ink, grow, 17.8f, 11.6f, 17.8f, 14, 1.6f),                         \
      CURSOR_STROKE(ink, grow, 20.8f, 12.8f, 20.8f, 15, 1.5f)
static const CursorShape cursor_grab[] = {
    CURSOR_OPEN(CURSOR_BLACK, 1.1f), CURSOR_OPEN(CURSOR_WHITE, 0),
    CURSOR_STROKE(CURSOR_BLACK, 0, 13, 9.5f, 13, 15, .45f),
    CURSOR_STROKE(CURSOR_BLACK, 0, 16.2f, 9, 16.2f, 15, .45f),
    CURSOR_STROKE(CURSOR_BLACK, 0, 19.35f, 11, 19.35f, 15.5f, .45f)};
static const CursorShape cursor_grabbing[] = {
    CURSOR_CLOSED(CURSOR_BLACK, 1.1f), CURSOR_CLOSED(CURSOR_WHITE, 0),
    CURSOR_STROKE(CURSOR_BLACK, 0, 13, 11, 13, 14.5f, .45f),
    CURSOR_STROKE(CURSOR_BLACK, 0, 16.2f, 11, 16.2f, 14.5f, .45f),
    CURSOR_STROKE(CURSOR_BLACK, 0, 19.35f, 12, 19.35f, 15, .45f)};

/* The arrow with a small box beside its tail: a plus to copy, a bent arrow to link. */
static const float cursor_arrow[] = {1,     1,     1,     19,   5.2f, 15,    8.2f,
                                     21.8f, 10.8f, 20.7f, 7.9f, 14,   13.3f, 14};
static const float cursor_bend_head[] = {21.5f, 21, 18.5f, 18.5f, 18.5f, 23.5f};
#define CURSOR_ARROW_BOX                                                               \
  CURSOR_POLY(CURSOR_BLACK, 1, cursor_arrow),                                          \
      CURSOR_POLY(CURSOR_WHITE, 0, cursor_arrow),                                      \
      CURSOR_RECT(CURSOR_BLACK, 1, 13.5f, 17.5f, 22.5f, 26.5f),                        \
      CURSOR_RECT(CURSOR_WHITE, 0, 13.5f, 17.5f, 22.5f, 26.5f)
static const CursorShape cursor_copy[] = {
    CURSOR_ARROW_BOX, CURSOR_RECT(CURSOR_BLACK, 0, 15.5f, 21.25f, 20.5f, 22.75f),
    CURSOR_RECT(CURSOR_BLACK, 0, 17.25f, 19.5f, 18.75f, 24.5f)};
static const CursorShape cursor_alias[] = {
    CURSOR_ARROW_BOX, CURSOR_STROKE(CURSOR_BLACK, 0, 16.5f, 24.5f, 16.5f, 21, .75f),
    CURSOR_STROKE(CURSOR_BLACK, 0, 16.5f, 21, 19, 21, .75f),
    CURSOR_POLY(CURSOR_BLACK, 0, cursor_bend_head)};

/* The picture Ziran draws for KIND, or NULL where Windows has a pointer of its own. */
static const CursorPicture *cursor_picture(int kind) {
  static const CursorPicture col = CURSOR_PICTURE(16, 16, cursor_split, 0),
                             row = CURSOR_PICTURE(16, 16, cursor_split, 1),
                             vertical = CURSOR_PICTURE(16, 16, cursor_beam, 0),
                             cell = CURSOR_PICTURE(16, 16, cursor_cell, 0),
                             zoom_in = CURSOR_PICTURE(13, 13, cursor_zoom_in, 0),
                             zoom_out = CURSOR_PICTURE(13, 13, cursor_zoom_out, 0),
                             grab = CURSOR_PICTURE(15, 15, cursor_grab, 0),
                             grabbing = CURSOR_PICTURE(15, 15, cursor_grabbing, 0),
                             copy = CURSOR_PICTURE(1, 1, cursor_copy, 0),
                             alias = CURSOR_PICTURE(1, 1, cursor_alias, 0);
  switch (kind) {
  case CURSOR_COL_RESIZE:
    return &col;
  case CURSOR_ROW_RESIZE:
    return &row;
  case CURSOR_VERTICAL_TEXT:
    return &vertical;
  case CURSOR_CELL:
    return &cell;
  case CURSOR_ZOOM_IN:
    return &zoom_in;
  case CURSOR_ZOOM_OUT:
    return &zoom_out;
  case CURSOR_GRAB:
    return &grab;
  case CURSOR_GRABBING:
    return &grabbing;
  case CURSOR_COPY:
    return &copy;
  case CURSOR_ALIAS:
    return &alias;
  default:
    return NULL;
  }
}

/* The system pointer Chrome uses for KIND, NULL for none at all. A kind with a picture
 * above has IDC_ARROW here, for when the picture cannot be made. */
static const void *cursor_system(int kind) {
  static const void *const shapes[CURSOR_KINDS] = {
      [CURSOR_AUTO] = IDC_ARROW,           [CURSOR_POINTER] = IDC_HAND,
      [CURSOR_TEXT] = IDC_IBEAM,           [CURSOR_COL_RESIZE] = IDC_ARROW,
      [CURSOR_NOT_ALLOWED] = IDC_NO,       [CURSOR_NONE] = NULL,
      [CURSOR_CONTEXT_MENU] = IDC_ARROW,   [CURSOR_HELP] = IDC_HELP,
      [CURSOR_PROGRESS] = IDC_APPSTARTING, [CURSOR_WAIT] = IDC_WAIT,
      [CURSOR_CELL] = IDC_ARROW,           [CURSOR_CROSSHAIR] = IDC_CROSS,
      [CURSOR_VERTICAL_TEXT] = IDC_ARROW,  [CURSOR_ALIAS] = IDC_ARROW,
      [CURSOR_COPY] = IDC_ARROW,           [CURSOR_MOVE] = IDC_SIZEALL,
      [CURSOR_NO_DROP] = IDC_NO,           [CURSOR_GRAB] = IDC_ARROW,
      [CURSOR_GRABBING] = IDC_ARROW,       [CURSOR_E_RESIZE] = IDC_SIZEWE,
      [CURSOR_N_RESIZE] = IDC_SIZENS,      [CURSOR_NE_RESIZE] = IDC_SIZENESW,
      [CURSOR_NW_RESIZE] = IDC_SIZENWSE,   [CURSOR_S_RESIZE] = IDC_SIZENS,
      [CURSOR_SE_RESIZE] = IDC_SIZENWSE,   [CURSOR_SW_RESIZE] = IDC_SIZENESW,
      [CURSOR_W_RESIZE] = IDC_SIZEWE,      [CURSOR_EW_RESIZE] = IDC_SIZEWE,
      [CURSOR_NS_RESIZE] = IDC_SIZENS,     [CURSOR_NESW_RESIZE] = IDC_SIZENESW,
      [CURSOR_NWSE_RESIZE] = IDC_SIZENWSE, [CURSOR_ROW_RESIZE] = IDC_ARROW,
      [CURSOR_ALL_SCROLL] = IDC_SIZEALL,   [CURSOR_ZOOM_IN] = IDC_ARROW,
      [CURSOR_ZOOM_OUT] = IDC_ARROW};
  return kind >= 0 && kind < CURSOR_KINDS ? shapes[kind] : IDC_ARROW;
}

/* ---- drawing ---- */

static float cursor_segment_distance(float u, float v, float x0, float y0, float x1,
                                     float y1) {
  const float dx = x1 - x0, dy = y1 - y0, length = dx * dx + dy * dy;
  float t = length > 0 ? ((u - x0) * dx + (v - y0) * dy) / length : 0;
  t = t < 0 ? 0 : t > 1 ? 1 : t;
  return hypotf(u - x0 - t * dx, v - y0 - t * dy);
}

static int cursor_covers(const CursorShape *s, float u, float v) {
  if (s->kind == CURSOR_BOX) {
    const float dx = fmaxf(fmaxf(s->x0 - u, u - s->x1), 0);
    const float dy = fmaxf(fmaxf(s->y0 - v, v - s->y1), 0);
    return dx * dx + dy * dy <= s->grow * s->grow;
  }
  if (s->kind == CURSOR_LINE) {
    return cursor_segment_distance(u, v, s->x0, s->y0, s->x1, s->y1) <= s->r + s->grow;
  }
  int inside = 0;
  float nearest = INFINITY;
  for (int i = 0, j = s->count - 1; i < s->count; j = i++) {
    const float xi = s->points[2 * i], yi = s->points[2 * i + 1];
    const float xj = s->points[2 * j], yj = s->points[2 * j + 1];
    if ((yi > v) != (yj > v) && u < xj + (v - yj) * (xi - xj) / (yi - yj)) {
      inside = !inside;
    }
    nearest = fminf(nearest, cursor_segment_distance(u, v, xi, yi, xj, yj));
  }
  return inside || nearest <= s->grow;
}

/* Paints PICTURE into SIZE by SIZE pixels of OUT, ARGB with straight alpha, as the
 * colors of an icon are. Each pixel averages CURSOR_SAMPLES squared samples. */
static void cursor_paint(const CursorPicture *picture, int size, uint32_t *out) {
  const float unit = (float)CURSOR_GRID / size;
  for (int y = 0; y < size; y++) {
    for (int x = 0; x < size; x++) {
      int inked = 0, white = 0;
      for (int sy = 0; sy < CURSOR_SAMPLES; sy++) {
        for (int sx = 0; sx < CURSOR_SAMPLES; sx++) {
          float u = (x + (sx + .5f) / CURSOR_SAMPLES) * unit;
          float v = (y + (sy + .5f) / CURSOR_SAMPLES) * unit;
          if (picture->turned) {
            const float swap = u;
            u = v;
            v = swap;
          }
          int ink = -1;
          for (int i = 0; i < picture->count; i++) {
            if (cursor_covers(&picture->shapes[i], u, v)) {
              ink = picture->shapes[i].ink;
            }
          }
          inked += ink >= 0;
          white += ink == CURSOR_WHITE;
        }
      }
      const uint32_t alpha =
          (uint32_t)(inked * 255 / (CURSOR_SAMPLES * CURSOR_SAMPLES));
      const uint32_t gray = inked ? (uint32_t)(white * 255 / inked) : 0;
      out[(size_t)y * size + x] = alpha << 24 | gray << 16 | gray << 8 | gray;
    }
  }
}

/* Where the hot spot of PICTURE falls among SIZE pixels. */
static void cursor_hot_spot(const CursorPicture *picture, int size, int *x, int *y) {
  const float scale = (float)size / CURSOR_GRID;
  *x = (int)((picture->turned ? picture->hot_y : picture->hot_x) * scale);
  *y = (int)((picture->turned ? picture->hot_x : picture->hot_y) * scale);
  *x = *x >= size ? size - 1 : *x;
  *y = *y >= size ? size - 1 : *y;
}

static HCURSOR cursor_create(const CursorPicture *picture, int size) {
  BITMAPV5HEADER header = {.bV5Size = sizeof header,
                           .bV5Width = size,
                           .bV5Height = -size,
                           .bV5Planes = 1,
                           .bV5BitCount = 32,
                           .bV5Compression = BI_BITFIELDS,
                           .bV5RedMask = 0x00ff0000,
                           .bV5GreenMask = 0x0000ff00,
                           .bV5BlueMask = 0x000000ff,
                           .bV5AlphaMask = 0xff000000};
  void *bits = NULL;
  HDC screen = GetDC(NULL);
  HBITMAP color =
      CreateDIBSection(screen, (BITMAPINFO *)&header, DIB_RGB_COLORS, &bits, NULL, 0);
  ReleaseDC(NULL, screen);
  /* The alpha of the colors decides; the mask only has to exist. */
  void *clear = calloc((size_t)(size + 15) / 16 * 2, (size_t)size);
  HBITMAP mask = clear ? CreateBitmap(size, size, 1, 1, clear) : NULL;
  free(clear);
  HCURSOR cursor = NULL;
  if (color && mask && bits) {
    cursor_paint(picture, size, bits);
    GdiFlush();
    int x, y;
    cursor_hot_spot(picture, size, &x, &y);
    ICONINFO info = {.fIcon = FALSE,
                     .xHotspot = (DWORD)x,
                     .yHotspot = (DWORD)y,
                     .hbmMask = mask,
                     .hbmColor = color};
    cursor = CreateIconIndirect(&info);
  }
  if (color) {
    DeleteObject(color);
  }
  if (mask) {
    DeleteObject(mask);
  }
  return cursor;
}

/* The pointer for the CSS cursor KIND on a display of DPI. Drawn ones are kept until
 * the size of a system pointer changes with the DPI. */
static HCURSOR windows_cursor(int kind, unsigned dpi) {
  static struct {
    int size;
    HCURSOR made[CURSOR_KINDS];
  } drawn;

  kind = kind >= 0 && kind < CURSOR_KINDS ? kind : CURSOR_AUTO;
  const CursorPicture *picture = cursor_picture(kind);
  if (picture) {
    int size = GetSystemMetricsForDpi(SM_CXCURSOR, dpi);
    size = size < 16 ? 16 : size > 256 ? 256 : size;
    if (size != drawn.size) {
      for (int i = 0; i < CURSOR_KINDS; i++) {
        if (drawn.made[i]) {
          DestroyCursor(drawn.made[i]);
          drawn.made[i] = NULL;
        }
      }
      drawn.size = size;
    }
    if (!drawn.made[kind]) {
      drawn.made[kind] = cursor_create(picture, size);
    }
    if (drawn.made[kind]) {
      return drawn.made[kind];
    }
  }
  const void *shape = cursor_system(kind);
  return shape ? LoadCursorW(NULL, (LPCWSTR)shape) : NULL;
}

#endif
