#ifndef ROUNDFRAME_H
#define ROUNDFRAME_H

#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wayland-client.h>

typedef enum {
  QUAD_TOP_LEFT,
  QUAD_TOP_RIGHT,
  QUAD_BOTTOM_LEFT,
  QUAD_BOTTOM_RIGHT
} QuadType;

typedef enum { EDGE_TOP, EDGE_BOTTOM, EDGE_LEFT, EDGE_RIGHT } EdgeType;

typedef enum {
  LAYER_BACKGROUND,
  LAYER_BOTTOM,
  LAYER_TOP,
  LAYER_OVERLAY
} FrameLayer;

typedef struct {
  double r, g, b, a;
} Color;

typedef struct {
  char *name;
  const char *css;
  bool is_quad;
  int kind; /* EdgeType for edges, QuadType for corners */
  int size; /* thickness for edges, radius for corners */
  bool exclusive;
  int margin_top, margin_bottom, margin_left, margin_right;
  char *color;
  bool alpha_set;
  double alpha;
  bool gtk_colors_set;
  bool gtk_colors;
  int borders; /* -1 = unset */
  char *border_color;
} SurfaceConfig;

typedef struct {
  QuadType quad;
  int radius;
} QuadData;

typedef struct Output {
  struct wl_output *wl_output;
  uint32_t global_name;
  int index;
  int scale;
  bool ready;
  struct Output *next;
} Output;

typedef struct {
  struct wl_display *display;
  struct wl_registry *registry;
  struct wl_compositor *compositor;
  struct wl_shm *shm;
  struct zwlr_layer_shell_v1 *layer_shell;
  uint32_t layer_shell_version;
  Output *outputs;
  int output_count;
  bool outputs_changed;
  bool running;
} App;

/* Global configuration */
extern SurfaceConfig surface_cfgs[8];
extern bool g_unique_names;
extern bool g_multi_layers;
extern FrameLayer g_frame_layer;
extern int *enabled_monitors;
extern size_t num_enabled_monitors;

/* [style] configuration */
extern bool g_style_gtk_colors;
extern double g_style_alpha;
extern int g_style_borders; /* inner border width in px (0 = none) */
extern int g_style_radius;  /* -1 = unset */
extern char *g_style_color;
extern char *g_style_border_color;

/* Global application state */
extern App g_app;

/* Style */
extern Color surface_colors[8];
extern int surface_borders[8];
extern Color surface_border_colors[8];
Color style_color_for_class(const char *css_class);
int style_border_for_class(const char *css_class);
Color style_border_color_for_class(const char *css_class);

/* Config */
char *find_config_file(const char *filename);
void load_config(void);
void free_configs(void);

/* Style */
void load_style(void);
bool style_theme_is_different(void);

/* Frames */
void rebuild_frames(void);
void destroy_frames(void);

#endif /* ROUNDFRAME_H */
