/* The pump owns XIDs. The UI thread owns views, and retires a view before
 * telling the pump to release its drawable. Never retain scene pointers. */
static struct {
  Window window;
  unsigned serial;
  int x, y;
} panel_hosts[APP_PANELS];

typedef struct {
  X11GpuView *view;
  GpuCapture capture;
  unsigned serial, raise;
  AppClip box;
} PanelView;

static PanelView panel_views[APP_PANELS];

typedef struct {
  int slot, raise;
  const AppPanel *panel;
  PictureRequest target;
} PanelRequest;

static void panel_host(void *payload) {
  PanelRequest *request = payload;
  int i = request->slot;
  Window win = panel_hosts[i].window;
  Display *d = x11.d;
  const AppPanel *p = request->panel;
  if (!p) {
    XDestroyWindow(d, win);
    panel_hosts[i].window = None;
    XFlush(d);
    return;
  }
  if (!win) {
    win = XCreateSimpleWindow(d, DefaultRootWindow(d), 48, 48, request->target.width,
                              request->target.height, 0, 0, get_pixel(x11.background));
    panel_hosts[i].window = win;
    panel_hosts[i].serial = p->serial;
    XSelectInput(d, win,
                 ExposureMask | ButtonPressMask | ButtonReleaseMask |
                     PointerMotionMask | LeaveWindowMask | EnterWindowMask |
                     KeyPressMask | StructureNotifyMask | FocusChangeMask);
    XDefineCursor(d, win, x11.cursors[x11.cursor]);
    XSetWMProtocols(d, win, &x11.wm_delete, 1);
    long pid = getpid();
    XChangeProperty(d, win, XInternAtom(d, "_NET_WM_PID", False), XA_CARDINAL, 32,
                    PropModeReplace, (unsigned char *)&pid, 1);
    XClassHint hint;
    if (XGetClassHint(d, x11.win, &hint)) {
      XSetClassHint(d, win, &hint);
      XFree(hint.res_name);
      XFree(hint.res_class);
    }
    request->target.window = win;
    snprintf(request->target.display, sizeof request->target.display, "%s",
             DisplayString(d));
  }
  panel_hosts[i].x = p->layer.box.x;
  panel_hosts[i].y = p->layer.box.y;
  if (request->raise) {
    window_title(d, win, p->title);
    XMapRaised(d, win);
    XEvent event = {0};
    event.xclient.type = ClientMessage;
    event.xclient.window = win;
    event.xclient.message_type = XInternAtom(d, "_NET_ACTIVE_WINDOW", False);
    event.xclient.format = 32;
    event.xclient.data.l[0] = 1;
    XSendEvent(d, DefaultRootWindow(d), False,
               SubstructureRedirectMask | SubstructureNotifyMask, &event);
  }
  XSync(d, False);
}

static void draw_panels(const App *a, int invalidate) {
  for (int i = 0; i < APP_PANELS; i++) {
    const AppPanel *p = a ? &a->panels[i] : NULL;
    PanelView *v = &panel_views[i];
    if (v->view && (!p || p->serial != v->serial)) {
      x11_gpu_view_close(v->view);
      x11_call(panel_host, &(PanelRequest){.slot = i});
      *v = (PanelView){0};
    }
    if (!p || !p->serial || !p->layer.box.w || !p->layer.box.h) {
      continue;
    }
    AppClip box = p->layer.box;
    char error[256];
    if (!v->view || v->raise != p->raise || memcmp(&box, &v->box, sizeof box) ||
        v->capture.scale != app.dpi / 96.f) {
      PanelRequest request = {.slot = i,
                              .panel = p,
                              .raise = !v->view || v->raise != p->raise,
                              .target = {.width = dpi_pixels(box.w, app.dpi),
                                         .height = dpi_pixels(box.h, app.dpi)}};
      x11_call(panel_host, &request);
      v->box = box;
      v->serial = p->serial;
      v->raise = p->raise;
      v->capture = *x11_gpu_capture(resolve_font);
      v->capture.picture = i + 2;
      v->capture.output_width = request.target.width;
      v->capture.output_height = request.target.height;
      if (!v->view) {
        v->view = x11_gpu_view_open(request.target.display, request.target.window,
                                    &v->capture, x11_gpu_render_host(), NULL, error,
                                    sizeof error);
        if (!v->view) {
          die_x11("cannot open panel: %s", error);
        }
      }
      x11_gpu_view_invalidate(v->view);
    }
    if (invalidate) {
      x11_gpu_view_invalidate(v->view);
    }
    if (x11_gpu_view_draw(v->view, a, 0, error, sizeof error) < 0) {
      die_x11("panel frame failed: %s", error);
    }
  }
}
