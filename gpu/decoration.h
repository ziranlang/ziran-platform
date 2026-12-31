#ifndef GPU_DECORATION_H
#define GPU_DECORATION_H
#include "../../ui/decoration.h"
#include "scene.h"

typedef struct {
  GpuBuilder *builder;
  const AppText *text;
} GpuDecoration;

static inline int gpu_decoration_part(void *user, float x, float y, float w, float h) {
  const GpuDecoration *line = user;
  const AppText *text = line->text;
  if (text->clip_w > 0) {
    float bottom = fminf(y + h, (float)(text->clip_y + text->clip_h));
    y = fmaxf(y, (float)text->clip_y);
    h = bottom - y;
  }
  return h <= 0 || gpu_builder_line(line->builder, x, y, w, h, text->decoration_color);
}

/* A line of TEXT with another style than solid. */
static inline int gpu_decoration_line(GpuBuilder *b, const AppText *text, float y,
                                      float width) {
  GpuDecoration line = {b, text};
  float from = text->clip_w > 0 ? (float)text->clip_x : -INFINITY,
        to = text->clip_w > 0 ? (float)(text->clip_x + text->clip_w) : INFINITY;
  return decoration_line(text->decoration, (float)text->x, y, width, from, to,
                         gpu_decoration_part, &line);
}

/* Metrics and offsets are in layout units. Native fonts use integer division for
 * the strike position. Snap solid lines on providers that align them to device pixels.
 */
static inline int gpu_text_decoration(GpuBuilder *b, const AppText *text, float ascent,
                                      float descent, float width, int snap,
                                      float strike) {
  float baseline = text->y + ascent;
  const unsigned kinds[] = {DECORATION_UNDERLINE, DECORATION_LINE_THROUGH,
                            DECORATION_OVERLINE};
  const float lines[] = {text->underline_offset_set ? baseline + text->underline_offset
                                                    : baseline + descent / 2 + 1,
                         strike, (float)text->y};
  for (int i = 0; i < 3; i++) {
    if (!(text->decoration & kinds[i])) {
      continue;
    }
    if (text->decoration & DECORATION_STYLES) {
      if (!gpu_decoration_line(b, text, floorf(lines[i]), width)) {
        return 0;
      }
      continue;
    }
    AppClip line = {text->x, (int)floorf(lines[i]), (int)ceilf(width), 1};
    if (text->clip_w > 0) {
      line = app_clip_intersect(
          line, (AppClip){text->clip_x, text->clip_y, text->clip_w, text->clip_h});
    }
    if (line.w > 0 && line.h > 0 &&
        !(snap ? gpu_builder_line(b, line.x, line.y, line.w, line.h,
                                  text->decoration_color)
               : gpu_builder_rect(b, line.x, line.y, line.w, line.h, 0, 0,
                                  text->decoration_color, 0))) {
      return 0;
    }
  }
  return 1;
}
#endif
