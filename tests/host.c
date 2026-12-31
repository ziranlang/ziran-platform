#define _POSIX_C_SOURCE 200809L
#include "../files.h"
#include "../streams.h"
#include "../windows/refresh.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(expr)                                                                    \
  do {                                                                                 \
    if (!(expr)) {                                                                     \
      fprintf(stderr, "%s:%d: failed: %s\n", __FILE__, __LINE__, #expr);               \
      exit(EXIT_FAILURE);                                                              \
    }                                                                                  \
  } while (0)

static void paths(void) {
  char path[] = "/one//two/";
  CHECK(host_parent(path) && !strcmp(path, "/one"));
  CHECK(host_parent(path) && !strcmp(path, "/"));
  CHECK(!host_parent(path) && !strcmp(path, "/"));
  char leaf[] = "one";
  CHECK(!host_parent(leaf) && !strcmp(leaf, "one"));
}

static void stream_round_trip(size_t size) {
  unsigned char input[8193];
  for (size_t i = 0; i < size; i++) {
    input[i] = (unsigned char)i;
  }
  FILE *stream = host_stream_input(input, size);
  CHECK(stream != NULL);
  CHECK(fgetc(stream) == (size ? 0 : EOF));
  char *output = NULL;
  size_t length = 0;
  CHECK(host_stream_finish(stream, &output, &length) == 0);
  CHECK(output && length == size && output[length] == '\0');
  CHECK(!memcmp(output, input, size));
  free(output);
}

static void tree(void) {
  CHECK(host_mkdirs("source/empty/nested") == 0);
  FILE *file = host_fopen("source/data", "wb");
  CHECK(file != NULL);
  const char payload[] = "a\0b";
  CHECK(fwrite(payload, 1, sizeof(payload), file) == sizeof(payload));
  CHECK(fclose(file) == 0);

  char **names;
  CHECK(host_list("source", &names) == 2);
  CHECK(!strcmp(names[0], "data") && !strcmp(names[1], "empty"));
  free(names[0]);
  free(names[1]);
  free(names);

  CHECK(host_copy_tree("source", "copy") == 0);
  CHECK(host_same_file("source/data", "copy/data") == 0);
  CHECK(host_exists("copy/empty/nested"));
  CHECK(host_prune_empty("copy") == 0);
  CHECK(!host_exists("copy/empty"));
  CHECK(symlink("../copy", "source/link") == 0);
  CHECK(symlink("data", "source/alias") == 0);
  size_t length;
  CHECK(host_map_regular("source/alias", &length) == NULL);
  CHECK(host_copy_tree("source", "rejected") == -1 && errno == EINVAL);
  CHECK(host_remove_tree("source") == 0);
  CHECK(!host_exists("source"));
  const char *view = host_map_regular("copy/data", &length);
  CHECK(view && length == sizeof(payload) && !memcmp(view, payload, length));
  host_unmap(view, length);
}

static void frame_pacing(void) {
  CHECK(windows_frame_ms(24000, 1001) == 1001.0 / 24);
  CHECK(windows_frame_ms(60000, 1001) == 1001.0 / 60);
  CHECK(windows_frame_ms(144, 1) == 1000.0 / 144);
  CHECK(windows_frame_ms(540, 1) == 1000.0 / 540);
  CHECK(!windows_frame_ms(0, 1) && !windows_frame_ms(1, 1) && !windows_frame_ms(60, 0));
  WindowsRefresh r = {0};
  CHECK(!windows_refresh_sample(&r, 100, 100));
  CHECK(!windows_refresh_sample(&r, 200, 100));
  CHECK(windows_refresh_sample(&r, 200, 100) == -1 && r.matches == 1);
  CHECK(windows_refresh_sample(&r, 401, 100) == 1);
  CHECK(windows_refresh_sample(&r, 401, 100) == -1 && r.matches == 2);
  CHECK(!windows_refresh_sample(&r, 405, 100));
  CHECK(!windows_refresh_sample(&r, 454, 100));
  CHECK(!windows_refresh_sample(&r, 390, 100) && !r.last);
  CHECK(!windows_refresh_sample(&r, 400, 0) && !r.last);
  CHECK(windows_fine_wait(1, 0) && windows_fine_wait(50, 1));
  CHECK(!windows_fine_wait(0, 0) && windows_fine_wait(0, 1));
  CHECK(!windows_fine_wait(51, 1) && !windows_fine_wait(-1, 1));
}

int main(void) {
  frame_pacing();
  paths();
  stream_round_trip(0);
  stream_round_trip(8193);
  char dir[] = "fixture-XXXXXX";
  CHECK(host_temp_dir(dir) == 0 && chdir(dir) == 0);
  char name[] = "empty-XXXXXX";
  FILE *empty = host_temp_file(name);
  CHECK(empty && fclose(empty) == 0);
  size_t length = 1;
  const char *view = host_map_regular(name, &length);
  CHECK(view && length == 0);
  host_unmap(view, length);
  tree();
  puts("Platform host tests passed");
  return 0;
}
