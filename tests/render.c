#include "../gpu/scene.h"
#include "../android/graphics_memory.h"
#include "../../ui/image_draw.h"
#include <assert.h>
#include <limits.h>

/* Record the layout coordinates passed to each drawing primitive. */
static int count, snapped;
static float tops[4];

static int record_line(GpuBuilder *builder, float x, float y, float w, float h,
                       unsigned long color) {
  assert(!builder && x == 13 && w == 7 && h == 1 && color == 0x123456);
  assert(count < 4);
  tops[count++] = y;
  snapped++;
  return 1;
}

static int record_rect(GpuBuilder *builder, float x, float y, float w, float h,
                       float radius, float border, unsigned long color,
                       unsigned long edge) {
  assert(!radius && !border && !edge);
  snapped--;
  return record_line(builder, x, y, w, h, color);
}

#define gpu_builder_line record_line
#define gpu_builder_rect record_rect
#include "../gpu/decoration.h"

static void decorations(void) {
  AppText text = {.x = 10,
                  .y = 5,
                  .clip_x = 13,
                  .clip_y = 5,
                  .clip_w = 7,
                  .clip_h = 20,
                  .decoration = DECORATION_LINES,
                  .decoration_color = 0x123456};
  assert(gpu_text_decoration(NULL, &text, 9, 4, 20, 0, 11));
  assert(count == 3 && !snapped && tops[0] == 17 && tops[1] == 11 && tops[2] == 5);
  text.underline_offset_set = 1;
  for (int offset = -3; offset <= 3; offset += 3) {
    count = snapped = 0;
    text.underline_offset = offset;
    assert(gpu_text_decoration(NULL, &text, 9, 4, 20, 1, 11));
    assert(count == 3 && snapped == 3 && tops[0] == 14 + offset && tops[1] == 11 &&
           tops[2] == 5);
  }
  text.clip_y = 6;
  text.clip_h = 11;
  count = 0;
  assert(gpu_text_decoration(NULL, &text, 9, 4, 20, 1, 11));
  assert(count == 1 && tops[0] == 11);
  text.decoration = DECORATION_DOUBLE | DECORATION_OVERLINE;
  count = 0;
  assert(gpu_text_decoration(NULL, &text, 9, 4, 20, 1, 11));
  assert(count == 1 && tops[0] == 8);
}

static void pictures(void) {
  AppImage image = {.x = 4,
                    .y = 8,
                    .w = 100,
                    .h = 100,
                    .object_fit = OBJECT_NONE,
                    .object_x = 50,
                    .object_y = 50};
  assert(gpu_picture_reduction(&image, 800, 200) == 1);
  ImagePlacement fit = image_placement(&image, 0, 0, 800, 200, 0);
  assert(fit.sx == 350 && fit.sy == 50 && fit.sw == 100 && fit.sh == 100);
  assert(fit.box[0] == 4 && fit.box[1] == 8 && fit.box[2] == 100 && fit.box[3] == 100);
  image.object_fit = OBJECT_SCALE_DOWN;
  assert(gpu_picture_reduction(&image, 800, 200) == 8);
  assert(gpu_picture_reduction(&image, 200, 799) == 4);
  fit = image_placement(&image, 0, 0, 800, 200, 0);
  assert(fit.sw == 800 && fit.sh == 200 && fit.box[2] == 100 && fit.box[3] == 25);
  assert(gpu_picture_reduction(&image, 40, 20) == 1);
  fit = image_placement(&image, 0, 0, 40, 20, 0);
  assert(fit.box[0] == 34 && fit.box[1] == 48 && fit.box[2] == 40 && fit.box[3] == 20);
  image.w = 1;
  assert(gpu_picture_reduction(&image, INT_MAX, 1) == 1 << 30);
  image.sw = 20;
  image.sh = 10;
  assert(gpu_picture_reduction(&image, 800, 200) == 1);
}

int main(void) {
  const size_t mib = 1u << 20;
  for (uint64_t gb = 2; gb <= 4; gb++) {
    AndroidGraphicsBudget budget = android_graphics_budget(gb << 30);
    assert(budget.pictures + budget.textures <= 48 * mib);
    assert(budget.pictures >= 8 * mib && budget.textures >= 22 * mib);
  }
  AndroidGraphicsBudget large = android_graphics_budget(UINT64_C(8) << 30);
  assert(large.pictures == 44 * mib && large.textures == 48 * mib);
  pictures();
  decorations();
  return 0;
}
