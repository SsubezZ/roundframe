#include "roundframe.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/signalfd.h>
#include <time.h>
#include <unistd.h>

App g_app = {0};

/* ---------- Outputs ---------- */

static void output_geometry(void *data, struct wl_output *wl_output, int32_t x,
                            int32_t y, int32_t physical_width,
                            int32_t physical_height, int32_t subpixel,
                            const char *make, const char *model,
                            int32_t transform) {
  (void)data;
  (void)wl_output;
  (void)x;
  (void)y;
  (void)physical_width;
  (void)physical_height;
  (void)subpixel;
  (void)make;
  (void)model;
  (void)transform;
}

static void output_mode(void *data, struct wl_output *wl_output, uint32_t flags,
                        int32_t width, int32_t height, int32_t refresh) {
  (void)data;
  (void)wl_output;
  (void)flags;
  (void)width;
  (void)height;
  (void)refresh;
}

static void output_done(void *data, struct wl_output *wl_output) {
  (void)wl_output;
  Output *o = data;
  o->ready = true;
}

static void output_scale(void *data, struct wl_output *wl_output,
                         int32_t factor) {
  (void)wl_output;
  Output *o = data;
  if (factor < 1)
    factor = 1;
  if (o->scale != factor) {
    o->scale = factor;
    g_app.outputs_changed = true;
  }
}

static const struct wl_output_listener output_listener = {
    .geometry = output_geometry,
    .mode = output_mode,
    .done = output_done,
    .scale = output_scale,
};

static void free_output(Output *o) {
  if (o->wl_output)
    wl_output_destroy(o->wl_output);
  free(o);
}

static void remove_output(uint32_t global_name) {
  Output **pp = &g_app.outputs;
  while (*pp && (*pp)->global_name != global_name)
    pp = &(*pp)->next;
  if (!*pp)
    return;
  Output *o = *pp;
  *pp = o->next;
  free_output(o);
  g_app.output_count = 0;
  int idx = 0;
  for (Output *it = g_app.outputs; it; it = it->next)
    it->index = idx++;
  g_app.output_count = idx;
  g_app.outputs_changed = true;
}

/* ---------- Registry ---------- */

static uint32_t min_u32(uint32_t a, uint32_t b) { return a < b ? a : b; }

static void registry_global(void *data, struct wl_registry *registry,
                            uint32_t name, const char *interface,
                            uint32_t version) {
  (void)data;
  if (strcmp(interface, wl_compositor_interface.name) == 0) {
    uint32_t v = min_u32(version, 4);
    g_app.compositor = wl_registry_bind(registry, name,
                                        &wl_compositor_interface, v);
  } else if (strcmp(interface, wl_shm_interface.name) == 0) {
    g_app.shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
  } else if (strcmp(interface, zwlr_layer_shell_v1_interface.name) == 0) {
    g_app.layer_shell_version = min_u32(version, 4);
    g_app.layer_shell =
        wl_registry_bind(registry, name, &zwlr_layer_shell_v1_interface,
                         g_app.layer_shell_version);
  } else if (strcmp(interface, wl_output_interface.name) == 0) {
    uint32_t v = min_u32(version, 2);
    Output *o = calloc(1, sizeof(*o));
    if (!o)
      return;
    o->global_name = name;
    o->scale = 1;
    o->wl_output =
        wl_registry_bind(registry, name, &wl_output_interface, v);
    o->index = g_app.output_count++;
    wl_output_add_listener(o->wl_output, &output_listener, o);
    /* Append so list order matches monitor indices / discovery order. */
    Output **pp = &g_app.outputs;
    while (*pp)
      pp = &(*pp)->next;
    *pp = o;
    g_app.outputs_changed = true;
  }
}

static void registry_global_remove(void *data, struct wl_registry *registry,
                                   uint32_t name) {
  (void)data;
  (void)registry;
  remove_output(name);
}

static const struct wl_registry_listener registry_listener = {
    .global = registry_global,
    .global_remove = registry_global_remove,
};

/* ---------- Main loop helpers ---------- */

static bool reload_pending = false;
static int inotify_fd = -1;
static bool file_event_pending = false;
static bool theme_event_pending = false;
static int64_t reload_deadline = 0;
#define RELOAD_DEBOUNCE_MS 120

typedef struct {
  int wd;
  int kind; /* 0 = config/style/gtk-user change, 1 = dconf theme change */
} WatchEntry;

static WatchEntry watches[128];
static int n_watches = 0;

static int64_t now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void add_watch(const char *path, uint32_t mask, int kind) {
  if (inotify_fd < 0 || !path || !*path)
    return;
  int wd = inotify_add_watch(inotify_fd, path, mask);
  if (wd < 0)
    return;
  for (int i = 0; i < n_watches; i++)
    if (watches[i].wd == wd) {
      if (kind == 0)
        watches[i].kind = 0;
      return;
    }
  if (n_watches < (int)(sizeof(watches) / sizeof(watches[0])))
    watches[n_watches++] = (WatchEntry){wd, kind};
}

#define WATCH_DIR_MASK \
  (IN_CREATE | IN_MOVED_TO | IN_DELETE | IN_ATTRIB | IN_CLOSE_WRITE)
#define WATCH_FILE_MASK \
  (IN_MODIFY | IN_CLOSE_WRITE | IN_ATTRIB | IN_MOVE_SELF | IN_DELETE_SELF)

static void add_watch_rel(const char *base, const char *rel, uint32_t mask,
                          int kind) {
  char path[4128];
  snprintf(path, sizeof(path), "%s/%s", base, rel);
  add_watch(path, mask, kind);
}

static void add_watch_base(const char *base) {
  add_watch_rel(base, "dconf", WATCH_DIR_MASK, 1);
  add_watch_rel(base, "dconf/user", WATCH_FILE_MASK, 1);
  add_watch_rel(base, "gtk-3.0", WATCH_DIR_MASK, 0);
  add_watch_rel(base, "gtk-3.0/gtk.css", WATCH_FILE_MASK, 0);
  add_watch_rel(base, "gtk-3.0/settings.ini", WATCH_FILE_MASK, 0);
  add_watch_rel(base, "roundframe", WATCH_DIR_MASK, 0);
  add_watch_rel(base, "roundframe/config.ini", WATCH_FILE_MASK, 0);
}

static void setup_watches(void) {
  if (inotify_fd < 0)
    return;
  n_watches = 0;
  const char *xdg = getenv("XDG_CONFIG_HOME");
  const char *home = getenv("HOME");
  char base[4096] = "";
  if (home && *home)
    snprintf(base, sizeof(base), "%s/.config", home);
  if (xdg && *xdg)
    add_watch_base(xdg);
  if (base[0] && (!xdg || strcmp(xdg, base) != 0))
    add_watch_base(base);
  add_watch("config.ini", WATCH_FILE_MASK, 0);
}

static void do_reload(void) {
  fprintf(stderr, "roundframe: reloading config.ini...\n");
  free_configs();
  load_config();
  load_style();
  rebuild_frames();
  setup_watches();
  wl_display_flush(g_app.display);
  fprintf(stderr, "roundframe: reload complete\n");
}

static void handle_inotify_events(void) {
  char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
  bool got_any = false;
  while (true) {
    ssize_t len = read(inotify_fd, buf, sizeof(buf));
    if (len <= 0) {
      if (len < 0 && errno == EINTR)
        continue;
      break;
    }
    for (char *p = buf; p < buf + len;) {
      struct inotify_event *ev = (struct inotify_event *)p;
      got_any = true;
      if (ev->mask & IN_Q_OVERFLOW) {
        file_event_pending = true;
      } else {
        int kind = 0;
        for (int i = 0; i < n_watches; i++)
          if (watches[i].wd == ev->wd) {
            kind = watches[i].kind;
            break;
          }
        if (kind == 1)
          theme_event_pending = true;
        else
          file_event_pending = true;
      }
      p += sizeof(struct inotify_event) + ev->len;
    }
  }
  if (got_any)
    reload_deadline = now_ms() + RELOAD_DEBOUNCE_MS;
}

static bool init_wayland(void) {
  g_app.display = wl_display_connect(NULL);
  if (!g_app.display) {
    fprintf(stderr, "roundframe: failed to connect to Wayland display\n");
    return false;
  }
  g_app.registry = wl_display_get_registry(g_app.display);
  wl_registry_add_listener(g_app.registry, &registry_listener, NULL);
  wl_display_roundtrip(g_app.display);
  /* Second roundtrip receives wl_output events (scale, done, ...). */
  wl_display_roundtrip(g_app.display);
  if (!g_app.compositor || !g_app.shm || !g_app.layer_shell) {
    fprintf(stderr, "roundframe: missing Wayland interfaces "
                    "(wl_compositor, wl_shm, zwlr_layer_shell_v1)\n");
    return false;
  }
  g_app.outputs_changed = false;
  return true;
}

static void free_output_list(void) {
  Output *o = g_app.outputs;
  while (o) {
    Output *next = o->next;
    free_output(o);
    o = next;
  }
  g_app.outputs = NULL;
}

static void cleanup_wayland(void) {
  destroy_frames();
  free_output_list();
  if (g_app.layer_shell) {
    if (g_app.layer_shell_version >= 3)
      zwlr_layer_shell_v1_destroy(g_app.layer_shell);
    else
      wl_proxy_destroy((struct wl_proxy *)g_app.layer_shell);
  }
  if (g_app.shm)
    wl_shm_destroy(g_app.shm);
  if (g_app.compositor)
    wl_compositor_destroy(g_app.compositor);
  if (g_app.registry)
    wl_registry_destroy(g_app.registry);
  if (g_app.display) {
    wl_display_flush(g_app.display);
    wl_display_disconnect(g_app.display);
  }
  memset(&g_app, 0, sizeof(g_app));
}

static int instance_lock_fd = -1;

/* Hold an exclusive flock for the process lifetime; the kernel releases it on
 * exit or crash, so a stale lock file can never block a later launch. */
static bool acquire_instance_lock(void) {
  char path[4096];
  const char *runtime = getenv("XDG_RUNTIME_DIR");
  if (runtime && *runtime)
    snprintf(path, sizeof(path), "%s/roundframe.lock", runtime);
  else
    snprintf(path, sizeof(path), "/tmp/roundframe-%lu.lock",
             (unsigned long)getuid());

  int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (fd < 0) {
    fprintf(stderr, "roundframe: could not open lock file %s: %s\n", path,
            strerror(errno));
    return true;
  }
  if (flock(fd, LOCK_EX | LOCK_NB) < 0) {
    bool duplicate = (errno == EWOULDBLOCK);
    if (duplicate)
      fprintf(stderr, "roundframe: another instance is already running\n");
    else
      fprintf(stderr, "roundframe: could not lock %s: %s\n", path,
              strerror(errno));
    close(fd);
    return !duplicate;
  }
  instance_lock_fd = fd;
  return true;
}

int main(int argc, char **argv) {
  (void)argc;
  (void)argv;

  if (!acquire_instance_lock())
    return 0;

  load_config();
  load_style();

  if (!init_wayland()) {
    free_configs();
    return 1;
  }

  rebuild_frames();
  wl_display_flush(g_app.display);

  /* Reload on SIGUSR1, quit on SIGINT/SIGTERM. */
  sigset_t mask;
  sigemptyset(&mask);
  sigaddset(&mask, SIGUSR1);
  sigaddset(&mask, SIGINT);
  sigaddset(&mask, SIGTERM);
  if (sigprocmask(SIG_BLOCK, &mask, NULL) < 0) {
    perror("roundframe: sigprocmask");
    cleanup_wayland();
    free_configs();
    return 1;
  }
  int signal_fd = signalfd(-1, &mask, SFD_CLOEXEC | SFD_NONBLOCK);
  if (signal_fd < 0) {
    perror("roundframe: signalfd");
    cleanup_wayland();
    free_configs();
    return 1;
  }

  inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
  if (inotify_fd < 0) {
    fprintf(stderr, "roundframe: auto-reload disabled (inotify failed: %s)\n",
            strerror(errno));
  } else {
    setup_watches();
  }

  g_app.running = true;
  int status = 0;
  while (g_app.running) {
    while (wl_display_prepare_read(g_app.display) != 0) {
      if (wl_display_dispatch_pending(g_app.display) < 0) {
        status = 1;
        g_app.running = false;
        break;
      }
    }
    if (!g_app.running)
      break;
    if (wl_display_flush(g_app.display) < 0 && errno != EAGAIN) {
      fprintf(stderr, "roundframe: Wayland flush failed: %s\n",
              strerror(errno));
      wl_display_cancel_read(g_app.display);
      status = 1;
      break;
    }
    int timeout = -1;
    if (file_event_pending || theme_event_pending) {
      int64_t remaining = reload_deadline - now_ms();
      timeout = remaining > 0 ? (int)remaining : 0;
    }
    struct pollfd fds[3] = {
        {.fd = wl_display_get_fd(g_app.display), .events = POLLIN},
        {.fd = signal_fd, .events = POLLIN},
        {.fd = inotify_fd, .events = POLLIN},
    };
    int nfds = inotify_fd >= 0 ? 3 : 2;
    int n = poll(fds, (nfds_t)nfds, timeout);
    if (n < 0) {
      wl_display_cancel_read(g_app.display);
      if (errno == EINTR)
        continue;
      perror("roundframe: poll");
      status = 1;
      break;
    }
    if (fds[0].revents & POLLIN) {
      if (wl_display_read_events(g_app.display) < 0) {
        fprintf(stderr, "roundframe: Wayland connection lost\n");
        status = 1;
        break;
      }
    } else {
      wl_display_cancel_read(g_app.display);
    }
    if (wl_display_dispatch_pending(g_app.display) < 0) {
      fprintf(stderr, "roundframe: Wayland dispatch failed\n");
      status = 1;
      break;
    }
    if (fds[0].revents & (POLLERR | POLLHUP)) {
      status = 1;
      break;
    }
    if (fds[1].revents & POLLIN) {
      struct signalfd_siginfo si;
      while (read(signal_fd, &si, sizeof(si)) == (ssize_t)sizeof(si)) {
        if (si.ssi_signo == SIGUSR1)
          reload_pending = true;
        else if (si.ssi_signo == SIGINT || si.ssi_signo == SIGTERM)
          g_app.running = false;
      }
    }
    if (nfds == 3 && (fds[2].revents & POLLIN))
      handle_inotify_events();

    bool due = (file_event_pending || theme_event_pending) &&
               now_ms() >= reload_deadline;
    if (reload_pending || due) {
      bool should_reload = reload_pending || file_event_pending;
      if (theme_event_pending && style_theme_is_different())
        should_reload = true;
      reload_pending = false;
      file_event_pending = false;
      theme_event_pending = false;
      if (should_reload)
        do_reload();
    }
    if (g_app.outputs_changed && g_app.running) {
      g_app.outputs_changed = false;
      rebuild_frames();
      wl_display_flush(g_app.display);
    }
  }

  if (inotify_fd >= 0)
    close(inotify_fd);
  close(signal_fd);
  cleanup_wayland();
  free_configs();
  if (instance_lock_fd >= 0)
    close(instance_lock_fd);
  return status;
}
