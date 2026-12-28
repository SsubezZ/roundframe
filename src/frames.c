#include "roundframe.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

typedef struct ShmBuffer {
  struct wl_buffer *wl_buffer;
  void *data;
  size_t size;
  int pixel_w, pixel_h;
  bool busy;
  bool pending_destroy;
} ShmBuffer;

typedef struct {
  FrameLayer layer;
  bool is_quad;
  bool combined;
  EdgeType edge;
  QuadData quad;
  uint32_t anchor;
  uint32_t width, height;
  int exclusive;
  int margin_top, margin_right, margin_bottom, margin_left;
} SurfaceGeometry;

typedef struct {
  Color color;
  int border;
  Color border_color;
} SurfaceStyle;

typedef struct {
  uint32_t output_id;
  int class_idx;
  const char *namespace;
  SurfaceGeometry geom;
  SurfaceStyle style;
} SurfaceSpec;

typedef struct FrameSurface {
  struct wl_surface *wl_surface;
  struct zwlr_layer_surface_v1 *layer_surface;
  ShmBuffer *buffer;
  uint32_t output_id;
  int class_idx;
  char *namespace;
  SurfaceGeometry geom;
  SurfaceStyle style;
  int scale;
  bool seen;
  struct FrameSurface *next;
} FrameSurface;

static FrameSurface *surfaces = NULL;

/* ---------- SHM buffers ---------- */

static void free_shm_buffer(ShmBuffer *b) {
  wl_buffer_destroy(b->wl_buffer);
  munmap(b->data, b->size);
  free(b);
}

static void buffer_release(void *data, struct wl_buffer *wl_buffer) {
  (void)wl_buffer;
  ShmBuffer *b = data;
  b->busy = false;
  if (b->pending_destroy)
    free_shm_buffer(b);
}

static const struct wl_buffer_listener buffer_listener = {
    .release = buffer_release,
};

static void shm_buffer_destroy(ShmBuffer *b) {
  if (!b)
    return;
  if (b->busy) {
    b->pending_destroy = true;
    return;
  }
  free_shm_buffer(b);
}

static int create_memfd(size_t size) {
  int fd = memfd_create("roundframe", MFD_CLOEXEC);
  if (fd < 0)
    return -1;
  if (ftruncate(fd, (off_t)size) < 0) {
    close(fd);
    return -1;
  }
  return fd;
}

static uint8_t to_u8(double v) {
  if (v <= 0.0)
    return 0;
  if (v >= 1.0)
    return 255;
  return (uint8_t)(v * 255.0 + 0.5);
}

typedef struct {
  uint8_t b, g, r, a;
} Premul;

static Premul premul(Color c) {
  double a = c.a < 0 ? 0 : (c.a > 1 ? 1 : c.a);
  return (Premul){to_u8(c.b * a), to_u8(c.g * a), to_u8(c.r * a), to_u8(a)};
}

static uint32_t premul_u32(Premul p) {
  return ((uint32_t)p.a << 24) | ((uint32_t)p.r << 16) |
         ((uint32_t)p.g << 8) | p.b;
}

static int positive(int v) { return v > 0 ? v : 0; }
static int max_int(int a, int b) { return a > b ? a : b; }

static void fill_rect(uint8_t *base, int stride, int cw, int ch, int rx, int ry,
                      int rw, int rh, uint32_t pattern) {
  int x0 = rx < 0 ? 0 : rx;
  int y0 = ry < 0 ? 0 : ry;
  int x1 = rx + rw > cw ? cw : rx + rw;
  int y1 = ry + rh > ch ? ch : ry + rh;
  for (int y = y0; y < y1; y++) {
    uint32_t *row = (uint32_t *)(base + (size_t)y * stride);
    for (int x = x0; x < x1; x++)
      row[x] = pattern;
  }
}

static void draw_edge(uint8_t *base, int stride, int cw, int ch, int rx, int ry,
                      int rw, int rh, EdgeType edge, int bw, Premul fg,
                      Premul bg) {
  fill_rect(base, stride, cw, ch, rx, ry, rw, rh, premul_u32(fg));
  if (bw <= 0)
    return;
  uint32_t bpattern = premul_u32(bg);
  if (edge == EDGE_TOP) {
    int t = bw < rh ? bw : rh;
    fill_rect(base, stride, cw, ch, rx, ry + rh - t, rw, t, bpattern);
  } else if (edge == EDGE_BOTTOM) {
    int t = bw < rh ? bw : rh;
    fill_rect(base, stride, cw, ch, rx, ry, rw, t, bpattern);
  } else if (edge == EDGE_LEFT) {
    int t = bw < rw ? bw : rw;
    fill_rect(base, stride, cw, ch, rx + rw - t, ry, t, rh, bpattern);
  } else {
    int t = bw < rw ? bw : rw;
    fill_rect(base, stride, cw, ch, rx, ry, t, rh, bpattern);
  }
}

static void draw_quad(uint8_t *base, int stride, int cw, int ch, int rx, int ry,
                      int rw, int rh, QuadType quad, double r, int border,
                      Premul fg, Premul bg) {
  fill_rect(base, stride, cw, ch, rx, ry, rw, rh, premul_u32(fg));
  if (r <= 0)
    return;
  bool left = quad == QUAD_TOP_LEFT || quad == QUAD_BOTTOM_LEFT;
  bool top = quad == QUAD_TOP_LEFT || quad == QUAD_TOP_RIGHT;
  double r2 = r * r;
  bool has_border = border > 0;
  double ro = r + border;
  double ro2 = ro * ro;
  double cx = left ? (double)(rx + rw) : (double)rx;
  double cy = top ? (double)(ry + rh) : (double)ry;

  int x0 = (int)(cx - ro) - 2;
  int y0 = (int)(cy - ro) - 2;
  int x1 = (int)(cx + ro) + 2;
  int y1 = (int)(cy + ro) + 2;
  int bx0 = rx < 0 ? 0 : rx;
  int by0 = ry < 0 ? 0 : ry;
  int bx1 = rx + rw - 1;
  int by1 = ry + rh - 1;
  if (bx1 > cw - 1)
    bx1 = cw - 1;
  if (by1 > ch - 1)
    by1 = ch - 1;
  if (x0 < bx0)
    x0 = bx0;
  if (y0 < by0)
    y0 = by0;
  if (x1 > bx1)
    x1 = bx1;
  if (y1 > by1)
    y1 = by1;
  double r_inner2 = r > 1.0 ? (r - 1.0) * (r - 1.0) : 0.0;

  for (int y = y0; y <= y1; y++) {
    uint8_t *row = base + (size_t)y * stride;
    for (int x = x0; x <= x1; x++) {
      double dx = (x + 0.5) - cx;
      double dy = (y + 0.5) - cy;
      double d2 = dx * dx + dy * dy;
      if (d2 >= (ro + 1.0) * (ro + 1.0))
        continue;
      if (d2 <= r_inner2) {
        uint8_t *p = row + (size_t)x * 4;
        p[0] = p[1] = p[2] = p[3] = 0;
        continue;
      }
      int n_in = 0, n_outer = 0;
      for (int sy = 0; sy < 4; sy++) {
        double py = y + (sy + 0.5) / 4.0;
        for (int sx = 0; sx < 4; sx++) {
          double px = x + (sx + 0.5) / 4.0;
          double ex = px - cx;
          double ey = py - cy;
          double e2 = ex * ex + ey * ey;
          if (e2 < r2)
            n_in++;
          if (e2 < ro2)
            n_outer++;
        }
      }
      int n_border = has_border ? n_outer - n_in : 0;
      int n_base = 16 - n_outer;
      if (n_base == 16)
        continue;
      uint8_t *p = row + (size_t)x * 4;
      p[0] = (uint8_t)((fg.b * n_base + bg.b * n_border + 8) / 16);
      p[1] = (uint8_t)((fg.g * n_base + bg.g * n_border + 8) / 16);
      p[2] = (uint8_t)((fg.r * n_base + bg.r * n_border + 8) / 16);
      p[3] = (uint8_t)((fg.a * n_base + bg.a * n_border + 8) / 16);
    }
  }
}

static void draw_combined(ShmBuffer *b, const FrameSurface *fs) {
  int pw = b->pixel_w, ph = b->pixel_h;
  int stride = pw * 4;
  int scale = fs->scale > 0 ? fs->scale : 1;
  int W = pw / scale, H = ph / scale;

  for (int i = 0; i < 4; i++) {
    const SurfaceConfig *cfg = &surface_cfgs[i];
    if (cfg->size <= 0)
      continue;
    bool horizontal = i == EDGE_TOP || i == EDGE_BOTTOM;
    int mt = cfg->margin_top, mb = cfg->margin_bottom;
    int ml = cfg->margin_left, mr = cfg->margin_right;
    int c0 = horizontal ? (i == EDGE_TOP ? 0 : 2) : (i == EDGE_LEFT ? 0 : 1);
    int c1 = c0 + (horizontal ? 1 : 2);
    int *m0 = horizontal ? &ml : &mt;
    int *m1 = horizontal ? &mr : &mb;
    *m0 += positive(surface_cfgs[4 + c0].size);
    *m1 += positive(surface_cfgs[4 + c1].size);
    int x, y, w, h;
    if (horizontal) {
      x = ml;
      y = i == EDGE_TOP ? mt : H - mb - cfg->size;
      w = W - ml - mr;
      h = cfg->size;
    } else {
      x = i == EDGE_LEFT ? ml : W - mr - cfg->size;
      y = mt;
      w = cfg->size;
      h = H - mt - mb;
    }
    draw_edge(b->data, stride, pw, ph, x * scale, y * scale, w * scale,
              h * scale, (EdgeType)i, surface_borders[i] * scale,
              premul(surface_colors[i]), premul(surface_border_colors[i]));
  }
  for (int i = 4; i < 8; i++) {
    const SurfaceConfig *cfg = &surface_cfgs[i];
    int radius = cfg->size;
    if (radius <= 0)
      continue;
    QuadType q = (QuadType)(i - 4);
    bool left = q == QUAD_TOP_LEFT || q == QUAD_BOTTOM_LEFT;
    bool top = q == QUAD_TOP_LEFT || q == QUAD_TOP_RIGHT;
    int ht = positive(surface_cfgs[left ? EDGE_LEFT : EDGE_RIGHT].size);
    int vt = positive(surface_cfgs[top ? EDGE_TOP : EDGE_BOTTOM].size);
    int w = radius + ht, h = radius + vt;
    int x = left ? cfg->margin_left : W - cfg->margin_right - w;
    int y = top ? cfg->margin_top : H - cfg->margin_bottom - h;
    draw_quad(b->data, stride, pw, ph, x * scale, y * scale, w * scale,
              h * scale, q, radius * (double)scale,
              surface_borders[i] * scale, premul(surface_colors[i]),
              premul(surface_border_colors[i]));
  }
}

/* Little-endian ARGB8888 bytes in memory: B, G, R, A (premultiplied). */
static void draw_buffer(ShmBuffer *b, const FrameSurface *fs) {
  int pw = b->pixel_w, ph = b->pixel_h, stride = pw * 4;
  if (fs->geom.combined) {
    memset(b->data, 0, (size_t)stride * ph);
    draw_combined(b, fs);
    return;
  }
  int scale = fs->scale > 0 ? fs->scale : 1;
  Premul fg = premul(fs->style.color);
  Premul bg = premul(fs->style.border_color);
  int border = fs->style.border > 0 ? fs->style.border * scale : 0;
  if (!fs->geom.is_quad)
    draw_edge(b->data, stride, pw, ph, 0, 0, pw, ph, fs->geom.edge, border,
              fg, bg);
  else
    draw_quad(b->data, stride, pw, ph, 0, 0, pw, ph, fs->geom.quad.quad,
              fs->geom.quad.radius * (double)scale, border, fg, bg);
}

static ShmBuffer *create_buffer(const FrameSurface *fs, int pw, int ph) {
  if (pw <= 0 || ph <= 0)
    return NULL;
  int stride = pw * 4;
  size_t size = (size_t)stride * (size_t)ph;
  int fd = create_memfd(size);
  if (fd < 0) {
    fprintf(stderr, "roundframe: failed to create shm file: %s\n",
            strerror(errno));
    return NULL;
  }
  void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (data == MAP_FAILED) {
    fprintf(stderr, "roundframe: mmap failed: %s\n", strerror(errno));
    close(fd);
    return NULL;
  }
  struct wl_shm_pool *pool =
      wl_shm_create_pool(g_app.shm, fd, (int32_t)size);
  struct wl_buffer *wl_buffer = wl_shm_pool_create_buffer(
      pool, 0, pw, ph, stride, WL_SHM_FORMAT_ARGB8888);
  wl_shm_pool_destroy(pool);
  close(fd);
  if (!wl_buffer) {
    munmap(data, size);
    return NULL;
  }
  ShmBuffer *b = calloc(1, sizeof(*b));
  if (!b) {
    wl_buffer_destroy(wl_buffer);
    munmap(data, size);
    return NULL;
  }
  b->wl_buffer = wl_buffer;
  b->data = data;
  b->size = size;
  b->pixel_w = pw;
  b->pixel_h = ph;
  wl_buffer_add_listener(wl_buffer, &buffer_listener, b);
  draw_buffer(b, fs);
  return b;
}

static void attach_buffer(FrameSurface *fs, ShmBuffer *nb) {
  if (!nb)
    return;
  if (fs->buffer)
    shm_buffer_destroy(fs->buffer);
  fs->buffer = nb;
  nb->busy = true;
  wl_surface_set_buffer_scale(fs->wl_surface, fs->scale);
  wl_surface_attach(fs->wl_surface, nb->wl_buffer, 0, 0);
  wl_surface_damage(fs->wl_surface, 0, 0, 2147483647, 2147483647);
  wl_surface_commit(fs->wl_surface);
}

/* ---------- Layer surfaces ---------- */

static void destroy_frame_surface(FrameSurface *fs) {
  if (fs->layer_surface) {
    if (g_app.layer_shell_version >= 3)
      zwlr_layer_surface_v1_destroy(fs->layer_surface);
    else
      wl_proxy_destroy((struct wl_proxy *)fs->layer_surface);
  }
  if (fs->wl_surface)
    wl_surface_destroy(fs->wl_surface);
  shm_buffer_destroy(fs->buffer);
  free(fs->namespace);
  free(fs);
}

static void unlink_frame_surface(FrameSurface *fs) {
  FrameSurface **pp = &surfaces;
  while (*pp && *pp != fs)
    pp = &(*pp)->next;
  if (*pp)
    *pp = fs->next;
  destroy_frame_surface(fs);
}

static void layer_configure(void *data, struct zwlr_layer_surface_v1 *ls,
                            uint32_t serial, uint32_t width, uint32_t height) {
  FrameSurface *fs = data;
  zwlr_layer_surface_v1_ack_configure(ls, serial);
  if (width == 0 || height == 0)
    return;
  int scale = fs->scale > 0 ? fs->scale : 1;
  int pw = (int)width * scale;
  int ph = (int)height * scale;
  ShmBuffer *nb = create_buffer(fs, pw, ph);
  if (nb)
    attach_buffer(fs, nb);
}

static void layer_closed(void *data, struct zwlr_layer_surface_v1 *ls) {
  (void)ls;
  FrameSurface *fs = data;
  unlink_frame_surface(fs);
}

static const struct zwlr_layer_surface_v1_listener layer_listener = {
    .configure = layer_configure,
    .closed = layer_closed,
};

static void set_layer_geometry(FrameSurface *fs) {
  wl_surface_set_buffer_scale(fs->wl_surface, fs->scale);
  zwlr_layer_surface_v1_set_anchor(fs->layer_surface, fs->geom.anchor);
  zwlr_layer_surface_v1_set_size(fs->layer_surface, fs->geom.width,
                                 fs->geom.height);
  zwlr_layer_surface_v1_set_exclusive_zone(fs->layer_surface,
                                           fs->geom.exclusive);
  zwlr_layer_surface_v1_set_margin(
      fs->layer_surface, fs->geom.margin_top, fs->geom.margin_right,
      fs->geom.margin_bottom, fs->geom.margin_left);
}

static FrameSurface *create_frame_surface(Output *output,
                                          const SurfaceSpec *spec) {
  FrameSurface *fs = calloc(1, sizeof(*fs));
  if (!fs)
    return NULL;
  fs->output_id = spec->output_id;
  fs->class_idx = spec->class_idx;
  fs->namespace = strdup(spec->namespace ? spec->namespace : "roundframe");
  if (!fs->namespace) {
    free(fs);
    return NULL;
  }
  fs->geom = spec->geom;
  fs->style = spec->style;
  fs->scale = output->scale > 0 ? output->scale : 1;
  fs->seen = true;

  fs->wl_surface = wl_compositor_create_surface(g_app.compositor);
  if (!fs->wl_surface) {
    free(fs->namespace);
    free(fs);
    return NULL;
  }
  if (fs->geom.combined) {
    struct wl_region *region = wl_compositor_create_region(g_app.compositor);
    if (region) {
      wl_surface_set_input_region(fs->wl_surface, region);
      wl_region_destroy(region);
    }
  }
  fs->layer_surface = zwlr_layer_shell_v1_get_layer_surface(
      g_app.layer_shell, fs->wl_surface, output->wl_output,
      (uint32_t)fs->geom.layer, fs->namespace);
  if (!fs->layer_surface) {
    wl_surface_destroy(fs->wl_surface);
    free(fs->namespace);
    free(fs);
    return NULL;
  }
  zwlr_layer_surface_v1_add_listener(fs->layer_surface, &layer_listener, fs);
  set_layer_geometry(fs);
  wl_surface_commit(fs->wl_surface);
  fs->next = surfaces;
  surfaces = fs;
  return fs;
}

/* Update an existing layer surface in place so its mapping order (and thus
 * its stacking relative to other same-layer surfaces) is preserved. Returns
 * false when the surface must be recreated (layer or namespace changed). */
static bool update_frame_surface(Output *output, FrameSurface *fs,
                                 const SurfaceSpec *spec) {
  if (fs->geom.layer != spec->geom.layer ||
      strcmp(fs->namespace ? fs->namespace : "",
             spec->namespace ? spec->namespace : "roundframe") != 0 ||
      fs->geom.is_quad != spec->geom.is_quad)
    return false;

  int new_scale = output->scale > 0 ? output->scale : 1;
  bool size_changed = fs->geom.width != spec->geom.width ||
                      fs->geom.height != spec->geom.height ||
                      fs->scale != new_scale;
  bool geom_changed =
      memcmp(&fs->geom, &spec->geom, sizeof(SurfaceGeometry)) != 0 ||
      fs->scale != new_scale;

  fs->geom = spec->geom;
  fs->style = spec->style;

  if (geom_changed) {
    fs->scale = new_scale;
    set_layer_geometry(fs);
    wl_surface_commit(fs->wl_surface);
  }

  /* Redraw immediately when the buffer size does not need to change; on a
   * size change the compositor's configure event will allocate a new buffer. */
  if (!size_changed && fs->buffer) {
    ShmBuffer *nb =
        create_buffer(fs, fs->buffer->pixel_w, fs->buffer->pixel_h);
    if (nb)
      attach_buffer(fs, nb);
  }
  return true;
}

/* ---------- Frame layout (same geometry as the GTK version) ---------- */

static bool compute_surface_spec(const Output *output, int idx,
                                 const SurfaceConfig *cfg, SurfaceSpec *s) {
  if (cfg->size <= 0)
    return false;
  memset(s, 0, sizeof(*s));
  s->output_id = output->global_name;
  s->class_idx = idx;
  s->namespace = cfg->name;
  SurfaceGeometry *g = &s->geom;
  g->layer = g_frame_layer;
  g->is_quad = cfg->is_quad;
  g->margin_top = cfg->margin_top;
  g->margin_bottom = cfg->margin_bottom;
  g->margin_left = cfg->margin_left;
  g->margin_right = cfg->margin_right;
  s->style.color = style_color_for_class(cfg->css);
  s->style.border = style_border_for_class(cfg->css);
  s->style.border_color = style_border_color_for_class(cfg->css);

  if (!cfg->is_quad) {
    EdgeType e = (EdgeType)cfg->kind;
    bool horizontal = e == EDGE_TOP || e == EDGE_BOTTOM;
    uint32_t primary = e == EDGE_TOP       ? ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP
                       : e == EDGE_BOTTOM  ? ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM
                       : e == EDGE_LEFT    ? ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT
                                           : ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
    g->edge = e;
    g->anchor = primary |
                (horizontal
                     ? ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                           ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT
                     : ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                           ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM);
    if (horizontal)
      g->height = (uint32_t)cfg->size;
    else
      g->width = (uint32_t)cfg->size;

    if (cfg->exclusive) {
      int m = e == EDGE_TOP       ? cfg->margin_top
              : e == EDGE_BOTTOM  ? cfg->margin_bottom
              : e == EDGE_LEFT    ? cfg->margin_left
                                  : cfg->margin_right;
      g->exclusive = cfg->size + m;
    }

    int c0 = horizontal ? (e == EDGE_TOP ? 0 : 2) : (e == EDGE_LEFT ? 0 : 1);
    int c1 = c0 + (horizontal ? 1 : 2);
    int *m0 = horizontal ? &g->margin_left : &g->margin_top;
    int *m1 = horizontal ? &g->margin_right : &g->margin_bottom;
    *m0 += positive(surface_cfgs[4 + c0].size);
    *m1 += positive(surface_cfgs[4 + c1].size);
    return true;
  }

  QuadType q = (QuadType)cfg->kind;
  bool left = q == QUAD_TOP_LEFT || q == QUAD_BOTTOM_LEFT;
  bool top = q == QUAD_TOP_LEFT || q == QUAD_TOP_RIGHT;
  int ht = positive(surface_cfgs[left ? EDGE_LEFT : EDGE_RIGHT].size);
  int vt = positive(surface_cfgs[top ? EDGE_TOP : EDGE_BOTTOM].size);
  int size_h = cfg->size + ht;
  int size_v = cfg->size + vt;

  g->edge = EDGE_TOP;
  uint32_t v_anchor = top ? ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP
                          : ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM;
  uint32_t h_anchor = left ? ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT
                           : ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
  g->anchor = v_anchor | h_anchor;
  g->width = (uint32_t)size_h;
  g->height = (uint32_t)size_v;
  g->quad = (QuadData){.quad = q, .radius = cfg->size};

  if (cfg->exclusive) {
    int ex_h = size_h + (left ? cfg->margin_left : cfg->margin_right);
    int ex_v = size_v + (top ? cfg->margin_top : cfg->margin_bottom);
    g->exclusive = max_int(ex_h, ex_v);
  }

  const SurfaceConfig *eh =
      &surface_cfgs[left ? EDGE_LEFT : EDGE_RIGHT];
  const SurfaceConfig *ev =
      &surface_cfgs[top ? EDGE_TOP : EDGE_BOTTOM];
  if (ev->exclusive && ev->size > 0)
    *(top ? &g->margin_top : &g->margin_bottom) -= ev->size;
  if (eh->exclusive && eh->size > 0)
    *(left ? &g->margin_left : &g->margin_right) -= eh->size;
  return true;
}

static bool compute_combined_spec(const Output *output, SurfaceSpec *s) {
  memset(s, 0, sizeof(*s));
  s->output_id = output->global_name;
  s->class_idx = 8;
  s->namespace = surface_cfgs[0].name;
  s->geom.layer = g_frame_layer;
  s->geom.combined = true;
  s->geom.anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                   ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                   ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                   ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
  s->geom.exclusive = -1;
  return true;
}

static FrameSurface *find_surface(uint32_t output_id, int class_idx) {
  for (FrameSurface *fs = surfaces; fs; fs = fs->next) {
    if (!fs->seen && fs->output_id == output_id &&
        fs->class_idx == class_idx)
      return fs;
  }
  return NULL;
}

static void apply_spec(Output *output, const SurfaceSpec *spec) {
  FrameSurface *fs = find_surface(spec->output_id, spec->class_idx);
  if (fs) {
    fs->seen = true;
    if (update_frame_surface(output, fs, spec))
      return;
    unlink_frame_surface(fs);
  }
  create_frame_surface(output, spec);
}

void destroy_frames(void) {
  FrameSurface *fs = surfaces;
  while (fs) {
    FrameSurface *next = fs->next;
    destroy_frame_surface(fs);
    fs = next;
  }
  surfaces = NULL;
}

void rebuild_frames(void) {
  for (FrameSurface *fs = surfaces; fs; fs = fs->next)
    fs->seen = false;

  for (Output *o = g_app.outputs; o; o = o->next) {
    if (num_enabled_monitors > 0) {
      bool enabled = false;
      for (size_t i = 0; i < num_enabled_monitors; i++) {
        if (enabled_monitors[i] == o->index) {
          enabled = true;
          break;
        }
      }
      if (!enabled)
        continue;
    }
    SurfaceSpec spec;
    if (!g_multi_layers) {
      compute_combined_spec(o, &spec);
      apply_spec(o, &spec);
    } else {
      for (int i = 0; i < 8; i++)
        if (compute_surface_spec(o, i, &surface_cfgs[i], &spec))
          apply_spec(o, &spec);
    }
  }

  FrameSurface *fs = surfaces;
  while (fs) {
    FrameSurface *next = fs->next;
    if (!fs->seen)
      unlink_frame_surface(fs);
    fs = next;
  }
}
