#include "gpu_view.h"
#include "gpu_capture.h"
#include "refresh.h"
#include "../../bundle_format.h"
#include "../../platform.h"
#include "../../runtime/threading.h"
#include "../gpu/pace.h"
#include "../gpu/raster.h"
#include "../../ui/damage.h"
#include "../../zx/frames.h"
#include <dwmapi.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How long the CPU's frame outlives its last draw. The window keeps showing it, so
 * an idle window gives it back and draws in full on the next scene or expose. */
enum { CPU_FRAME_IDLE = 1000 };

/* How long after a vertical blank the desktop compositor has taken the window's
 * picture: it composes right after the blank, for the one that follows. */
#define COMPOSE_LEAD 1.5

struct WindowsGpuView {
  ZxExecutor *executor;
  const GpuCapture *capture; /* the host keeps it current as the window moves */
  GpuRenderHost host;
  void (*render_close)(void);
  UiDamage damage;
  HWND window;
  WindowsGpu *context;
  GpuRenderer *renderer;
  int cpu;           /* raster.c draws, and GDI shows its frame */
  GpuRaster *raster; /* instead of CONTEXT and RENDERER */
  GpuScene *scene;
  GpuPace pace;
  HMONITOR monitor; /* whose refresh INTERVAL is */
  double interval;  /* for PACE, under LOCK */
  int moving;       /* the last scene had moving views */
  char failure[256];
  pthread_mutex_t lock;
  GpuScene *pending, **discard;
  size_t discards, discard_capacity;
  GpuHold hold;
  COLORREF gutter; /* the page's background, for window pixels the frame lacks */
  int queued, force, failed;
  int hovered;  /* the pointer is over the window, so a wheel may come */
  int held_idle; /* the idle alarm fired while the pointer was inside */
  int released; /* the idle CPU frame was given back: the next draw is a whole one */
  char error[256];
  WindowsRefresh refresh;
};

static void take_discards(WindowsGpuView *view, GpuScene ***scenes, size_t *count) {
  *scenes = view->discard;
  *count = view->discards;
  view->discard = NULL;
  view->discards = view->discard_capacity = 0;
}

static void destroy_scenes(GpuScene **scenes, size_t count) {
  for (size_t i = 0; i < count; i++) {
    gpu_scene_destroy(scenes[i]);
  }
  free(scenes);
}

static int buffer_age(void *user) {
  WindowsGpuView *view = user;
  return windows_gpu_buffer_age(view->context);
}

static void open_render(void *payload) {
  WindowsGpuView *view = payload;
  if (view->cpu) {
    view->raster = gpu_raster_create(view->failure, sizeof view->failure);
    return;
  }
  view->context = windows_gpu_open(view->window, view->failure, sizeof view->failure);
  if (!view->context) {
    return;
  }
  view->host.user = view;
  view->host.buffer_age = buffer_age;
  view->renderer =
      gpu_renderer_create(&view->host, view->failure, sizeof view->failure);
  if (!view->renderer) {
    windows_gpu_close(view->context);
    view->context = NULL;
  }
}

static void late_render(void *payload);

/* A wheel turns on the window the pointer is over, and its first notch should move
 * the frame, not draw it anew: while the pointer stays, so does the frame. */
static void idle_render(void *payload) {
  WindowsGpuView *view = payload;
  pthread_mutex_lock(&view->lock);
  int hovered = view->hovered;
  view->held_idle = hovered;
  view->released = !hovered;
  pthread_mutex_unlock(&view->lock);
  if (hovered) {
    return; /* Leaving the window rearms the idle timer without polling. */
  }
  gpu_raster_release(view->raster);
}

/* Copies the rows of RECT (left, top, width, height; NULL: all) of the CPU's frame to
 * the window. A window that has grown past the frame shows GUTTER there, as Chromium
 * does until its next frame, not what Windows left in those pixels. */
static int present_cpu(WindowsGpuView *view, const int *rect, COLORREF gutter,
                       char *error, size_t capacity) {
  int w, h;
  const uint32_t *pixels = gpu_raster_pixels(view->raster, &w, &h);
  if (!pixels) {
    return 1;
  }
  int r[4] = {0, 0, w, h};
  if (rect) {
    memcpy(r, rect, sizeof r);
  }
  if (r[2] <= 0 || r[3] <= 0) {
    return 1;
  }
  /* A top-down picture of just those rows, so that no source origin is in doubt. */
  BITMAPINFO info = {.bmiHeader = {.biSize = sizeof info.bmiHeader,
                                   .biWidth = w,
                                   .biHeight = -r[3],
                                   .biPlanes = 1,
                                   .biBitCount = 32,
                                   .biCompression = BI_RGB}};
  HDC dc = GetDC(view->window);
  int shown = dc && SetDIBitsToDevice(dc, r[0], r[1], (DWORD)r[2], (DWORD)r[3], r[0], 0,
                                      0, (UINT)r[3], pixels + (size_t)r[1] * w, &info,
                                      DIB_RGB_COLORS) != 0;
  RECT client;
  if (shown && !rect && GetClientRect(view->window, &client) &&
      (client.right > w || client.bottom > h)) {
    SelectObject(dc, GetStockObject(DC_BRUSH));
    SetDCBrushColor(dc, gutter);
    RECT right = {w, 0, client.right, client.bottom};
    RECT bottom = {0, h, w < client.right ? w : client.right, client.bottom};
    FillRect(dc, &right, GetStockObject(DC_BRUSH));
    FillRect(dc, &bottom, GetStockObject(DC_BRUSH));
  }
  if (dc) {
    ReleaseDC(view->window, dc);
  }
  if (!shown) {
    snprintf(error, capacity, "cannot show the CPU frame (error %lu)", GetLastError());
  }
  return shown;
}

static void render(WindowsGpuView *view, int late) {
  GpuScene **discard;
  size_t discards;
  pthread_mutex_lock(&view->lock);
  GpuScene *next = view->pending;
  int force = view->force, failed = view->failed;
  GpuHold hold = view->hold;
  COLORREF gutter = view->gutter;
  view->pace.interval = view->interval;
  view->pending = NULL;
  view->held_idle = 0; /* This render owns the next alarm, including a paced frame. */
  view->force = view->queued = 0;
  take_discards(view, &discard, &discards);
  pthread_mutex_unlock(&view->lock);
  destroy_scenes(discard, discards);
  char error[256] = "";
  int result = 0;
  if (failed) {
    gpu_scene_destroy(next);
    return;
  }
  if (!view->renderer && !view->raster) {
    result = -1;
    snprintf(error, sizeof error, "%s",
             view->failure[0] ? view->failure : "GPU renderer is unavailable");
    gpu_scene_destroy(next);
  } else {
    GpuScene *scene = next ? next : view->scene;
    int show = 1;
    if (next) {
      show = gpu_pace_scene(&view->pace, next, &hold) || force;
    } else if (late) {
      show = gpu_pace_due(&view->pace, scene, zx_executor_clock(), &hold);
    }
    if (scene && show) {
      /* The CPU's frame outlives a present: an expose only shows it again, until
       * idle_render released it. */
      result = view->raster ? gpu_raster_draw(view->raster, scene, 0)
                            : gpu_renderer_draw(view->renderer, scene, 0, force);
      if (result > 0 && view->raster) {
        pthread_mutex_lock(&view->lock);
        view->released = 0;
        pthread_mutex_unlock(&view->lock);
      }
    }
    if (result < 0) {
      if (view->raster) {
        snprintf(error, sizeof error, "%s", gpu_raster_error(view->raster));
        gpu_raster_forget(view->raster);
      } else {
        snprintf(error, sizeof error, "%s", gpu_renderer_error(view->renderer));
        gpu_renderer_forget(view->renderer);
      }
    }
    if (next) {
      gpu_scene_destroy(view->scene);
      view->scene = next;
    }
    double due = gpu_pace_next(&view->pace, view->scene, &hold);
    if (!due && view->raster) {
      zx_executor_alarm(view->executor, zx_executor_clock() + CPU_FRAME_IDLE,
                        idle_render, view);
    } else {
      zx_executor_alarm(view->executor, due, late_render, view);
    }
    int damage[4];
    if (view->raster) {
      int partial = result > 0 && !force && gpu_raster_damage(view->raster, damage);
      if (result >= 0 && (result > 0 || force) &&
          !present_cpu(view, partial ? damage : NULL, gutter, error, sizeof error)) {
        result = -1;
      }
    } else if (result > 0 &&
               !windows_gpu_present_region(
                   view->context,
                   gpu_renderer_damage(view->renderer, damage) ? damage : NULL, error,
                   sizeof error)) {
      result = -1;
    }
  }
  if (result < 0) {
    pthread_mutex_lock(&view->lock);
    view->failed = 1;
    snprintf(view->error, sizeof view->error, "%s", error);
    pthread_mutex_unlock(&view->lock);
  }
}

static void draw_render(void *payload) {
  render(payload, 0);
}

static void late_render(void *payload) {
  render(payload, 1);
}

static void close_render(void *payload) {
  WindowsGpuView *view = payload;
  GpuScene **discard;
  size_t discards;
  pthread_mutex_lock(&view->lock);
  GpuScene *pending = view->pending;
  view->pending = NULL;
  take_discards(view, &discard, &discards);
  pthread_mutex_unlock(&view->lock);
  /* The next frame's alarm would draw the scene and renderer freed here. */
  zx_executor_alarm(view->executor, 0, NULL, NULL);
  if (view->renderer && view->render_close) {
    view->render_close();
  }
  gpu_renderer_destroy(view->renderer);
  gpu_raster_destroy(view->raster);
  gpu_scene_destroy(view->scene);
  gpu_scene_destroy(pending);
  destroy_scenes(discard, discards);
  windows_gpu_close(view->context);
}

/* Milliseconds between two refreshes of MONITOR, 0 when Windows does not say. The
 * display configuration has the exact rate (59.94 Hz, not 59); the display mode only
 * whole hertz. */
static double monitor_interval(HMONITOR monitor) {
  MONITORINFOEXW info = {.cbSize = sizeof info};
  if (!monitor || !GetMonitorInfoW(monitor, (MONITORINFO *)&info)) {
    return 0;
  }
  double interval = 0;
  UINT32 paths = 0, modes = 0;
  if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &paths, &modes) ==
          ERROR_SUCCESS &&
      paths && modes) {
    DISPLAYCONFIG_PATH_INFO *path = calloc(paths, sizeof *path);
    DISPLAYCONFIG_MODE_INFO *mode = calloc(modes, sizeof *mode);
    if (path && mode &&
        QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &paths, path, &modes, mode, NULL) ==
            ERROR_SUCCESS) {
      for (UINT32 i = 0; i < paths && !interval; i++) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source = {
            .header = {.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME,
                       .size = sizeof source,
                       .adapterId = path[i].sourceInfo.adapterId,
                       .id = path[i].sourceInfo.id}};
        DISPLAYCONFIG_RATIONAL rate = path[i].targetInfo.refreshRate;
        double ms = windows_frame_ms(rate.Numerator, rate.Denominator);
        if (ms && DisplayConfigGetDeviceInfo(&source.header) == ERROR_SUCCESS &&
            !wcscmp(source.viewGdiDeviceName, info.szDevice)) {
          interval = ms;
        }
      }
    }
    free(path);
    free(mode);
  }
  DEVMODEW current = {.dmSize = sizeof current};
  if (!interval &&
      EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &current)) {
    interval = windows_frame_ms(current.dmDisplayFrequency, 1);
  }
  return interval;
}

/* Frames follow the refresh of the monitor that shows most of the window: the render
 * thread's pace, and the UI's tick through zx_ui_frame_interval. */
static void follow_monitor(WindowsGpuView *view, int force) {
  HMONITOR monitor = MonitorFromWindow(view->window, MONITOR_DEFAULTTONEAREST);
  if (!force && monitor == view->monitor) {
    return;
  }
  view->monitor = monitor;
  double interval = monitor_interval(monitor);
  if (!interval) {
    interval = 1000.0 / 60;
  }
  pthread_mutex_lock(&view->lock);
  view->interval = interval;
  pthread_mutex_unlock(&view->lock);
  view->refresh = (WindowsRefresh){0};
  zx_ui_frame_phase(0);
  zx_ui_frame_interval(interval);
}

/* Tells the UI where the display is in its refresh, as the compositor reports it
 * (dwmapi, loaded on first use; Chromium reads the same, ui/gl/vsync_provider_win.cc),
 * in the frame clock: a frame begun right after the compositor took the last picture
 * has the whole refresh to be drawn and presented before it takes the next, so every
 * refresh shows one new picture, none two and none the old one again. A compositor
 * that tells of another refresh rate than the monitor's, or nothing, is left alone:
 * the UI then keeps its own cadence. So is one whose blanks do not keep to the
 * refresh: an idle desktop's compositor wakes on a timer, some 15 ms apart, and
 * reports those times; while it composes every refresh they fall a whole number of
 * refreshes apart, three in a row before the UI follows them. */
static void follow_compositor(WindowsGpuView *view) {
  typedef HRESULT(WINAPI * TimingFn)(HWND, DWM_TIMING_INFO *);
  static TimingFn timing;
  static LARGE_INTEGER frequency;
  static int loaded;
  if (!loaded) {
    loaded = 1;
    HMODULE dwmapi = LoadLibraryExW(L"dwmapi.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (dwmapi) {
      timing = (TimingFn)(void (*)(void))GetProcAddress(dwmapi,
                                                        "DwmGetCompositionTimingInfo");
    }
    QueryPerformanceFrequency(&frequency);
  }
  DWM_TIMING_INFO info = {.cbSize = sizeof info};
  LARGE_INTEGER counter;
  if (!timing || !frequency.QuadPart || timing(NULL, &info) != S_OK ||
      !QueryPerformanceCounter(&counter)) {
    view->refresh = (WindowsRefresh){0};
    zx_ui_frame_phase(0);
    return;
  }
  double period = (double)info.qpcRefreshPeriod * 1000 / (double)frequency.QuadPart;
  if (fabs(period - view->interval) > view->interval / 50) {
    view->refresh = (WindowsRefresh){0};
    zx_ui_frame_phase(0);
    return;
  }
  int sampled = windows_refresh_sample(&view->refresh, info.qpcVBlank,
                                        info.qpcRefreshPeriod);
  if (sampled <= 0) {
    if (!sampled) {
      zx_ui_frame_phase(0);
    }
    return;
  }
  /* The counter and the frame clock run alike; only their origins may differ. */
  double blank =
      zx_executor_clock() + ((double)info.qpcVBlank - (double)counter.QuadPart) * 1000 /
                                (double)frequency.QuadPart;
  zx_ui_frame_phase(blank + COMPOSE_LEAD);
}

static int queue_draw(WindowsGpuView *view) {
  if (view->queued) {
    return 0;
  }
  if (zx_executor_submit(view->executor,
                         (ZxTask){.run = draw_render, .payload = view})) {
    return -1;
  }
  view->queued = 1;
  return 0;
}

static void copy_error(char *error, size_t capacity, const char *message) {
  if (error && capacity) {
    snprintf(error, capacity, "%s", message);
  }
}

/* Whether the CPU draws: ZIRAN_RENDERER=cpu or gpu decides, else the image's [app]
 * renderer (RENDERER), else the program's own setting. */
static int cpu_renderer(int renderer) {
  const char *chosen = getenv("ZIRAN_RENDERER");
  if (chosen && *chosen) {
    if (!strcmp(chosen, "cpu") || !strcmp(chosen, "gpu")) {
      return chosen[0] == 'c';
    }
    fprintf(stderr, "windows: ZIRAN_RENDERER is gpu or cpu, not %s\n", chosen);
  }
  return renderer ? renderer == PlatformRendererCpu : windows_renderer_cpu;
}

WindowsGpuView *windows_gpu_view_open(HWND window, const GpuCapture *capture,
                                      const GpuRenderHost *host,
                                      void (*render_close)(void), int renderer,
                                      char *error, size_t capacity) {
  WindowsGpuView *view = calloc(1, sizeof *view);
  if (!view) {
    copy_error(error, capacity, "cannot allocate GPU view");
    return NULL;
  }
  view->capture = capture;
  if (host) {
    view->host = *host;
  }
  view->render_close = render_close;
  view->window = window;
  view->cpu = cpu_renderer(renderer);
  if (!view->cpu && !windows_gpu_library()) {
    copy_error(error, capacity, "GPU rendering requires av_libglesv2.dll");
    free(view);
    return NULL;
  }
  pthread_mutex_init(&view->lock, NULL);
  view->pace.interval = view->interval = 1000.0 / 60;
  ZxExecutorConfig config = {.workers = 1, .capacity = 2, .name = "zx-render"};
  view->executor = zx_executor_create(&config);
  if (!view->executor) {
    copy_error(error, capacity, "cannot create GPU render thread");
    pthread_mutex_destroy(&view->lock);
    free(view);
    return NULL;
  }
  if (zx_executor_submit(view->executor,
                         (ZxTask){.run = open_render, .payload = view})) {
    copy_error(error, capacity, "GPU initialization dispatch failed");
    zx_executor_destroy(view->executor);
    pthread_mutex_destroy(&view->lock);
    free(view);
    return NULL;
  }
  return view;
}

static void drawn(void *payload) {
  (void)payload;
}

/* EXPOSED 1 shows the frame again even if nothing changed; 2 also waits until it is
 * on the window (the size loop of a dragged frame shows the window when WM_SIZE
 * returns). */
int windows_gpu_view_draw(WindowsGpuView *view, const App *app, int exposed,
                          char *error, size_t capacity) {
  if (!view || !app) {
    copy_error(error, capacity, "invalid GPU view or app");
    return -1;
  }
  pthread_mutex_lock(&view->lock);
  int failed = view->failed;
  if (failed) {
    copy_error(error, capacity, view->error);
  }
  pthread_mutex_unlock(&view->lock);
  if (failed) {
    return -1;
  }
  follow_monitor(view, 0);
  follow_compositor(view);
  AppClip damage;
  int changed = ui_damage_update(&view->damage, app, &damage);
  /* Moving views may have left the places of the last scene. */
  int moving = app_ahead_moves(app->ahead);
  changed |= moving || view->moving;
  if (!changed && !exposed) {
    return 0;
  }
  view->moving = moving;
  GpuScene *next = NULL;
  if (changed) {
    /* Glyph pages would copy the text masks the CPU can read in place. */
    GpuCapture capture = *view->capture;
    capture.own_masks = view->cpu;
    next = windows_gpu_capture_scene(app, &capture, error, capacity);
    if (!next) {
      view->damage.valid = 0;
      return -1;
    }
  }
  pthread_mutex_lock(&view->lock);
  int stored = 1;
  if (next && view->pending) {
    if (view->discards == view->discard_capacity) {
      size_t grown = view->discard_capacity ? view->discard_capacity * 2 : 4;
      GpuScene **list = realloc(view->discard, grown * sizeof *list);
      if (list) {
        view->discard = list;
        view->discard_capacity = grown;
      }
    }
    stored = view->discards < view->discard_capacity;
    if (stored) {
      view->discard[view->discards++] = view->pending;
    }
  }
  if (stored && next) {
    view->pending = next;
    view->hold.owners = 0;
  }
  view->force |= exposed != 0;
  unsigned long bg = app->bg;
  unsigned alpha = bg == STYLE_TRANSPARENT ? 0 : style_background_alpha(bg);
  view->gutter = RGB(((bg >> 16) & 255) * alpha / 255, ((bg >> 8) & 255) * alpha / 255,
                     (bg & 255) * alpha / 255);
  int queued = stored ? queue_draw(view) : -1;
  pthread_mutex_unlock(&view->lock);
  if (exposed > 1 && queued == 0 && zx_executor_call(view->executor, drawn, NULL)) {
    view->damage.valid = 0;
    copy_error(error, capacity, "Cannot wait for the resized frame");
    return -1;
  }
  if (!stored) {
    gpu_scene_destroy(next);
    view->damage.valid = 0;
    copy_error(error, capacity, "out of memory for GPU scenes");
    return -1;
  }
  if (queued < 0) {
    view->damage.valid = 0;
    copy_error(error, capacity, "GPU submission dispatch failed");
    return -1;
  }
  return 1;
}

double windows_gpu_view_hold(WindowsGpuView *view, int owner) {
  pthread_mutex_lock(&view->lock);
  double time = zx_executor_clock();
  gpu_hold_add(&view->hold, owner, time);
  pthread_mutex_unlock(&view->lock);
  return time;
}

void windows_gpu_view_present(WindowsGpuView *view) {
  pthread_mutex_lock(&view->lock);
  view->force = 1;
  queue_draw(view);
  pthread_mutex_unlock(&view->lock);
}

/* The frame of a window that the pointer arrives at comes back before the first
 * notch, drawn in the idle moment of the arrival. */
void windows_gpu_view_hover(WindowsGpuView *view, int inside) {
  if (!view || !view->cpu) {
    return;
  }
  pthread_mutex_lock(&view->lock);
  int arrived = inside && !view->hovered && view->released;
  view->hovered = inside;
  if (!inside && view->held_idle) {
    view->held_idle = 0;
    zx_executor_alarm(view->executor, zx_executor_clock() + CPU_FRAME_IDLE, idle_render,
                      view);
  }
  if (arrived) {
    view->force = 1;
    queue_draw(view);
  }
  pthread_mutex_unlock(&view->lock);
}

void windows_gpu_view_invalidate(WindowsGpuView *view, int display_changed) {
  if (view) {
    view->damage.valid = 0;
    if (display_changed) {
      follow_monitor(view, 1);
    }
  }
}

void windows_gpu_view_close(WindowsGpuView *view) {
  if (!view) {
    return;
  }
  zx_executor_call(view->executor, close_render, view);
  zx_executor_destroy(view->executor);
  pthread_mutex_destroy(&view->lock);
  ui_damage_dispose(&view->damage);
  free(view);
}
