#include "icon_pixels.h"

#ifdef ZIRAN_UI
#define ZIRAN_MASCOT "src/platform/x11/capybara.png"
#endif

#ifdef ZIRAN_MASCOT
/* The standalone runner also works on machines with no Ziran installation. */
#ifdef ZIRAN_MASCOT_BYTES
/* For a compiler without .incbin: the numbers of the same file. */
static const unsigned char ziran_mascot[] = {
#include ZIRAN_MASCOT_BYTES
};
#define ziran_mascot_end (ziran_mascot + sizeof ziran_mascot)
#else
__asm__(".pushsection .rodata\n"
        "ziran_mascot:\n"
        ".incbin \"" ZIRAN_MASCOT "\"\n"
        "ziran_mascot_end:\n"
        ".popsection\n");
extern const unsigned char ziran_mascot[], ziran_mascot_end[];
#endif

static cairo_status_t read_mascot(void *context, unsigned char *data,
                                  unsigned int length) {
  const unsigned char **cursor = context;
  if ((uintptr_t)ziran_mascot_end - (uintptr_t)*cursor < length) {
    return CAIRO_STATUS_READ_ERROR;
  }
  memcpy(data, *cursor, length);
  *cursor += length;
  return CAIRO_STATUS_SUCCESS;
}
#endif

/* `ziran run` names the app of the image and its icon: PID, ID and ICON on lines of
 * their own. A program that this one starts has another PID and is not that app. */
static char *launched_app(int line) {
  const char *launch = getenv("ZIRAN_RUN_APP");
  char **lines = launch ? g_strsplit(launch, "\n", 3) : NULL;
  char *result = NULL;
  if (lines && g_strv_length(lines) == 3 && strtol(lines[0], NULL, 10) == getpid() &&
      *lines[line]) {
    result = g_strdup(lines[line]);
  }
  g_strfreev(lines);
  return result;
}

/* The app that the program file EXE is, or NULL if nothing says. Every build of the app
 * has the same name. Free it. */
static char *app_identity(const char *exe) {
  char *id = launched_app(1);
  char *dir = g_path_get_dirname(exe), *base = g_path_get_basename(exe);
  if (!id && !strcmp(base, "ziran-ui")) {
    char *file = g_build_filename(dir, "ziran-app-id", NULL);
    if (g_file_get_contents(file, &id, NULL, NULL) && !*g_strstrip(id)) {
      g_free(id);
      id = NULL;
    }
    g_free(file);
  }
  if (!id && !strcmp(base, "ui")) {
    /* An installed app: APPS/ID/revisions/NUMBER/ui. */
    char **parts = g_strsplit(exe, "/", -1);
    guint count = g_strv_length(parts);
    if (count > 4 && !strcmp(parts[count - 3], "revisions")) {
      id = g_strdup(parts[count - 4]);
    }
    g_strfreev(parts);
  }
  g_free(dir);
  g_free(base);
  return id;
}

static void window_identity(Display *display, Window window,
                            const char *explicit_class) {
  char *exe = g_file_read_link("/proc/self/exe", NULL);
  char *dir = g_path_get_dirname(exe ? exe : "/");
  char *base = g_path_get_basename(exe ? exe : "ziran");
  const char *id = explicit_class;
  if (!id || !*id) {
    id = getenv("ZIRAN_DESKTOP_ID");
  }
  if (!id || !*id) {
    id = getenv("ZIRAN_INSTALLED_APP");
  }
  char *package = NULL;
  if (!id || !*id) {
    id = package = app_identity(exe ? exe : "/");
  }
  if (!id || !*id) {
    id = base;
  }
  XClassHint hint = {(char *)id, (char *)id};
  XSetClassHint(display, window, &hint);
  XChangeProperty(display, window, XInternAtom(display, "_GTK_APPLICATION_ID", False),
                  XInternAtom(display, "UTF8_STRING", False), 8, PropModeReplace,
                  (const unsigned char *)id, strlen(id));
  char *name = g_strconcat(strrchr(id, '/') ? strrchr(id, '/') + 1 : id, ".png", NULL);
  const char *override = getenv("ZIRAN_DESKTOP_ICON");
  char *launched = launched_app(2);
  char *paths[] = {
      g_strdup(override && g_path_is_absolute(override) ? override : ""),
      launched ? launched : g_strdup(""),
      g_build_filename(dir, "ziran-icon.png", NULL),
      g_build_filename(dir, "assets", "icon.png", NULL),
      g_build_filename(g_get_user_data_dir(), "icons/hicolor/512x512/apps", name, NULL),
      g_build_filename(g_get_user_data_dir(), "icons/hicolor/256x256/apps", name, NULL),
      g_build_filename(g_get_user_data_dir(), "icons/hicolor/512x512/apps",
                       "org.ziran_lang.capybara.png", NULL)};
  gboolean found = FALSE;
  for (size_t i = 0; i < G_N_ELEMENTS(paths); i++) {
    if (!found && g_file_test(paths[i], G_FILE_TEST_IS_REGULAR)) {
      cairo_surface_t *icon = cairo_image_surface_create_from_png(paths[i]);
      if (cairo_surface_status(icon) == CAIRO_STATUS_SUCCESS) {
        publish_icon(display, window, icon);
        found = TRUE;
      }
      cairo_surface_destroy(icon);
    }
    g_free(paths[i]);
  }
#ifdef ZIRAN_MASCOT
  if (!found) {
    const unsigned char *cursor = ziran_mascot;
    cairo_surface_t *icon =
        cairo_image_surface_create_from_png_stream(read_mascot, &cursor);
    if (cairo_surface_status(icon) == CAIRO_STATUS_SUCCESS) {
      publish_icon(display, window, icon);
    }
    cairo_surface_destroy(icon);
  }
#endif
  g_free(name);
  g_free(package);
  g_free(base);
  g_free(dir);
  g_free(exe);
}
