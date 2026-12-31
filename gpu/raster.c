/* The scene's compositor on the CPU. It computes what renderer.c's general and
 * simple fragment programs compute, for the same pixels, and blends as its blend
 * state does, so the two agree to a step or two of rounding (tests/gpu_raster_test.c
 * holds them to that). Clip settling and damage follow renderer.c as well; a frame
 * here keeps its last contents, as a buffer of age 1 does there, until
 * gpu_raster_release drops it. */
#include "effect_cpu.h"
#include "raster.h"
#include "internal.h"
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  uint64_t key;
  size_t index;
} Key;

typedef struct {
  uint32_t *pixels;
  int w, h;
} Layer;

/* What a quad draws wherever it stands, for finding the quads that a scroll only
 * moved: see plan_shift(). */
typedef struct {
  uint64_t shape;          /* its look, measured down from its top */
  int clip_at, clip_count; /* its batch's clips in GpuRaster.clips */
  int flags;               /* FORM_LAYER, FORM_COVER */
  int64_t top;             /* its top on draw_quad()'s 1/256 pixel grid */
  float area[4]; /* what it may paint: bounds within the clips, or its group */
  float band[2]; /* for FORM_COVER, the heights where it looks the same */
} Form;

enum { FORM_LAYER = 1, FORM_COVER = 2 };

/* Textures whose rows are remembered as alike or not. */
enum { STEADY = 16 };

/* Pixel rectangles left, top, right and bottom that a shifted frame draws again. */
enum { SPOTS = 12 };

typedef struct {
  int rect[SPOTS][4];
  int count;
} Spots;

struct GpuRaster {
  uint64_t drawn_id;
  int output_w, output_h;
  uint32_t *frame;
  int frame_w, frame_h;
  Layer layers[GPU_MAX_GROUPS];
  GpuQuad *previous;
  size_t previous_count, previous_capacity;
  Key *keys;
  size_t keys_capacity;
  size_t *match;
  size_t match_capacity;
  int previous_valid, previous_w, previous_h;
  float previous_background[4], previous_span[2], previous_gamma[4];
  int damaged, damage[4];
  /* The quads of the last scene and of the one being drawn, as plan_shift() sees
   * them, with the clips of their batches. */
  Form *forms, *previous_forms;
  size_t forms_capacity, previous_forms_capacity, forms_count, previous_forms_count;
  GpuClip *clips, *previous_clips;
  size_t clips_capacity, previous_clips_capacity;
  int *pair;
  size_t pair_capacity;
  int shift; /* pixels the last draw moved the frame down by, 0 when it did not */
  uint64_t steady_id[STEADY];
  int steady_rows[STEADY][2], steady[STEADY], steady_next;
  char error[256];
};

/* A byte as the GPU reads a normalized channel. */
static inline float unit(unsigned char value) {
  return value / 255.f;
}

static int fail(GpuRaster *r, const char *s) {
  snprintf(r->error, sizeof r->error, "%s", s);
  return -1;
}

static inline int byte(float v) {
  return v <= 0 ? 0 : v >= 1 ? 255 : (int)(v * 255 + .5f);
}

static inline uint32_t pack(float r, float g, float b, float a) {
  return (uint32_t)byte(a) << 24 | (uint32_t)byte(r) << 16 | (uint32_t)byte(g) << 8 |
         (uint32_t)byte(b);
}

/* ---- What the batches may touch (renderer.c's settle_clips) ------------------- */

typedef struct {
  int keep[GPU_MAX_CLIPS], count; /* clips left to the per-pixel program */
  int area[4];                    /* left, top, right and bottom pixel */
  int cut;                        /* AREA does the other clips' work */
  int plain;                      /* the simple program draws the batch */
} Clipping;

static int clean_edge(float edge, float first, float *at) {
  *at = edge <= first + .001f ? first : roundf(edge);
  return edge <= first + .001f || fabsf(edge - *at) < .001f;
}

static void settle_clips(const GpuScene *s, const GpuBatch *b, float sx, float sy,
                         int w, int h, Clipping *out) {
  float see[4] = {fmaxf(0, ceilf(b->extent[0] * sx - .5f)),
                  fmaxf(0, ceilf(b->extent[1] * sy - .5f)),
                  fminf((float)w, floorf(b->extent[2] * sx + .5f)),
                  fminf((float)h, floorf(b->extent[3] * sy + .5f))};
  float area[4] = {see[0], see[1], see[2], see[3]};
  out->count = 0;
  for (int i = 0; i < b->clip_count; i++) {
    const GpuClip *c = &b->clips[i];
    const float *m = c->inverse;
    if (m[1] != 0 || m[2] != 0 || !(m[0] > 0 && m[3] > 0)) {
      out->keep[out->count++] = i;
      continue;
    }
    float edge[4] = {(c->box[0] - m[4]) / m[0] * sx, (c->box[1] - m[5]) / m[3] * sy,
                     (c->box[0] + c->box[2] - m[4]) / m[0] * sx,
                     (c->box[1] + c->box[3] - m[5]) / m[3] * sy};
    float rx = c->radius / m[0] * sx, ry = c->radius / m[3] * sy;
    int across = edge[0] <= see[0] && edge[2] >= see[2];
    int down = edge[1] <= see[1] && edge[3] >= see[3];
    int plain = c->kind < 1.5f && c->box[2] > 0 && c->box[3] > 0;
    float at[4];
    if (c->radius > 0) {
      plain &= across && down &&
               ((edge[0] + rx <= see[0] && edge[2] - rx >= see[2]) ||
                (edge[1] + ry <= see[1] && edge[3] - ry >= see[3]));
    }
    plain &= clean_edge(edge[0], see[0], &at[0]) & clean_edge(edge[1], see[1], &at[1]) &
             clean_edge(-edge[2], -see[2], &at[2]) &
             clean_edge(-edge[3], -see[3], &at[3]);
    if (!plain) {
      out->keep[out->count++] = i;
      at[0] = floorf(edge[0] - 1);
      at[1] = floorf(edge[1] - 1);
      at[2] = floorf(-edge[2] - 1);
      at[3] = floorf(-edge[3] - 1);
    }
    area[0] = fmaxf(area[0], at[0]);
    area[1] = fmaxf(area[1], at[1]);
    area[2] = fminf(area[2], -at[2]);
    area[3] = fminf(area[3], -at[3]);
  }
  out->cut = memcmp(area, see, sizeof area) != 0;
  for (int k = 0; k < 4; k++) {
    out->area[k] = (int)area[k];
  }
  out->plain = b->simple && !out->count;
  for (int v = b->first; out->plain && b->clip_count && v < b->first + b->count;
       v += 6) {
    const float *q = s->quads[v / 6].bounds;
    float at;
    out->plain =
        clean_edge(q[0] * sx, see[0], &at) && clean_edge(q[1] * sy, see[1], &at) &&
        clean_edge(-q[2] * sx, -see[2], &at) && clean_edge(-q[3] * sy, -see[3], &at);
  }
}

/* ---- The fragment program -------------------------------------------------------- */

typedef struct {
  uint32_t *px; /* the target, W pixels a row */
  int w, h;
  int area[4]; /* left, top, right and bottom: the pixels the batch may touch */
  float sx, sy;
  const float *gamma;
  int simple;
  const GpuClip *clips[GPU_MAX_CLIPS];
  int clip_count;
  const unsigned char *tex; /* NULL, the scene's pixels or a layer's words */
  int tw, th, tbytes, layer;
  /* Text coverage by byte for the last tint and contrast. */
  float lut_key[6], lut[4][256];
  int lut_ready;
} Pass;

typedef struct {
  const GpuVertex *v;
  /* Pixel centre X, Y to local and texture coordinates: o + x * X + y * Y. */
  float lo[2], lx[2], ly[2], uo[2], ux[2], uy[2];
  int kind; /* 0 colour, 1 colour texture, 2 mask, 3 text */
  float r, inner[4], r2;
  int hole;
  float sweep, cw, sw, ch, sh;
  float k, f[4];
} Quad;

/* Signed distance to a rounded box. */
static inline float box_distance(float px, float py, const float *b, float r) {
  float qx = fabsf(px - b[0] - b[2] * .5f) - b[2] * .5f + r;
  float qy = fabsf(py - b[1] - b[3] * .5f) - b[3] * .5f + r;
  float mx = fmaxf(qx, 0), my = fmaxf(qy, 0);
  return sqrtf(mx * mx + my * my) + fminf(fmaxf(qx, qy), 0) - r;
}

/* The shader's coverage(): AA is the length of the distance's change per pixel. */
static inline float coverage(float d, float aa) {
  float c = .5f - d / fmaxf(aa, .001f);
  return c < 0 ? 0 : c > 1 ? 1 : c;
}

/* The distances whose coverage the program takes at local point PX, PY: the box's,
 * then its border's hole and the ring's sweep where the quad has them. */
static int distances(const Quad *q, float px, float py, float *d) {
  const float *b = q->v->box;
  int n = 0;
  d[n++] = box_distance(px, py, b, q->r);
  if (q->hole) {
    d[n++] = box_distance(px, py, q->inner, q->r2);
  }
  if (q->sweep > 0) {
    float vx = px - b[0] - b[2] * .5f, vy = py - b[1] - b[3] * .5f;
    float e = -vx * q->cw - vy * q->sw, m = vx * q->sh - vy * q->ch;
    d[n++] = q->sweep > 3.14159265f ? -fmaxf(fmaxf(vx, e), m) : -fminf(fminf(vx, e), m);
  }
  return n;
}

static inline int distances_at(const Quad *q, int x, int y, float *d) {
  float X = x + .5f, Y = y + .5f;
  return distances(q, q->lo[0] + q->lx[0] * X + q->ly[0] * Y,
                   q->lo[1] + q->lx[1] * X + q->ly[1] * Y, d);
}

/* The shader's boxCoverage(): AA is the box's own unit gradient at local point PX, PY
 * carried through the change of the position per pixel, the same on every GL. */
static float box_cover(const float *dx, const float *dy, float px, float py,
                       const float *b, float r) {
  float vx = px - b[0] - b[2] * .5f, vy = py - b[1] - b[3] * .5f;
  float qx = fabsf(vx) - b[2] * .5f + r, qy = fabsf(vy) - b[3] * .5f + r;
  /* Outside the arc quadrant the nearest edge is straight. A corner
   * clip covers most of its box this way, with an axis-aligned normal. */
  if (qx <= 0 || qy <= 0) {
    int axis = qx > qy ? 0 : 1;
    float aa = dy[axis] == 0   ? fabsf(dx[axis])
               : dx[axis] == 0 ? fabsf(dy[axis])
                               : hypotf(dx[axis], dy[axis]);
    return coverage((axis ? qy : qx) - r, aa);
  }
  /* Preserve subpixel differences when the distance to the arc center
   * nearly equals the radius. */
  double l = sqrt((double)qx * qx + (double)qy * qy);
  float gx = (float)((vx < 0 ? -qx : qx) / l);
  float gy = (float)((vy < 0 ? -qy : qy) / l);
  float aa = hypotf(gx * dx[0] + gy * dx[1], gx * dy[0] + gy * dy[1]);
  return coverage((float)(l - r), aa);
}

/* The quad's own shape at pixel X, Y. Box and border hole as box_cover(); the ring's
 * sweep takes the change of its distance from the 2 x 2 pixels the GPU shades
 * together, so this does too. */
static float shape_cover(const Pass *p, const Quad *q, int x, int y) {
  float X = x + .5f, Y = y + .5f;
  float px = q->lo[0] + q->lx[0] * X + q->ly[0] * Y;
  float py = q->lo[1] + q->lx[1] * X + q->ly[1] * Y;
  float cover = box_cover(q->lx, q->ly, px, py, q->v->box, q->r);
  if (q->hole) {
    cover *= 1 - box_cover(q->lx, q->ly, px, py, q->inner, q->r2);
  }
  if (q->sweep > 0) {
    float d[3], h0[3], h1[3], v1[3];
    int n = distances_at(q, x, y, d) - 1;
    /* Coarse derivatives, as ANGLE's Direct3D 11 takes them: one per 2 x 2 pixels,
     * from its first pixel, whose pairs of rows count from the bottom as GL's do. */
    int x0 = x & ~1, first = p->h - 1 - ((p->h - 1 - y) & ~1);
    distances_at(q, x0, first, h0);
    distances_at(q, x0 + 1, first, h1);
    distances_at(q, x0, first - 1, v1);
    cover *= coverage(d[n], hypotf(h1[n] - h0[n], v1[n] - h0[n]));
  }
  return cover;
}

/* Intersect two spans per row of upright rounded clips. The inner span
 * is fully covered. Outside the outer span every pixel is transparent.
 * Only the band between them needs the exact projected gradient. */
static void clipped_run(const Pass *p, float yc, int *start, int *end, int *x0,
                        int *x1) {
  float left = *start, right = *end, visible_left = *x0, visible_right = *x1;
  *end = *start;
  for (int i = 0; i < p->clip_count; i++) {
    const GpuClip *c = p->clips[i];
    const float *m = c->inverse, *b = c->box;
    if (c->kind > 1.5f || m[1] || m[2] || !(m[0] > 0 && m[3] > 0)) {
      return;
    }
    float margin = fmaxf(.001f, fmaxf(m[0] / p->sx, m[3] / p->sy));
    /* Allow for cancellation when a large translation puts a small box
     * on screen, including the radius subtraction in box_cover. */
    margin += 8 * FLT_EPSILON * (fabsf(m[4]) + fabsf(b[0]) + b[2] + c->radius);
    float y = m[3] * (yc / p->sy) + m[5];
    float depth = b[3] * .5f - fabsf(y - b[1] - b[3] * .5f);
    if (depth < margin) {
      return;
    }
    float inset = margin;
    if (depth < c->radius) {
      /* In local space the normal is a unit vector, so its projected
       * length cannot exceed the larger axis scale. Shrinking and growing
       * the radius by that bound brackets the antialiasing ramp. */
      double r = c->radius, dy = r - depth;
      double inner = r - margin, outer = r + margin;
      inset = (float)(r - sqrt((inner - dy) * (inner + dy)));
      float cut = (float)(r - sqrt((outer - dy) * (outer + dy)));
      visible_left = fmaxf(visible_left, (b[0] + cut - m[4]) / m[0] * p->sx);
      visible_right = fminf(visible_right, (b[0] + b[2] - cut - m[4]) / m[0] * p->sx);
    }
    left = fmaxf(left, (b[0] + inset - m[4]) / m[0] * p->sx);
    right = fminf(right, (b[0] + b[2] - inset - m[4]) / m[0] * p->sx);
    if (left >= right) {
      return;
    }
  }
  *x0 = (int)floorf(visible_left);
  *x1 = (int)ceilf(visible_right);
  *start = (int)ceilf(left);
  *end = (int)floorf(right);
}

/* Project each clip's gradient into physical pixels, as in fragment_source. */
static float clip_cover(const Pass *p, float X, float Y) {
  float cover = 1, x = X / p->sx, y = Y / p->sy;
  for (int i = 0; i < p->clip_count; i++) {
    const GpuClip *c = p->clips[i];
    const float *m = c->inverse;
    if (c->box[2] <= 0 || c->box[3] <= 0) {
      cover = 0;
    }
    float px = m[0] * x + m[2] * y + m[4], py = m[1] * x + m[3] * y + m[5];
    float dx[2] = {m[0] / p->sx, m[1] / p->sx}, dy[2] = {m[2] / p->sy, m[3] / p->sy};
    if (c->kind > 1.5f) {
      float ex = fmaxf(c->box[2], 1e-6f), ey = fmaxf(c->box[3], 1e-6f);
      float qx = (px - c->box[0] - ex * .5f) / (ex * .5f);
      float qy = (py - c->box[1] - ey * .5f) / (ey * .5f);
      float length = hypotf(qx, qy);
      if (length > 0) {
        float gx = 2 * qx / (length * ex), gy = 2 * qy / (length * ey);
        float aa = hypotf(gx * dx[0] + gy * dx[1], gx * dy[0] + gy * dy[1]);
        cover = fminf(cover, coverage(length - 1, aa));
      }
    } else {
      cover = fminf(cover, box_cover(dx, dy, px, py, c->box, c->radius));
    }
  }
  return cover;
}

/* One texel as the GPU reads it: red, green, blue and alpha. */
static inline void texel(const Pass *p, int x, int y, float *o) {
  x = x < 0 ? 0 : x >= p->tw ? p->tw - 1 : x;
  y = y < 0 ? 0 : y >= p->th ? p->th - 1 : y;
  if (p->layer) {
    uint32_t w = ((const uint32_t *)p->tex)[(size_t)y * p->tw + x];
    o[0] = unit(w >> 16 & 255), o[1] = unit(w >> 8 & 255), o[2] = unit(w & 255);
    o[3] = unit(w >> 24);
  } else if (p->tbytes == 1) {
    o[0] = unit(p->tex[(size_t)y * p->tw + x]), o[1] = o[2] = 0, o[3] = 1;
  } else {
    const unsigned char *t = p->tex + ((size_t)y * p->tw + x) * 4;
    o[0] = unit(t[0]), o[1] = unit(t[1]), o[2] = unit(t[2]), o[3] = unit(t[3]);
  }
}

/* GL_LINEAR with GL_CLAMP_TO_EDGE. A layer was drawn bottom row first. */
static void sample(const Pass *p, float u, float v, float *o) {
  if (p->layer) {
    v = 1 - v;
  }
  float x = u * p->tw - .5f, y = v * p->th - .5f;
  float fx = floorf(x), fy = floorf(y), ax = x - fx, ay = y - fy;
  int x0 = (int)fx, y0 = (int)fy;
  float a[4], b[4], c[4], d[4];
  texel(p, x0, y0, a);
  texel(p, x0 + 1, y0, b);
  texel(p, x0, y0 + 1, c);
  texel(p, x0 + 1, y0 + 1, d);
  for (int i = 0; i < 4; i++) {
    float top = a[i] + (b[i] - a[i]) * ax, bottom = c[i] + (d[i] - c[i]) * ax;
    o[i] = top + (bottom - top) * ay;
  }
}

/* textCover() of the shader for channel I of quad Q. */
static inline float text_cover(const Pass *p, const Quad *q, float a, int i) {
  const float *g = p->gamma;
  a = a * (q->k + 1) / (a * q->k + 1);
  float f = q->f[i];
  return a + a * (1 - a) * ((g[0] * f + g[1]) * a + g[2] * f + g[3]);
}

static void text_table(Pass *p, const Quad *q) {
  const float *t = q->v->color;
  float key[6] = {t[0], t[1], t[2], t[3], q->v->params[2], 0};
  if (p->lut_ready && !memcmp(key, p->lut_key, sizeof key)) {
    return;
  }
  for (int i = 0; i < 4; i++) {
    for (int k = 0; k < 256; k++) {
      p->lut[i][k] = text_cover(p, q, unit(k), i);
    }
  }
  memcpy(p->lut_key, key, sizeof key);
  p->lut_ready = 1;
}

/* Blends one fragment of quad Q whose coverage is COVER and texel S (NULL: none). */
static inline void fragment(const Pass *p, const Quad *q, uint32_t *d, float cover,
                            const float *s, const float *m) {
  const float *t = q->v->color;
  uint32_t w = *d;
  float dr = unit(w >> 16 & 255), dg = unit(w >> 8 & 255), db = unit(w & 255),
        da = unit(w >> 24);
  if (q->kind == 3) {
    float k[4];
    if (m) {
      memcpy(k, m, sizeof k);
    } else {
      for (int i = 0; i < 4; i++) {
        k[i] = text_cover(p, q, s[i], i);
      }
    }
    float c[4];
    for (int i = 0; i < 4; i++) {
      c[i] = fminf(1, fmaxf(0, t[i] * k[i] * cover));
      k[i] = fminf(1, fmaxf(0, k[i] * t[3] * cover));
    }
    *d = pack(c[0] + dr * (1 - k[0]), c[1] + dg * (1 - k[1]), c[2] + db * (1 - k[2]),
              c[3] + da * (1 - k[3]));
    return;
  }
  float c[4] = {t[0], t[1], t[2], t[3]};
  if (q->kind == 2) {
    for (int i = 0; i < 4; i++) {
      c[i] *= s[0];
    }
  } else if (q->kind == 1) {
    for (int i = 0; i < 4; i++) {
      c[i] *= s[i];
    }
  }
  for (int i = 0; i < 4; i++) {
    c[i] = fminf(1, fmaxf(0, c[i] * cover));
  }
  float inv = 1 - c[3];
  *d = pack(c[0] + dr * inv, c[1] + dg * inv, c[2] + db * inv, c[3] + da * inv);
}

/* A translucent solid span has one premultiplied source. Compute all four
   destination channels together in memory order (BGRA). Keep division and
   rounding in the same order as unit(), fragment() and byte(). */
static void blend_solid(const Pass *p, const Quad *q, uint32_t *row, int count,
                        float cover) {
#if defined(__x86_64__) && defined(__GNUC__) && defined(__SSE2__)
  if (count >= 4) {
    typedef float Channels __attribute__((vector_size(16)));
    const float *t = q->v->color;
    Channels color = {t[2], t[1], t[0], t[3]};
    for (int i = 0; i < 4; i++) {
      color[i] = fminf(1, fmaxf(0, color[i] * cover));
    }
    float k = 1 - color[3];
    Channels inv = {k, k, k, k}, scale = {255, 255, 255, 255},
             half = {.5f, .5f, .5f, .5f};
    for (int i = 0; i < count; i++) {
      __asm__("movd %0, %%xmm0\n\tpxor %%xmm1, %%xmm1\n\t"
              "punpcklbw %%xmm1, %%xmm0\n\tpunpcklwd %%xmm1, %%xmm0\n\t"
              "cvtdq2ps %%xmm0, %%xmm0\n\tdivps %1, %%xmm0\n\t"
              "mulps %2, %%xmm0\n\taddps %3, %%xmm0\n\t"
              "mulps %1, %%xmm0\n\taddps %4, %%xmm0\n\t"
              "cvttps2dq %%xmm0, %%xmm0\n\tpackssdw %%xmm0, %%xmm0\n\t"
              "packuswb %%xmm0, %%xmm0\n\tmovd %%xmm0, %0"
              : "+m"(row[i])
              : "x"(scale), "x"(inv), "x"(color), "x"(half)
              : "xmm0", "xmm1");
    }
    return;
  }
#endif
  for (int i = 0; i < count; i++) {
    fragment(p, q, row + i, cover, NULL, NULL);
  }
}

static int setup(const Pass *p, const GpuVertex *v, Quad *q) {
  const GpuVertex *v1 = v + 1, *v2 = v + 2;
  float q0[2] = {v->position[0] * p->sx, v->position[1] * p->sy};
  float e1[2] = {v1->position[0] * p->sx - q0[0], v1->position[1] * p->sy - q0[1]};
  float e2[2] = {v2->position[0] * p->sx - q0[0], v2->position[1] * p->sy - q0[1]};
  float det = e1[0] * e2[1] - e1[1] * e2[0];
  if (!(fabsf(det) > 1e-12f)) {
    return 0;
  }
  float ax = e2[1] / det, ay = -e2[0] / det, bx = -e1[1] / det, by = e1[0] / det;
  for (int i = 0; i < 2; i++) {
    float l1 = v1->local[i] - v->local[i], l2 = v2->local[i] - v->local[i];
    q->lx[i] = ax * l1 + bx * l2;
    q->ly[i] = ay * l1 + by * l2;
    q->lo[i] = v->local[i] - q->lx[i] * q0[0] - q->ly[i] * q0[1];
    float u1 = v1->uv[i] - v->uv[i], u2 = v2->uv[i] - v->uv[i];
    q->ux[i] = ax * u1 + bx * u2;
    q->uy[i] = ay * u1 + by * u2;
    q->uo[i] = v->uv[i] - q->ux[i] * q0[0] - q->uy[i] * q0[1];
  }
  q->v = v;
  float z = v->params[2];
  q->kind = z >= 3 ? 3 : z > 1.5f ? 2 : z > .5f ? 1 : 0;
  if (q->kind && !p->tex) {
    return 0; /* GL samples texture 0: nothing the scene asks for */
  }
  q->r = v->params[0];
  float border = v->params[1];
  q->hole = 0;
  if (border > 0) {
    q->inner[0] = v->box[0] + border;
    q->inner[1] = v->box[1] + border;
    q->inner[2] = v->box[2] - 2 * border;
    q->inner[3] = v->box[3] - 2 * border;
    q->hole = q->inner[2] > 0 && q->inner[3] > 0;
    q->r2 = fmaxf(0, q->r - border);
  }
  q->sweep = v->params[3];
  if (q->sweep > 0) {
    q->cw = cosf(q->sweep);
    q->sw = sinf(q->sweep);
    q->ch = cosf(q->sweep * .5f);
    q->sh = sinf(q->sweep * .5f);
  }
  if (q->kind == 3) {
    q->k = (z - floorf(z)) * 32 - 1;
    const float *t = v->color;
    float a = fmaxf(t[3], .001f);
    for (int i = 0; i < 4; i++) {
      q->f[i] = t[i] / a;
    }
    if (z < 4) {
      float gray = q->f[0] * .25f + q->f[1] * .5f + q->f[2] * .25f;
      q->f[0] = q->f[1] = q->f[2] = q->f[3] = gray;
    }
  }
  return 1;
}

/* Whether texel columns and rows follow pixels one to one from X0, Y on: then TX, TY
 * is the texel of that pixel and the GPU's filter reads it alone. */
static int aligned(const Pass *p, const Quad *q, int x0, int x1, float yc, int *tx,
                   int *ty) {
  if (q->ux[1] != 0 || q->uy[0] != 0) {
    return 0;
  }
  float step_x = q->ux[0] * p->tw, step_y = (p->layer ? -q->uy[1] : q->uy[1]) * p->th;
  float u = (q->uo[0] + q->ux[0] * (x0 + .5f)) * p->tw - .5f;
  float v = q->uo[1] + q->uy[1] * yc;
  v = (p->layer ? 1 - v : v) * p->th - .5f;
  float cu = roundf(u), cv = roundf(v);
  if (fabsf(u - cu) > 1 / 512.f || fabsf(v - cv) > 1 / 512.f ||
      fabsf(step_x - 1) * (x1 - x0) > 1 / 512.f || fabsf(step_y - 1) > 1e-4f) {
    return 0;
  }
  *tx = (int)cu;
  *ty = (int)cv;
  return 1;
}

/* Pixels whose centre lies inside the quad on row centre YC: [*X0, *X1). */
static void row_span(const float *a, const float *b, float yc, int *x0, int *x1) {
  float lo = -INFINITY, hi = INFINITY;
  const float *k[2] = {a, b};
  for (int i = 0; i < 2; i++) {
    float base = k[i][0] + k[i][2] * yc, step = k[i][1];
    if (fabsf(step) < 1e-12f) {
      if (!(base >= 0 && base < 1)) {
        *x0 = *x1 = 0;
        return;
      }
      continue;
    }
    float t0 = -base / step, t1 = (1 - base) / step;
    if (t0 > t1) {
      float t = t0;
      t0 = t1;
      t1 = t;
    }
    lo = fmaxf(lo, t0);
    hi = fminf(hi, t1);
  }
  *x0 = lo > -1e9f ? (int)ceilf(lo - .5f) : -1000000000;
  *x1 = hi < 1e9f ? (int)ceilf(hi - .5f) : 1000000000;
}

static inline float snap(float v) {
  return roundf(v * 256) / 256;
}

static void draw_quad(Pass *p, const GpuVertex *v) {
  Quad q;
  if (!setup(p, v, &q)) {
    return;
  }
  const GpuVertex *v1 = v + 1, *v2 = v + 2;
  /* Corners in pixels, on the 1/256 pixel grid the rasterizer snaps them to. */
  float q0[2] = {snap(v->position[0] * p->sx), snap(v->position[1] * p->sy)};
  float q1[2] = {snap(v1->position[0] * p->sx), snap(v1->position[1] * p->sy)};
  float q2[2] = {snap(v2->position[0] * p->sx), snap(v2->position[1] * p->sy)};
  int upright = v->position[1] == v1->position[1] && v->position[0] == v2->position[0];
  /* Rows: the parallelogram's extent. Pixel centres on a top or left edge count. */
  float top = fminf(fminf(q0[1], q1[1]), fminf(q2[1], q1[1] + q2[1] - q0[1]));
  float bottom = fmaxf(fmaxf(q0[1], q1[1]), fmaxf(q2[1], q1[1] + q2[1] - q0[1]));
  int y0 = (int)ceilf(top - .5f), y1 = (int)ceilf(bottom - .5f);
  y0 = y0 < p->area[1] ? p->area[1] : y0;
  y1 = y1 > p->area[3] ? p->area[3] : y1;
  /* The quad's own parameters a and b in [0, 1): base + x * X + y * Y. */
  float e1[2] = {q1[0] - q0[0], q1[1] - q0[1]}, e2[2] = {q2[0] - q0[0], q2[1] - q0[1]};
  float det = e1[0] * e2[1] - e1[1] * e2[0];
  if (!det) {
    return;
  }
  float pa[3] = {0, e2[1] / det, -e2[0] / det}, pb[3] = {0, -e1[1] / det, e1[0] / det};
  pa[0] = -pa[1] * q0[0] - pa[2] * q0[1];
  pb[0] = -pb[1] * q0[0] - pb[2] * q0[1];
  int ux0 = (int)ceilf(fminf(q0[0], q1[0]) - .5f),
      ux1 = (int)ceilf(fmaxf(q0[0], q1[0]) - .5f);
  /* Upright and unmirrored: between the corners, coverage depends on the row alone. */
  int runs = upright && !p->simple && q.lx[0] > 0 && q.ly[1] > 0 && q.sweep <= 0;
  int mx0 = 0, mx1 = 0;
  const float *b = v->box;
  if (runs) {
    float margin = fmaxf(q.lx[0], q.ly[1]);
    float m0 = b[0] + q.r + margin, m1 = b[0] + b[2] - q.r - margin;
    if (q.hole) {
      m0 = fmaxf(m0, q.inner[0] + q.r2 + margin);
      m1 = fminf(m1, q.inner[0] + q.inner[2] - q.r2 - margin);
    }
    mx0 = (int)ceilf((m0 - q.lo[0]) / q.lx[0] - .5f);
    mx1 = (int)floorf((m1 - q.lo[0]) / q.lx[0] - .5f) + 1;
    if (mx1 < mx0) {
      mx1 = mx0;
    }
  }
  int opaque = q.kind == 0 && v->color[3] >= 1;
  uint32_t solid = pack(v->color[0], v->color[1], v->color[2], v->color[3]);
  for (int y = y0; y < y1; y++) {
    float yc = y + .5f;
    int x0, x1;
    if (upright) {
      x0 = ux0, x1 = ux1;
    } else {
      row_span(pa, pb, yc, &x0, &x1);
    }
    x0 = x0 < p->area[0] ? p->area[0] : x0;
    x1 = x1 > p->area[2] ? p->area[2] : x1;
    if (x0 >= x1) {
      continue;
    }
    uint32_t *row = p->px + (size_t)y * p->w;
    float row_cover = 1;
    int r0 = x0, r1 = x0; /* the run at ROW_COVER */
    if (p->simple) {
      r1 = x1;
    } else if (runs) {
      float ly = q.lo[1] + q.ly[1] * yc;
      row_cover = coverage(fabsf(ly - b[1] - b[3] * .5f) - b[3] * .5f, q.ly[1]);
      if (q.hole) {
        float d = fabsf(ly - q.inner[1] - q.inner[3] * .5f) - q.inner[3] * .5f;
        row_cover *= 1 - coverage(d, q.ly[1]);
      }
      r0 = mx0 > x0 ? mx0 : x0;
      r1 = mx1 < x1 ? mx1 : x1;
      if (r1 < r0) {
        r1 = r0;
      }
    }
    int fill0 = r0, fill1 = r1;
    if (q.kind == 0 && p->clip_count && r1 > r0) {
      clipped_run(p, yc, &fill0, &fill1, &x0, &x1);
    }
    if (q.kind == 0 && fill1 > fill0) {
      /* The middle of a solid run: one colour, one coverage. */
      if (opaque && row_cover >= 1) {
        for (int x = fill0; x < fill1; x++) {
          row[x] = solid;
        }
      } else if (row_cover > 0) {
        blend_solid(p, &q, row + fill0, fill1 - fill0, row_cover);
      }
    }
    int tx = 0, ty = 0, direct = q.kind && aligned(p, &q, x0, x1, yc, &tx, &ty);
    if (direct && q.kind == 3 && !p->layer && p->tbytes == 4) {
      text_table(p, &q);
    }
    int clip = p->clip_count > 0;
    /* A picture in its own colours, texel for pixel: where it is opaque or empty and
     * fully covered, the GPU leaves the texel or the pixel exactly. */
    const float *tint = v->color;
    const unsigned char *pictures =
        direct && q.kind == 1 && !p->layer && p->tbytes == 4 && ty >= 0 && ty < p->th &&
                tint[0] == 1 && tint[1] == 1 && tint[2] == 1 && tint[3] == 1
            ? p->tex + (size_t)ty * p->tw * 4
            : NULL;
    for (int x = x0; x < x1; x++) {
      if (q.kind == 0 && x >= fill0 && x < fill1) {
        x = fill1 - 1;
        continue;
      }
      float xc = x + .5f;
      float cover = x >= r0 && x < r1 ? row_cover : shape_cover(p, &q, x, y);
      if (cover <= 0) {
        continue;
      }
      if (clip) {
        cover *= clip_cover(p, xc, yc);
        if (cover <= 0) {
          continue;
        }
      }
      int ix = tx + (x - x0);
      if (pictures && cover >= 1 && ix >= 0 && ix < p->tw) {
        const unsigned char *t = pictures + (size_t)ix * 4;
        if (t[3] == 255) {
          row[x] = 0xff000000u | (uint32_t)t[0] << 16 | (uint32_t)t[1] << 8 | t[2];
          continue;
        }
        if (!(t[0] | t[1] | t[2] | t[3])) {
          continue;
        }
      }
      if (!q.kind) {
        fragment(p, &q, row + x, cover, NULL, NULL);
        continue;
      }
      float s[4], m[4];
      const float *table = NULL;
      if (direct) {
        if (q.kind == 3 && p->lut_ready && !p->layer && p->tbytes == 4 && ix >= 0 &&
            ix < p->tw && ty >= 0 && ty < p->th) {
          const unsigned char *t = p->tex + ((size_t)ty * p->tw + ix) * 4;
          if (!(t[0] | t[1] | t[2] | t[3])) {
            continue;
          }
          for (int i = 0; i < 4; i++) {
            m[i] = p->lut[i][t[i]];
          }
          table = m;
          s[0] = s[1] = s[2] = s[3] = 0;
        } else {
          texel(p, ix, ty, s);
        }
      } else {
        sample(p, q.uo[0] + q.ux[0] * xc + q.uy[0] * yc,
               q.uo[1] + q.ux[1] * xc + q.uy[1] * yc, s);
      }
      if (q.kind == 2 && s[0] <= 0) {
        continue;
      }
      fragment(p, &q, row + x, cover, s, table);
    }
  }
}

/* ---- Damage (renderer.c's changes and remember) -----------------------------------
 */

static int by_key(const void *a, const void *b) {
  const Key *x = a, *y = b;
  if (x->key != y->key) {
    return x->key < y->key ? -1 : 1;
  }
  return x->index < y->index ? -1 : x->index > y->index;
}

static void include(float *area, const float *bounds) {
  area[0] = fminf(area[0], bounds[0]);
  area[1] = fminf(area[1], bounds[1]);
  area[2] = fmaxf(area[2], bounds[2]);
  area[3] = fmaxf(area[3], bounds[3]);
}

static int changes(GpuRaster *r, const GpuScene *s, int w, int h, float *area) {
  area[0] = area[1] = INFINITY;
  area[2] = area[3] = -INFINITY;
  float span[2];
  gpu_scene_span(s, span);
  if (!r->previous_valid || r->previous_w != w || r->previous_h != h ||
      memcmp(r->previous_span, span, sizeof span) ||
      memcmp(r->previous_gamma, s->capture.text_gamma, sizeof r->previous_gamma) ||
      memcmp(r->previous_background, s->background, sizeof s->background)) {
    return 0;
  }
  size_t n = s->vertex_count / 6, m = r->previous_count;
  size_t need_keys = n + m ? n + m : 1, need_match = n ? n : 1;
  if (need_keys > r->keys_capacity) {
    Key *grown = realloc(r->keys, need_keys * sizeof *grown);
    if (!grown) {
      return 0;
    }
    r->keys = grown;
    r->keys_capacity = need_keys;
  }
  if (need_match > r->match_capacity) {
    size_t *grown = realloc(r->match, need_match * sizeof *grown);
    if (!grown) {
      return 0;
    }
    r->match = grown;
    r->match_capacity = need_match;
  }
  Key *now = r->keys, *before = r->keys + n;
  size_t *match = r->match;
  for (size_t i = 0; i < n; i++) {
    now[i] = (Key){s->quads[i].key, i};
  }
  for (size_t i = 0; i < m; i++) {
    before[i] = (Key){r->previous[i].key, i};
  }
  qsort(now, n, sizeof *now, by_key);
  qsort(before, m, sizeof *before, by_key);
  size_t i = 0, j = 0;
  while (i < n || j < m) {
    if (j == m || (i < n && now[i].key < before[j].key)) {
      match[now[i].index] = SIZE_MAX;
      include(area, s->quads[now[i++].index].bounds);
    } else if (i == n || before[j].key < now[i].key) {
      include(area, r->previous[before[j++].index].bounds);
    } else {
      match[now[i++].index] = before[j++].index;
    }
  }
  size_t latest = 0;
  int seen = 0;
  for (i = 0; i < n; i++) {
    if (match[i] == SIZE_MAX) {
      continue;
    }
    if (seen && match[i] < latest) {
      include(area, s->quads[i].bounds);
    } else {
      latest = match[i];
      seen = 1;
    }
  }
  return 1;
}

static int remember(GpuRaster *r, const GpuScene *s, int w, int h) {
  size_t n = s->vertex_count / 6;
  if (n > r->previous_capacity) {
    GpuQuad *grown = realloc(r->previous, n * sizeof *grown);
    if (!grown) {
      r->previous_valid = 0;
      return 0;
    }
    r->previous = grown;
    r->previous_capacity = n;
  }
  if (n) {
    memcpy(r->previous, s->quads, n * sizeof *s->quads);
  }
  r->previous_count = n;
  r->previous_w = w;
  r->previous_h = h;
  memcpy(r->previous_background, s->background, sizeof s->background);
  gpu_scene_span(s, r->previous_span);
  memcpy(r->previous_gamma, s->capture.text_gamma, sizeof r->previous_gamma);
  r->previous_valid = 1;
  /* What plan_shift() knows of this scene's quads is the last scene's next time. */
  Form *forms = r->previous_forms;
  size_t capacity = r->previous_forms_capacity;
  r->previous_forms = r->forms;
  r->previous_forms_capacity = r->forms_capacity;
  r->previous_forms_count = r->forms_count;
  r->forms = forms;
  r->forms_capacity = capacity;
  r->forms_count = 0;
  GpuClip *clips = r->previous_clips;
  capacity = r->previous_clips_capacity;
  r->previous_clips = r->clips;
  r->previous_clips_capacity = r->clips_capacity;
  r->clips = clips;
  r->clips_capacity = capacity;
  return 1;
}

/* ---- Scrolling: move the last frame and draw only what it lacks -------------------
 *
 * When a scroll moved most quads straight down or up by whole pixels, the pixels of
 * the last frame inside the scrollport are moved by as much, and only the uncovered
 * strip and the quads that did not just move are drawn again. A pixel left alone has
 * the same quads above it as before, each only moved, in the same order, with the
 * same clipping: anything else there is drawn again. */

static uint64_t mix(uint64_t h, uint64_t v) {
  h ^= v + UINT64_C(0x9e3779b97f4a7c15) + (h << 6) + (h >> 2);
  return h * UINT64_C(0x100000001b3);
}

static uint64_t bits(float v) {
  uint32_t u;
  memcpy(&u, &v, sizeof u);
  return u;
}

/* Height V (units) in pixels of SY on the 1/256 pixel grid where draw_quad() snaps
 * corners, computed as it does. */
static int64_t grid(float v, float sy) {
  return (int64_t)roundf(v * sy * 256);
}

/* Height V from TOP in pixels of SY, on the same grid. A moved quad can come out of
 * float rounding a step of a channel off a fresh one, at a pixel or two of an edge:
 * copying keeps that step as it is, so it never grows, and a redraw clears it. */
static int64_t fine(float v, float top, float sy) {
  return llround(((double)v - top) * sy * 256);
}

/* The quad of vertices X without the place it is at down the window: its corners
 * count from TOP on draw_quad()'s grid, and so does the rest. */
static uint64_t shape_of(const GpuVertex *x, float top, float sy, uint64_t source,
                         int kind, int glyph_page) {
  uint64_t h = mix(mix(UINT64_C(14695981039346656037), source), (uint64_t)kind);
  int64_t base = grid(top, sy);
  for (int i = 0; i < 3; i++) {
    const GpuVertex *v = &x[i];
    h = mix(h, bits(v->position[0]));
    h = mix(h, (uint64_t)(grid(v->position[1], sy) - base));
    h = mix(h, bits(v->local[0]));
    h = mix(h, (uint64_t)fine(v->local[1], top, sy));
    if (!glyph_page) {
      h = mix(mix(h, bits(v->uv[0])), bits(v->uv[1]));
    }
    for (int k = 0; k < 4; k++) {
      h = mix(mix(h, bits(v->color[k])), bits(v->params[k]));
    }
    h = mix(mix(mix(h, bits(v->box[0])), bits(v->box[2])), bits(v->box[3]));
    h = mix(h, (uint64_t)fine(v->box[1], top, sy));
  }
  if (!glyph_page) {
    h = mix(mix(h, bits(x[5].uv[0])), bits(x[5].uv[1]));
  }
  return h;
}

/* Where clip C is in the window's units, or 0 when it is turned or scaled. */
static int clip_place(const GpuClip *c, float *box) {
  const float *m = c->inverse;
  if (m[0] != 1 || m[1] != 0 || m[2] != 0 || m[3] != 1) {
    return 0;
  }
  box[0] = c->box[0] - m[4];
  box[1] = c->box[1] - m[5];
  box[2] = box[0] + c->box[2];
  box[3] = box[1] + c->box[3];
  return 1;
}

static int grow(void **items, size_t *capacity, size_t need, size_t size) {
  if (need <= *capacity) {
    return 1;
  }
  size_t n = need + need / 2 + 16;
  void *grown = realloc(*items, n * size);
  if (!grown) {
    return 0;
  }
  *items = grown;
  *capacity = n;
  return 1;
}

/* Whether the six vertices X read one place of their texture: one color all over. */
static int same_uv(const GpuVertex *x) {
  for (int k = 1; k < 6; k++) {
    if (x[k].uv[0] != x[0].uv[0] || x[k].uv[1] != x[0].uv[1]) {
      return 0;
    }
  }
  return 1;
}

/* Whether the rows of texture T that the six vertices X read are all alike, so that
 * the quad looks the same at every height. Pictures of plain boxes stretch such
 * rows; the last few answers are kept by image and rows. */
static int steady(GpuRaster *r, const GpuTexture *t, const GpuVertex *x) {
  const unsigned char *px = t->image ? t->image->pixels : t->pixels;
  uint64_t id = t->image ? t->image->id : 0;
  if (!px || t->width <= 0 || t->height <= 0) {
    return 0;
  }
  float low = x[0].uv[1], high = low;
  for (int k = 1; k < 6; k++) {
    low = fminf(low, x[k].uv[1]);
    high = fmaxf(high, x[k].uv[1]);
  }
  /* The rows sample() blends as it reads each height of the quad. */
  int first = (int)floorf(low * t->height - .5f),
      last = (int)floorf(high * t->height - .5f) + 1;
  first = first < 0 ? 0 : first;
  last = last >= t->height ? t->height - 1 : last;
  for (int i = 0; id && i < STEADY; i++) {
    if (r->steady_id[i] == id && r->steady_rows[i][0] == first &&
        r->steady_rows[i][1] == last) {
      return r->steady[i];
    }
  }
  size_t row = (size_t)t->width * gpu_pixel_bytes(t->mask);
  int same = 1;
  for (int y = first + 1; same && y <= last; y++) {
    same = !memcmp(px + (size_t)y * row, px + (size_t)first * row, row);
  }
  if (id) {
    int at = r->steady_next;
    r->steady_id[at] = id;
    r->steady_rows[at][0] = first;
    r->steady_rows[at][1] = last;
    r->steady[at] = same;
    r->steady_next = (at + 1) % STEADY;
  }
  return same;
}

/* Fills R->forms and R->clips for scene S. */
static int measure_forms(GpuRaster *r, const GpuScene *s, float sy) {
  size_t n = s->vertex_count / 6, clip_total = 0;
  for (size_t i = 0; i < s->batch_count; i++) {
    clip_total += (size_t)s->batches[i].clip_count;
  }
  if (!grow((void **)&r->forms, &r->forms_capacity, n ? n : 1, sizeof *r->forms) ||
      !grow((void **)&r->clips, &r->clips_capacity, clip_total ? clip_total : 1,
            sizeof *r->clips)) {
    return 0;
  }
  int open[GPU_MAX_GROUPS + 1], depth = 0;
  size_t clips = 0;
  for (size_t i = 0; i < s->batch_count; i++) {
    const GpuBatch *b = &s->batches[i];
    if (b->kind == GPU_GROUP_BEGIN) {
      if (depth <= GPU_MAX_GROUPS) {
        open[depth] = (int)i;
      }
      depth++;
      continue;
    }
    int ends = b->kind == GPU_GROUP_END;
    int layered = depth > 0 || b->kind != GPU_DRAW || b->effect;
    const float *group = depth > 0 && open[0] >= 0 ? s->batches[open[0]].bounds : NULL;
    if (ends && depth > 0) {
      depth--;
    }
    int clip_at = (int)clips;
    float cut[4] = {-INFINITY, -INFINITY, INFINITY, INFINITY}, corner = 0;
    int placed = 1;
    for (int c = 0; c < b->clip_count; c++) {
      r->clips[clips++] = b->clips[c];
      float box[4];
      if (!clip_place(&b->clips[c], box)) {
        placed = 0;
        continue;
      }
      corner = fmaxf(corner, b->clips[c].radius);
      cut[0] = fmaxf(cut[0], box[0]);
      cut[1] = fmaxf(cut[1], box[1]);
      cut[2] = fminf(cut[2], box[2]);
      cut[3] = fminf(cut[3], box[3]);
    }
    const GpuTexture *t = b->texture >= 0 ? &s->textures[b->texture] : NULL;
    uint64_t texture = t ? (t->id ? t->id : t->hash) : 0;
    int glyph_page = t && t->glyph_page;
    for (int v = b->first; v + 6 <= b->first + b->count; v += 6) {
      const GpuQuad *q = &s->quads[v / 6];
      const GpuVertex *x = &s->vertices[v];
      Form *f = &r->forms[v / 6];
      f->clip_at = clip_at;
      f->clip_count = b->clip_count;
      f->flags = layered || !placed ? FORM_LAYER : 0;
      f->top = grid(q->bounds[1], sy);
      f->shape =
          shape_of(x, q->bounds[1], sy, q->source || glyph_page ? q->source : texture,
                   b->kind, glyph_page);
      if (layered && group) {
        memcpy(f->area, group, sizeof f->area);
      } else {
        f->area[0] = fmaxf(q->bounds[0], cut[0]);
        f->area[1] = fmaxf(q->bounds[1], cut[1]);
        f->area[2] = fminf(q->bounds[2], cut[2]);
        f->area[3] = fminf(q->bounds[3], cut[3]);
      }
      /* The same at every height between its edges and its clips' corners: a scroll
       * under it changes nothing of it there. */
      int cover = !layered && (!t || same_uv(x) || steady(r, t, x)) &&
                  x->params[0] == 0 && x->params[1] == 0 && x->params[2] <= 1 &&
                  x->params[3] == 0 && x[0].position[1] == x[1].position[1] &&
                  x[0].position[0] == x[2].position[0];
      for (int k = 1; cover && k < 6; k++) {
        cover = !memcmp(x[k].color, x[0].color, sizeof x->color);
      }
      if (cover) {
        f->flags |= FORM_COVER;
        f->band[0] = fmaxf(q->bounds[1], cut[1] + corner);
        f->band[1] = fminf(q->bounds[3], cut[3] - corner);
      }
    }
  }
  return 1;
}

static void spot_add(Spots *list, const int *rect) {
  if (rect[2] <= rect[0] || rect[3] <= rect[1]) {
    return;
  }
  int next[4] = {rect[0], rect[1], rect[2], rect[3]};
  /* Spots merge when their joint box wastes little; any two merge once the list is
   * full. Drawing a pixel twice draws it alike. */
  for (int again = 1; again;) {
    again = 0;
    for (int i = 0; i < list->count; i++) {
      const int *o = list->rect[i];
      int joint[4] = {next[0] < o[0] ? next[0] : o[0], next[1] < o[1] ? next[1] : o[1],
                      next[2] > o[2] ? next[2] : o[2], next[3] > o[3] ? next[3] : o[3]};
      long both = (long)(o[2] - o[0]) * (o[3] - o[1]) +
                  (long)(next[2] - next[0]) * (next[3] - next[1]);
      if ((long)(joint[2] - joint[0]) * (joint[3] - joint[1]) <=
          both + both / 4 + 512) {
        memcpy(next, joint, sizeof joint);
        memcpy(list->rect[i], list->rect[--list->count], sizeof list->rect[0]);
        again = 1;
        break;
      }
    }
  }
  if (list->count == SPOTS) {
    int best = 0;
    long least = LONG_MAX;
    for (int i = 0; i < list->count; i++) {
      const int *o = list->rect[i];
      long w =
          (long)(next[2] > o[2] ? next[2] : o[2]) - (next[0] < o[0] ? next[0] : o[0]);
      long h =
          (long)(next[3] > o[3] ? next[3] : o[3]) - (next[1] < o[1] ? next[1] : o[1]);
      long extra = w * h - (long)(o[2] - o[0]) * (o[3] - o[1]);
      if (extra < least) {
        least = extra;
        best = i;
      }
    }
    int merged[4];
    const int *o = list->rect[best];
    merged[0] = next[0] < o[0] ? next[0] : o[0];
    merged[1] = next[1] < o[1] ? next[1] : o[1];
    merged[2] = next[2] > o[2] ? next[2] : o[2];
    merged[3] = next[3] > o[3] ? next[3] : o[3];
    memcpy(list->rect[best], list->rect[--list->count], sizeof list->rect[0]);
    spot_add(list, merged);
    return;
  }
  memcpy(list->rect[list->count++], next, sizeof next);
}

static void spot_within(Spots *list, const int *a, const int *b) {
  int c[4] = {a[0] > b[0] ? a[0] : b[0], a[1] > b[1] ? a[1] : b[1],
              a[2] < b[2] ? a[2] : b[2], a[3] < b[3] ? a[3] : b[3]};
  spot_add(list, c);
}

/* The parts of A outside B. */
static void spot_outside(Spots *list, const int *a, const int *b) {
  if (a[2] <= b[0] || b[2] <= a[0] || a[3] <= b[1] || b[3] <= a[1]) {
    spot_add(list, a);
    return;
  }
  int top[4] = {a[0], a[1], a[2], b[1]}, bottom[4] = {a[0], b[3], a[2], a[3]};
  int y0 = a[1] > b[1] ? a[1] : b[1], y1 = a[3] < b[3] ? a[3] : b[3];
  int left[4] = {a[0], y0, b[0], y1}, right[4] = {b[2], y0, a[2], y1};
  spot_add(list, top);
  spot_add(list, bottom);
  spot_add(list, left);
  spot_add(list, right);
}

static long spots_area(const Spots *list) {
  long area = 0;
  for (int i = 0; i < list->count; i++) {
    area += (long)(list->rect[i][2] - list->rect[i][0]) *
            (list->rect[i][3] - list->rect[i][1]);
  }
  return area;
}

typedef struct {
  int port[4]; /* the pixels that move, left, top, right and bottom */
  int dy;      /* how far down, in pixels */
  Spots spots; /* what to draw again after moving them */
} Shift;

/* Up to this many quads of one look are paired by their places. */
enum { SAME_LOOKS = 48, VOTES = 32 };

static int by_shape(const void *a, const void *b) {
  const Key *x = a, *y = b;
  if (x->key != y->key) {
    return x->key < y->key ? -1 : 1;
  }
  return x->index < y->index ? -1 : x->index > y->index;
}

/* Whether the clips of new quad N and old quad O differ only by moving down DY units,
 * or by staying where they are around all of PORT (units). */
static int same_clips(const GpuRaster *r, const Form *n, const Form *o, float dy,
                      const float *port, float *stays) {
  if (n->clip_count != o->clip_count) {
    return 0;
  }
  for (int i = 0; i < n->clip_count; i++) {
    const GpuClip *a = &r->clips[n->clip_at + i],
                  *b = &r->previous_clips[o->clip_at + i];
    float pa[4], pb[4];
    if (a->radius != b->radius || a->kind != b->kind || !clip_place(a, pa) ||
        !clip_place(b, pb) || pa[0] != pb[0] || pa[2] != pb[2] ||
        pa[3] - pa[1] != pb[3] - pb[1]) {
      return 0;
    }
    if (fabsf(pa[1] - (pb[1] + dy)) < .001f && a->kind < 1.5f) {
      continue; /* it moved with the quad */
    }
    if (pa[1] != pb[1] || a->kind > 1.5f) {
      return 0;
    }
    /* It stays: the moving pixels must be inside it, clear of its corners. */
    float in = a->radius;
    if (stays) {
      stays[0] = fmaxf(stays[0], pa[0] + in);
      stays[1] = fmaxf(stays[1], pa[1] + in);
      stays[2] = fminf(stays[2], pa[2] - in);
      stays[3] = fminf(stays[3], pa[3] - in);
    }
    if (port && (pa[0] + in > port[0] || pa[1] + in > port[1] || pa[2] - in < port[2] ||
                 pa[3] - in < port[3])) {
      return 0;
    }
  }
  return 1;
}

static void pixels_of(const float *area, float sx, float sy, int w, int h, int *out) {
  out[0] = (int)fmaxf(0, floorf(area[0] * sx) - 1);
  out[1] = (int)fmaxf(0, floorf(area[1] * sy) - 1);
  out[2] = (int)fminf((float)w, ceilf(area[2] * sx) + 1);
  out[3] = (int)fminf((float)h, ceilf(area[3] * sy) + 1);
  if (!(area[2] > area[0] && area[3] > area[1])) {
    out[2] = out[0];
    out[3] = out[1];
  }
}

/* Plans moving the last frame for scene S, whose quads R->forms describes. MATCH
 * holds each new quad's unchanged old one or SIZE_MAX (changes()). Returns 0 when
 * no scroll moved enough of the frame to be worth it, or AREA (units) is smaller. */
static int plan_shift(GpuRaster *r, const GpuScene *s, const size_t *match, float sx,
                      float sy, int w, int h, const float *area, Shift *plan) {
  size_t n = s->vertex_count / 6, m = r->previous_count;
  if (!n || !m || !r->previous_forms || r->previous_forms_count != m) {
    return 0;
  }
  if (!grow((void **)&r->pair, &r->pair_capacity, n + m, sizeof *r->pair) ||
      !grow((void **)&r->keys, &r->keys_capacity, n + m, sizeof *r->keys)) {
    return 0;
  }
  /* PAIR: the old quad a new one moved from; SOURCE: the new quad an old one moved
   * to, -1 for none or -2 for an old quad that changes() found unchanged. */
  int *pair = r->pair, *source = r->pair + n;
  char *kept = NULL, *same = NULL;
  for (size_t i = 0; i < n; i++) {
    pair[i] = -1;
  }
  for (size_t j = 0; j < m; j++) {
    source[j] = -1;
  }
  for (size_t i = 0; i < n; i++) {
    if (match[i] != SIZE_MAX) {
      source[match[i]] = -2; /* unchanged */
    }
  }
  /* Quads that changed, grouped by their look. */
  Key *now = r->keys, *before = r->keys + n;
  size_t nn = 0, mm = 0;
  for (size_t i = 0; i < n; i++) {
    if (match[i] == SIZE_MAX && s->quads[i].key && !(r->forms[i].flags & FORM_LAYER)) {
      now[nn++] = (Key){r->forms[i].shape, i};
    }
  }
  for (size_t j = 0; j < m; j++) {
    if (source[j] == -1 && r->previous[j].key &&
        !(r->previous_forms[j].flags & FORM_LAYER)) {
      before[mm++] = (Key){r->previous_forms[j].shape, j};
    }
  }
  qsort(now, nn, sizeof *now, by_shape);
  qsort(before, mm, sizeof *before, by_shape);
  /* Each pair of a look votes, by its size, for the distance it moved. */
  int64_t vote_dy[VOTES];
  double vote_weight[VOTES];
  int votes = 0;
  for (size_t i = 0, j = 0; i < nn && j < mm;) {
    if (now[i].key != before[j].key) {
      now[i].key < before[j].key ? i++ : j++;
      continue;
    }
    size_t i1 = i, j1 = j;
    while (i1 < nn && now[i1].key == now[i].key) {
      i1++;
    }
    while (j1 < mm && before[j1].key == before[j].key) {
      j1++;
    }
    for (size_t a = i; a < i1 && a < i + SAME_LOOKS; a++) {
      const Form *fa = &r->forms[now[a].index];
      const float *qa = s->quads[now[a].index].bounds;
      double size = (double)(qa[2] - qa[0]) * (qa[3] - qa[1]);
      for (size_t b = j; b < j1 && b < j + SAME_LOOKS; b++) {
        const Form *fb = &r->previous_forms[before[b].index];
        int64_t dy = (int64_t)fa->top - fb->top;
        if (!dy || dy % 256) {
          continue;
        }
        int k = 0;
        while (k < votes && vote_dy[k] != dy) {
          k++;
        }
        if (k == votes) {
          if (votes == VOTES) {
            continue;
          }
          vote_dy[votes] = dy;
          vote_weight[votes++] = 0;
        }
        vote_weight[k] += size;
      }
    }
    i = i1;
    j = j1;
  }
  int best = -1;
  for (int k = 0; k < votes; k++) {
    if (best < 0 || vote_weight[k] > vote_weight[best]) {
      best = k;
    }
  }
  if (best < 0) {
    return 0;
  }
  int dy = (int)(vote_dy[best] / 256);
  float units = dy / sy;
  /* Pair each changed quad with an old one of its look that is DY above it, and
   * find the box their clips keep still: the scrollport. */
  float port[4] = {0, 0, (float)w / sx, (float)h / sy};
  int ports = 0;
  float found[4][4];
  double found_weight[4] = {0};
  for (size_t i = 0, j = 0; i < nn && j < mm;) {
    if (now[i].key != before[j].key) {
      now[i].key < before[j].key ? i++ : j++;
      continue;
    }
    size_t i1 = i, j1 = j;
    while (i1 < nn && now[i1].key == now[i].key) {
      i1++;
    }
    while (j1 < mm && before[j1].key == before[j].key) {
      j1++;
    }
    for (size_t a = i; a < i1; a++) {
      size_t ni = now[a].index;
      const Form *fa = &r->forms[ni];
      for (size_t b = j; b < j1 && b < j + SAME_LOOKS; b++) {
        size_t oj = before[b].index;
        const Form *fb = &r->previous_forms[oj];
        float stays[4] = {-INFINITY, -INFINITY, INFINITY, INFINITY};
        if (source[oj] != -1 || (int64_t)fa->top - fb->top != (int64_t)dy * 256 ||
            !same_clips(r, fa, fb, units, NULL, stays)) {
          continue;
        }
        pair[ni] = (int)oj;
        source[oj] = (int)ni;
        const float *q = s->quads[ni].bounds;
        double size = (double)(q[2] - q[0]) * (q[3] - q[1]);
        int k = 0;
        while (k < ports && memcmp(found[k], stays, sizeof stays)) {
          k++;
        }
        if (k == ports && ports < 4) {
          memcpy(found[ports++], stays, sizeof stays);
        }
        if (k < 4) {
          found_weight[k] += size;
        }
        break;
      }
    }
    i = i1;
    j = j1;
  }
  int chosen = -1;
  for (int k = 0; k < ports; k++) {
    if (chosen < 0 || found_weight[k] > found_weight[chosen]) {
      chosen = k;
    }
  }
  if (chosen < 0) {
    return 0;
  }
  port[0] = fmaxf(port[0], found[chosen][0]);
  port[1] = fmaxf(port[1], found[chosen][1]);
  port[2] = fminf(port[2], found[chosen][2]);
  port[3] = fminf(port[3], found[chosen][3]);
  /* Whole pixels inside the port; the ring around them is drawn again. */
  int *R = plan->port, outer[4];
  R[0] = (int)ceilf(port[0] * sx - .001f);
  R[1] = (int)ceilf(port[1] * sy - .001f);
  R[2] = (int)floorf(port[2] * sx + .001f);
  R[3] = (int)floorf(port[3] * sy + .001f);
  R[0] = R[0] < 0 ? 0 : R[0];
  R[1] = R[1] < 0 ? 0 : R[1];
  R[2] = R[2] > w ? w : R[2];
  R[3] = R[3] > h ? h : R[3];
  if (R[2] - R[0] < 16 || R[3] - R[1] <= 2 * abs(dy)) {
    return 0;
  }
  float inner[4] = {R[0] / sx, R[1] / sy, R[2] / sx, R[3] / sy};
  plan->dy = dy;
  plan->spots.count = 0;
  Spots *spots = &plan->spots;
  pixels_of(port, sx, sy, w, h, outer);
  spot_outside(spots, outer, R);
  /* The strip that the moved pixels leave. */
  int strip[4] = {R[0], dy > 0 ? R[1] : R[3] + dy, R[2], dy > 0 ? R[1] + dy : R[3]};
  spot_add(spots, strip);
  int dest[4] = {R[0], dy > 0 ? R[1] + dy : R[1], R[2], dy > 0 ? R[3] : R[3] + dy};
  /* Pairs keep their pixels where their clips stay around the whole port, and in
   * the order they had. Quads that stay and look the same at every height of the port
   * keep theirs too. */
  kept = calloc(n ? n : 1, 1);
  same = calloc(m, 1);
  if (!kept || !same) {
    free(kept);
    free(same);
    return 0;
  }
  for (size_t i = 0; i < n; i++) {
    if (match[i] != SIZE_MAX) {
      same[match[i]] = 1;
    }
  }
  int latest = -1;
  for (size_t i = 0; i < n; i++) {
    const Form *f = &r->forms[i];
    int old = pair[i];
    int keep = 0;
    if (old >= 0) {
      keep = same_clips(r, f, &r->previous_forms[old], units, inner, NULL);
    } else if (match[i] != SIZE_MAX && (f->flags & FORM_COVER) &&
               f->band[0] <= inner[1] && f->band[1] >= inner[3]) {
      old = (int)match[i];
      keep = 1;
    }
    if (keep && old < latest) {
      keep = 0;
    }
    if (keep) {
      latest = old;
      kept[i] = 1;
      if (pair[i] < 0) {
        source[old] = (int)i;
      }
    } else if (pair[i] >= 0) {
      source[pair[i]] = -1; /* its old pixels are no longer accounted for */
    }
  }
  for (size_t i = 0; i < n; i++) {
    if (!s->quads[i].key) {
      continue;
    }
    int at[4];
    pixels_of(r->forms[i].area, sx, sy, w, h, at);
    if (!kept[i]) {
      spot_within(spots, at, dest);
    }
    if (match[i] == SIZE_MAX) {
      spot_outside(spots, at, R); /* drawn outside the port as before */
    }
  }
  for (size_t j = 0; j < m; j++) {
    if (!r->previous[j].key) {
      continue;
    }
    int at[4];
    pixels_of(r->previous_forms[j].area, sx, sy, w, h, at);
    if (source[j] < 0 || !kept[source[j]]) {
      int moved[4] = {at[0], at[1] + dy, at[2], at[3] + dy};
      spot_within(spots, moved, dest);
    }
    if (!same[j]) {
      spot_outside(spots, at, R); /* gone from outside the port as before */
    }
  }
  free(kept);
  free(same);
  /* Worth it only when much less is drawn than changes() would draw. */
  int plain[4];
  pixels_of(area, sx, sy, w, h, plain);
  long plain_area = (long)(plain[2] - plain[0]) * (plain[3] - plain[1]);
  return spots_area(spots) * 10 < plain_area * 7;
}

/* Moves the rows of PORT down by DY pixels. */
static void shift_frame(uint32_t *px, int stride, const int *port, int dy) {
  size_t bytes = (size_t)(port[2] - port[0]) * sizeof *px;
  if (dy > 0) {
    for (int y = port[3] - 1; y >= port[1] + dy; y--) {
      memmove(px + (size_t)y * stride + port[0],
              px + (size_t)(y - dy) * stride + port[0], bytes);
    }
  } else {
    for (int y = port[1]; y < port[3] + dy; y++) {
      memmove(px + (size_t)y * stride + port[0],
              px + (size_t)(y - dy) * stride + port[0], bytes);
    }
  }
}

/* AREA in layout units to pixels, one more on each side: left, top, right, bottom. */
static void physical(const float *area, float sx, float sy, int w, int h, int *out) {
  memset(out, 0, 4 * sizeof *out);
  if (!(area[2] > area[0] && area[3] > area[1])) {
    return;
  }
  int x0 = (int)fmaxf(0, floorf(area[0] * sx) - 1);
  int y0 = (int)fmaxf(0, floorf(area[1] * sy) - 1);
  int x1 = (int)fminf(w, ceilf(area[2] * sx) + 1);
  int y1 = (int)fminf(h, ceilf(area[3] * sy) + 1);
  if (x1 > x0 && y1 > y0) {
    out[0] = x0;
    out[1] = y0;
    out[2] = x1;
    out[3] = y1;
  }
}

static int touches(const float *a, const float *b) {
  return a[0] < b[2] && b[0] < a[2] && a[1] < b[3] && b[1] < a[3];
}

static void fill(uint32_t *px, int stride, const int *rect, uint32_t value) {
  for (int y = rect[1]; y < rect[3]; y++) {
    uint32_t *row = px + (size_t)y * stride;
    for (int x = rect[0]; x < rect[2]; x++) {
      row[x] = value;
    }
  }
}

/* ---- The API
 * ------------------------------------------------------------------------- */

GpuRaster *gpu_raster_create(char *error, size_t capacity) {
  GpuRaster *r = calloc(1, sizeof *r);
  if (!r) {
    if (capacity) {
      snprintf(error, capacity, "CPU renderer allocation failed");
    }
    return NULL;
  }
  if (capacity) {
    error[0] = 0;
  }
  return r;
}

void gpu_raster_viewport(GpuRaster *r, int w, int h) {
  if (!r) {
    return;
  }
  if (w < 0 || h < 0 || (!w != !h)) {
    fail(r, "invalid output viewport");
    return;
  }
  if (r->output_w != w || r->output_h != h) {
    r->output_w = w;
    r->output_h = h;
    r->drawn_id = 0;
  }
}

void gpu_raster_forget(GpuRaster *r) {
  if (r) {
    r->drawn_id = 0;
    r->previous_valid = 0;
  }
}

const uint32_t *gpu_raster_pixels(const GpuRaster *r, int *w, int *h) {
  if (!r || !r->frame) {
    return NULL;
  }
  *w = r->frame_w;
  *h = r->frame_h;
  return r->frame;
}

int gpu_raster_damage(const GpuRaster *r, int rect[4]) {
  if (!r || !r->damaged) {
    return 0;
  }
  rect[0] = r->damage[0];
  rect[1] = r->damage[1];
  rect[2] = r->damage[2] - r->damage[0];
  rect[3] = r->damage[3] - r->damage[1];
  return 1;
}

int gpu_raster_shift(const GpuRaster *r) {
  return r ? r->shift : 0;
}

const char *gpu_raster_error(const GpuRaster *r) {
  return r ? r->error : "renderer is NULL";
}

void gpu_raster_trim(GpuRaster *r) {
  for (int i = 0; r && i < GPU_MAX_GROUPS; i++) {
    free(r->layers[i].pixels);
    r->layers[i] = (Layer){0};
  }
}

void gpu_raster_release(GpuRaster *r) {
  if (!r) {
    return;
  }
  gpu_raster_trim(r);
  free(r->frame);
  free(r->previous);
  free(r->keys);
  free(r->match);
  free(r->forms);
  free(r->previous_forms);
  free(r->clips);
  free(r->previous_clips);
  free(r->pair);
  r->frame = NULL;
  r->previous = NULL;
  r->keys = NULL;
  r->match = NULL;
  r->forms = r->previous_forms = NULL;
  r->clips = r->previous_clips = NULL;
  r->pair = NULL;
  r->frame_w = r->frame_h = 0;
  r->previous_count = r->previous_capacity = r->keys_capacity = r->match_capacity = 0;
  r->forms_capacity = r->previous_forms_capacity = r->forms_count =
      r->previous_forms_count = 0;
  r->clips_capacity = r->previous_clips_capacity = r->pair_capacity = 0;
  r->damaged = 0;
  r->shift = 0;
  gpu_raster_forget(r);
}

void gpu_raster_destroy(GpuRaster *r) {
  gpu_raster_release(r);
  free(r);
}

static Layer *layer(GpuRaster *r, int depth, int w, int h) {
  Layer *l = &r->layers[depth];
  if (l->w != w || l->h != h) {
    free(l->pixels);
    l->pixels = calloc((size_t)w * h, sizeof *l->pixels);
    l->w = l->pixels ? w : 0;
    l->h = l->pixels ? h : 0;
  }
  return l->pixels ? l : NULL;
}

/* Draws scene S again inside SCISSOR (pixels: left, top, right, bottom), all of the
 * frame unless PARTIAL. */
static int paint(GpuRaster *r, const GpuScene *s, int w, int h, float sx, float sy,
                 const int *scissor, int partial) {
  float repair[4] = {scissor[0] / sx, scissor[1] / sy, scissor[2] / sx,
                     scissor[3] / sy};
  const float *bg = s->background;
  fill(r->frame, w, scissor, pack(bg[0], bg[1], bg[2], bg[3]));
  Pass p = {.w = w, .h = h, .sx = sx, .sy = sy, .gamma = s->capture.text_gamma};
  uint32_t *targets[GPU_MAX_GROUPS + 1] = {r->frame};
  int depth = 0;
  for (size_t i = 0; i < s->batch_count; i++) {
    const GpuBatch *b = &s->batches[i];
    if (b->kind == GPU_GROUP_BEGIN) {
      if (partial && !touches(b->bounds, repair)) {
        i = (size_t)b->end;
        continue;
      }
      if (depth == GPU_MAX_GROUPS) {
        return fail(r, "CPU group limit exceeded");
      }
      Layer *l = layer(r, depth, w, h);
      if (!l) {
        return fail(r, "CPU layer allocation failed");
      }
      targets[++depth] = l->pixels;
      float area[4] = {b->bounds[0], b->bounds[1], b->bounds[2], b->bounds[3]};
      if (partial) {
        area[0] = fmaxf(area[0], repair[0]);
        area[1] = fmaxf(area[1], repair[1]);
        area[2] = fminf(area[2], repair[2]);
        area[3] = fminf(area[3], repair[3]);
      }
      int rect[4];
      physical(area, sx, sy, w, h, rect);
      fill(l->pixels, w, rect, 0);
      continue;
    }
    if (partial && b->kind != GPU_GROUP_END && !touches(b->extent, repair)) {
      continue;
    }
    p.tex = NULL;
    p.layer = 0;
    if (b->kind == GPU_GROUP_END) {
      if (!depth) {
        return fail(r, "CPU group mismatch");
      }
      if (b->effect && b->count) {
        const float *box = s->vertices[b->first].box;
        float held[4] = {box[0], box[1], box[0] + box[2], box[1] + box[3]};
        int rect[4];
        physical(held, sx, sy, w, h, rect);
        if (!effect_apply(targets[depth], targets[depth - 1], w, rect, b->effect,
                          b->sigma * sx, b->shift[0] * sx, b->shift[1] * sy)) {
          return fail(r, "CPU effect allocation failed");
        }
      }
      p.tex = (const unsigned char *)targets[depth--];
      p.layer = 1;
      p.tw = w;
      p.th = h;
      p.tbytes = 4;
    } else if (b->kind == GPU_THREE) {
      return fail(r, "Three views need the GPU renderer");
    } else if (b->texture >= 0) {
      const GpuTexture *t = &s->textures[b->texture];
      if (t->image && t->image->fragment) {
        return fail(r, "Fragment shaders need the GPU renderer");
      }
      p.tex = t->image ? t->image->pixels : t->pixels;
      p.tw = t->width;
      p.th = t->height;
      p.tbytes = (int)gpu_pixel_bytes(t->mask);
      if (!p.tex || p.tw <= 0 || p.th <= 0) {
        return fail(r, "invalid scene texture");
      }
    }
    if (!b->count) {
      continue;
    }
    Clipping settled;
    settle_clips(s, b, sx, sy, w, h, &settled);
    int area[4] = {0, 0, w, h};
    if (settled.cut) {
      memcpy(area, settled.area, sizeof area);
    }
    p.area[0] = area[0] > scissor[0] ? area[0] : scissor[0];
    p.area[1] = area[1] > scissor[1] ? area[1] : scissor[1];
    p.area[2] = area[2] < scissor[2] ? area[2] : scissor[2];
    p.area[3] = area[3] < scissor[3] ? area[3] : scissor[3];
    if (p.area[2] <= p.area[0] || p.area[3] <= p.area[1]) {
      continue;
    }
    p.px = targets[depth];
    p.simple = settled.plain;
    p.clip_count = settled.plain ? 0 : settled.count;
    for (int c = 0; c < p.clip_count; c++) {
      p.clips[c] = &b->clips[settled.keep[c]];
    }
    for (int v = b->first; v + 6 <= b->first + b->count; v += 6) {
      draw_quad(&p, &s->vertices[v]);
    }
  }
  if (depth) {
    return fail(r, "CPU group unclosed");
  }
  return 0;
}

int gpu_raster_draw(GpuRaster *r, const GpuScene *s, int force) {
  if (!r || !s) {
    return -1;
  }
  r->shift = 0;
  if (r->drawn_id && r->drawn_id == s->id && !force) {
    return 0;
  }
  r->error[0] = 0;
  r->drawn_id = 0;
  const GpuCapture *capture = &s->capture;
  int sized = capture->output_width > 0 && capture->output_height > 0;
  int w = r->output_w ? r->output_w : sized ? capture->output_width : s->width;
  int h = r->output_h ? r->output_h : sized ? capture->output_height : s->height;
  if (w <= 0 || h <= 0 || (size_t)w > SIZE_MAX / 4 / (size_t)h) {
    return fail(r, "invalid CPU frame size");
  }
  if (r->frame_w != w || r->frame_h != h) {
    free(r->frame);
    r->frame = malloc((size_t)w * h * sizeof *r->frame);
    r->frame_w = r->frame ? w : 0;
    r->frame_h = r->frame ? h : 0;
    r->previous_valid = 0;
    if (!r->frame) {
      return fail(r, "CPU frame allocation failed");
    }
  }
  float span[2];
  gpu_scene_span(s, span);
  float sx = w / span[0], sy = h / span[1];
  int forms = measure_forms(r, s, sy);
  r->forms_count = forms ? s->vertex_count / 6 : 0;
  float changed[4], repair[4];
  /* A stretched box shows its contents elsewhere than they were drawn. */
  int partial = !force && !s->stretched && changes(r, s, w, h, changed);
  if (!partial) {
    changed[0] = changed[1] = 0;
    changed[2] = span[0];
    changed[3] = span[1];
  }
  memcpy(repair, changed, sizeof repair);
  r->damaged = partial;
  physical(changed, sx, sy, w, h, r->damage);
  if (partial && !(repair[2] > repair[0] && repair[3] > repair[1])) {
    if (!remember(r, s, w, h)) {
      return fail(r, "CPU damage state allocation failed");
    }
    r->drawn_id = s->id;
    return 0;
  }
  int scissor[4] = {0, 0, w, h};
  Shift plan;
  if (partial && forms && plan_shift(r, s, r->match, sx, sy, w, h, changed, &plan)) {
    shift_frame(r->frame, w, plan.port, plan.dy);
    int *box = r->damage;
    memcpy(box, plan.port, sizeof plan.port);
    for (int i = 0; i < plan.spots.count; i++) {
      const int *spot = plan.spots.rect[i];
      if (paint(r, s, w, h, sx, sy, spot, 1) < 0) {
        r->previous_valid = 0;
        return -1;
      }
      box[0] = spot[0] < box[0] ? spot[0] : box[0];
      box[1] = spot[1] < box[1] ? spot[1] : box[1];
      box[2] = spot[2] > box[2] ? spot[2] : box[2];
      box[3] = spot[3] > box[3] ? spot[3] : box[3];
    }
    r->shift = plan.dy;
  } else {
    if (partial) {
      physical(repair, sx, sy, w, h, scissor);
    }
    if (paint(r, s, w, h, sx, sy, scissor, partial) < 0) {
      return -1;
    }
  }
  if (!remember(r, s, w, h)) {
    return fail(r, "CPU damage state allocation failed");
  }
  r->drawn_id = s->id;
  return 1;
}
