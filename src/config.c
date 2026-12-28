#include "roundframe.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

SurfaceConfig surface_cfgs[8];
bool g_unique_names = true;
bool g_multi_layers = true;
FrameLayer g_frame_layer = LAYER_TOP;
int *enabled_monitors = NULL;
size_t num_enabled_monitors = 0;

bool g_style_gtk_colors = true;
double g_style_alpha = 0.75;
int g_style_borders = 0;
int g_style_radius = -1;
char *g_style_color = NULL;
char *g_style_border_color = NULL;

static const char *surface_sections[8] = {
    "top",        "bottom",     "left",       "right",
    "top-left",   "top-right",  "bottom-left", "bottom-right",
};

static int default_edge_size(int i) { return i == EDGE_TOP ? 0 : 4; }

static void reset_style_config(void) {
  g_style_gtk_colors = true;
  g_style_alpha = 0.75;
  g_style_borders = 0;
  g_style_radius = -1;
  free(g_style_color);
  g_style_color = NULL;
  free(g_style_border_color);
  g_style_border_color = NULL;
}

static void surface_reset(int i) {
  SurfaceConfig *c = &surface_cfgs[i];
  free(c->name);
  free(c->color);
  free(c->border_color);
  memset(c, 0, sizeof(*c));
  c->css = surface_sections[i];
  c->is_quad = i >= 4;
  c->kind = i < 4 ? i : i - 4;
  c->size = i < 4 ? default_edge_size(i) : 12;
  c->exclusive = true;
  c->borders = -1;
}

char *find_config_file(const char *filename) {
  const char *xdg = getenv("XDG_CONFIG_HOME");
  const char *home = getenv("HOME");
  char path[4096];
  for (int i = 0; i < 3; i++) {
    if (i == 0 && xdg && *xdg)
      snprintf(path, sizeof(path), "%s/roundframe/%s", xdg, filename);
    else if (i == 1 && home && *home)
      snprintf(path, sizeof(path), "%s/.config/roundframe/%s", home, filename);
    else if (i == 2)
      snprintf(path, sizeof(path), "%s", filename);
    else
      continue;
    if (access(path, R_OK) == 0)
      return strdup(path);
  }
  return NULL;
}

/* ---------- Small INI reader (subset of GKeyFile) ---------- */

typedef struct {
  char *section;
  char *key;
  char *value;
} IniEntry;

typedef struct {
  IniEntry *items;
  size_t len, cap;
} Ini;

static char *trim(char *s) {
  while (*s && isspace((unsigned char)*s))
    s++;
  char *end = s + strlen(s);
  while (end > s && isspace((unsigned char)end[-1]))
    *--end = '\0';
  return s;
}

static void ini_free(Ini *ini) {
  for (size_t i = 0; i < ini->len; i++) {
    free(ini->items[i].section);
    free(ini->items[i].key);
    free(ini->items[i].value);
  }
  free(ini->items);
  memset(ini, 0, sizeof(*ini));
}

static void ini_add(Ini *ini, const char *section, const char *key,
                    const char *value) {
  if (ini->len == ini->cap) {
    size_t cap = ini->cap ? ini->cap * 2 : 32;
    IniEntry *items = realloc(ini->items, cap * sizeof(*items));
    if (!items)
      return;
    ini->items = items;
    ini->cap = cap;
  }
  IniEntry *e = &ini->items[ini->len++];
  e->section = strdup(section);
  e->key = strdup(key);
  e->value = strdup(value);
}

static bool ini_load(Ini *ini, const char *path) {
  FILE *f = fopen(path, "r");
  if (!f)
    return false;
  char *line = NULL;
  size_t cap = 0;
  char section[128] = "";
  while (getline(&line, &cap, f) >= 0) {
    char *p = line;
    while (*p && isspace((unsigned char)*p))
      p++;
    if (*p == '\0' || *p == '#' || *p == ';')
      continue;
    if (*p == '[') {
      char *end = strchr(p, ']');
      if (end) {
        *end = '\0';
        snprintf(section, sizeof(section), "%s", trim(p + 1));
      }
      continue;
    }
    char *eq = strchr(p, '=');
    if (!eq)
      continue;
    *eq = '\0';
    char *key = trim(p);
    char *value = eq + 1;
    /* Keep a leading '#' (hex colors); strip " # ..." or " ; ..." comments. */
    bool seen_value = false;
    for (char *c = value; *c; c++) {
      if ((*c == '#' || *c == ';') && seen_value && c > value &&
          (c[-1] == ' ' || c[-1] == '\t')) {
        *c = '\0';
        break;
      }
      if (!isspace((unsigned char)*c))
        seen_value = true;
    }
    ini_add(ini, section, key, trim(value));
  }
  free(line);
  fclose(f);
  return true;
}

static const char *ini_get(const Ini *ini, const char *section,
                           const char *key) {
  for (size_t i = ini->len; i > 0; i--) {
    IniEntry *e = &ini->items[i - 1];
    if (strcmp(e->section, section) == 0 && strcmp(e->key, key) == 0)
      return e->value;
  }
  return NULL;
}

static bool parse_num(const char *s, double *out, bool integer) {
  if (!s || !*s)
    return false;
  errno = 0;
  char *end = NULL;
  double v = integer ? (double)strtol(s, &end, 10) : strtod(s, &end);
  if (errno || end == s)
    return false;
  while (*end && isspace((unsigned char)*end))
    end++;
  if (*end)
    return false;
  *out = v;
  return true;
}

static bool parse_bool(const char *s, bool *out) {
  static const struct {
    const char *s;
    bool v;
  } map[] = {{"true", true},  {"yes", true},  {"on", true},   {"1", true},
             {"false", false}, {"no", false}, {"off", false}, {"0", false}};
  if (!s)
    return false;
  for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++)
    if (strcasecmp(s, map[i].s) == 0) {
      *out = map[i].v;
      return true;
    }
  return false;
}

static int ini_get_int(const Ini *ini, const char *section, const char *key,
                       int fallback, bool *ok) {
  double v;
  bool found = parse_num(ini_get(ini, section, key), &v, true);
  if (ok)
    *ok = found;
  return found ? (int)v : fallback;
}

static bool ini_get_alpha(const Ini *ini, const char *sec, double *out) {
  double a;
  if (!parse_num(ini_get(ini, sec, "alpha"), &a, false))
    return false;
  if (a < 0 || a > 1) {
    fprintf(stderr, "roundframe: alpha for %s out of range, clamping\n", sec);
    a = a < 0 ? 0 : 1;
  }
  *out = a;
  return true;
}

static bool ini_get_bool(const Ini *ini, const char *section, const char *key,
                         bool fallback) {
  bool v;
  return parse_bool(ini_get(ini, section, key), &v) ? v : fallback;
}

static char *ini_strdup(const Ini *ini, const char *sec, const char *key) {
  const char *v = ini_get(ini, sec, key);
  return (v && *v) ? strdup(v) : NULL;
}

static void load_style_section(const Ini *ini) {
  g_style_gtk_colors = ini_get_bool(ini, "style", "gtk_colors", true);

  double alpha;
  g_style_alpha = ini_get_alpha(ini, "style", &alpha) ? alpha : 0.75;
  g_style_color = ini_strdup(ini, "style", "color");
  g_style_border_color = ini_strdup(ini, "style", "border_color");

  bool ok = false;
  int borders = ini_get_int(ini, "style", "borders", 0, &ok);
  if (ok && borders < 0) {
    fprintf(stderr, "roundframe: negative style borders, clamping to 0\n");
    borders = 0;
  }
  g_style_borders = borders;

  int radius = ini_get_int(ini, "style", "radius", -1, &ok);
  if (ok && radius < 0)
    fprintf(stderr, "roundframe: negative style radius, clamping to 0\n");
  g_style_radius = !ok ? -1 : radius < 0 ? 0 : radius;
}

static void load_surface_style(const Ini *ini, int i) {
  SurfaceConfig *c = &surface_cfgs[i];
  const char *sec = surface_sections[i];
  c->color = ini_strdup(ini, sec, "color");
  c->border_color = ini_strdup(ini, sec, "border_color");

  c->alpha_set = ini_get_alpha(ini, sec, &c->alpha);
  c->gtk_colors_set = parse_bool(ini_get(ini, sec, "gtk_colors"),
                                 &c->gtk_colors);
  if (!c->gtk_colors_set)
    c->gtk_colors = false;

  double b;
  if (parse_num(ini_get(ini, sec, "borders"), &b, true)) {
    if (b < 0) {
      fprintf(stderr, "roundframe: negative borders for %s, clamping to 0\n",
              sec);
      b = 0;
    }
    c->borders = (int)b;
  }
}

static void load_monitors(const Ini *ini) {
  const char *val = ini_get(ini, "frame", "monitors");
  free(enabled_monitors);
  enabled_monitors = NULL;
  num_enabled_monitors = 0;
  if (!val || !*val)
    return;
  size_t cap = 8, n = 0;
  int *list = malloc(cap * sizeof(int));
  char *copy = strdup(val);
  bool valid = list && copy;
  char *save = NULL;
  for (char *tok = valid ? strtok_r(copy, ",;", &save) : NULL; tok;
       tok = strtok_r(NULL, ",;", &save)) {
    tok = trim(tok);
    if (!*tok)
      continue;
    errno = 0;
    char *end = NULL;
    long v = strtol(tok, &end, 10);
    if (errno || end == tok || *end) {
      valid = false;
      break;
    }
    if (n == cap) {
      cap *= 2;
      int *tmp = realloc(list, cap * sizeof(int));
      if (!tmp) {
        valid = false;
        break;
      }
      list = tmp;
    }
    list[n++] = (int)v;
  }
  free(copy);
  if (!valid) {
    fprintf(stderr,
            "roundframe: invalid monitors list '%s', applying to all monitors\n",
            val);
    free(list);
    return;
  }
  enabled_monitors = list;
  num_enabled_monitors = n;
}

static FrameLayer parse_layer(const char *s) {
  static const char *names[4] = {"background", "bottom", "top", "overlay"};
  if (s) {
    for (int i = 0; i < 4; i++)
      if (strcasecmp(s, names[i]) == 0)
        return (FrameLayer)i;
    fprintf(stderr, "roundframe: unknown layer '%s', using top\n", s);
  }
  return LAYER_TOP;
}

static void reset_all(void) {
  for (int i = 0; i < 8; i++)
    surface_reset(i);
  g_multi_layers = true;
  free(enabled_monitors);
  enabled_monitors = NULL;
  num_enabled_monitors = 0;
  reset_style_config();
}

void free_configs(void) { reset_all(); }

static void set_unique_names(bool unique, const char *base_name) {
  for (int i = 0; i < 8; i++) {
    if (unique && g_multi_layers)
      asprintf(&surface_cfgs[i].name, "%s-%s", base_name, surface_sections[i]);
    else
      surface_cfgs[i].name = strdup(base_name);
  }
}

void load_config(void) {
  char *path = find_config_file("config.ini");
  Ini ini = {0};
  if (!path || !ini_load(&ini, path)) {
    fprintf(stderr, "roundframe: failed to load config.ini: %s\n",
            path ? path : "File not found");
    free(path);
    reset_all();
    g_unique_names = true;
    g_multi_layers = true;
    g_frame_layer = LAYER_TOP;
    set_unique_names(true, "roundframe");
    fprintf(stderr, "roundframe: loaded default configuration (no config.ini found)\n");
    return;
  }
  fprintf(stderr, "roundframe: loaded configuration from: %s\n", path);

  load_monitors(&ini);
  load_style_section(&ini);
  g_unique_names = ini_get_bool(&ini, "frame", "unique_names", false);
  g_multi_layers = ini_get_bool(&ini, "frame", "multi_layers", true);
  g_frame_layer = parse_layer(ini_get(&ini, "frame", "layer"));

  const char *base_name = ini_get(&ini, "frame", "name");
  if (!base_name || !*base_name)
    base_name = "roundframe";

  for (int i = 0; i < 8; i++) {
    SurfaceConfig *cfg = &surface_cfgs[i];
    const char *sec = surface_sections[i];
    surface_reset(i);
    cfg->exclusive = ini_get_bool(&ini, sec, "exclusive", true);
    cfg->margin_top = ini_get_int(&ini, sec, "margin_top", 0, NULL);
    cfg->margin_bottom = ini_get_int(&ini, sec, "margin_bottom", 0, NULL);
    cfg->margin_left = ini_get_int(&ini, sec, "margin_left", 0, NULL);
    cfg->margin_right = ini_get_int(&ini, sec, "margin_right", 0, NULL);

    const char *size_key = cfg->is_quad ? "radius" : "thickness";
    int def_size = cfg->is_quad ? (g_style_radius >= 0 ? g_style_radius : 12)
                                : default_edge_size(i);
    bool ok = false;
    cfg->size = ini_get_int(&ini, sec, size_key, def_size, &ok);
    if (!cfg->is_quad && !ok)
      fprintf(stderr,
              "roundframe: missing/invalid thickness for %s, using default %d\n",
              sec, def_size);
    if (cfg->size < 0) {
      fprintf(stderr, "roundframe: negative %s for %s, clamping to 0\n",
              size_key, sec);
      cfg->size = 0;
    }
    load_surface_style(&ini, i);
  }

  set_unique_names(g_unique_names, base_name);
  ini_free(&ini);
  free(path);
}
