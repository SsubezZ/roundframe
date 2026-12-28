#include "roundframe.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

Color surface_colors[8];
int surface_borders[8];
Color surface_border_colors[8];

typedef struct {
  char *name;
  char *value;
} Def;

typedef struct {
  Def *items;
  size_t len, cap;
} Defs;

typedef struct {
  Defs defs;
  bool dark;
} StyleCtx;

static char *read_file(const char *path) {
  FILE *f = fopen(path, "rb");
  if (!f)
    return NULL;
  fseek(f, 0, SEEK_END);
  long len = ftell(f);
  rewind(f);
  char *buf = len >= 0 ? malloc((size_t)len + 1) : NULL;
  if (buf) {
    size_t n = fread(buf, 1, (size_t)len, f);
    buf[n] = '\0';
  }
  fclose(f);
  return buf;
}

static char *trim(char *s) {
  while (*s && isspace((unsigned char)*s))
    s++;
  char *end = s + strlen(s);
  while (end > s && isspace((unsigned char)end[-1]))
    *--end = '\0';
  return s;
}

static char *strip_comments(const char *src) {
  char *out = malloc(strlen(src) + 1), *o = out;
  if (!o)
    return NULL;
  while (*src) {
    if (src[0] == '/' && src[1] == '*') {
      const char *end = strstr(src + 2, "*/");
      src = end ? end + 2 : src + strlen(src);
      *o++ = ' ';
    } else {
      *o++ = *src++;
    }
  }
  *o = '\0';
  return out;
}

static void defs_add(Defs *defs, const char *name, const char *value) {
  if (defs->len == defs->cap) {
    size_t cap = defs->cap ? defs->cap * 2 : 16;
    Def *items = realloc(defs->items, cap * sizeof(*items));
    if (!items)
      return;
    defs->items = items;
    defs->cap = cap;
  }
  Def *d = &defs->items[defs->len++];
  d->name = strdup(name);
  d->value = strdup(value);
}

static void defs_free(Defs *defs) {
  for (size_t i = 0; i < defs->len; i++) {
    free(defs->items[i].name);
    free(defs->items[i].value);
  }
  free(defs->items);
  memset(defs, 0, sizeof(*defs));
}

static void collect_defines(const char *text, Defs *defs) {
  const char *p = text;
  while ((p = strstr(p, "@define-color")) != NULL) {
    p += strlen("@define-color");
    while (*p && isspace((unsigned char)*p))
      p++;
    const char *name_start = p;
    while (*p && !isspace((unsigned char)*p) && *p != ';' && *p != '{')
      p++;
    size_t name_len = (size_t)(p - name_start);
    if (name_len == 0 || name_len > 127)
      continue;
    while (*p && isspace((unsigned char)*p))
      p++;
    const char *val_start = p;
    const char *semi = strchr(p, ';');
    if (!semi)
      break;
    char *name = strndup(name_start, name_len);
    char *value = strndup(val_start, (size_t)(semi - val_start));
    if (name && value) {
      char *tv = trim(value);
      defs_add(defs, name, tv);
    }
    free(name);
    free(value);
    p = semi + 1;
  }
}

/* ---------- Color parsing ---------- */

static bool parse_color(const StyleCtx *ctx, const char *expr, Color *out,
                        int depth);

static bool named_color(const char *s, Color *out) {
  struct {
    const char *name;
    double r, g, b, a;
  } table[] = {
      {"transparent", 0, 0, 0, 0},
      {"black", 0, 0, 0, 1},
      {"white", 1, 1, 1, 1},
      {"red", 1, 0, 0, 1},
      {"green", 0, 128.0 / 255.0, 0, 1},
      {"lime", 0, 1, 0, 1},
      {"blue", 0, 0, 1, 1},
      {"yellow", 1, 1, 0, 1},
      {"cyan", 0, 1, 1, 1},
      {"magenta", 1, 0, 1, 1},
      {"gray", 128.0 / 255.0, 128.0 / 255.0, 128.0 / 255.0, 1},
      {"grey", 128.0 / 255.0, 128.0 / 255.0, 128.0 / 255.0, 1},
      {"orange", 1, 165.0 / 255.0, 0, 1},
  };
  for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
    if (strcasecmp(s, table[i].name) == 0) {
      out->r = table[i].r;
      out->g = table[i].g;
      out->b = table[i].b;
      out->a = table[i].a;
      return true;
    }
  }
  return false;
}

static bool lookup_named(const StyleCtx *ctx, const char *name, Color *out,
                         int depth) {
  if (depth > 16)
    return false;
  for (size_t i = ctx->defs.len; i > 0; i--) {
    if (strcasecmp(ctx->defs.items[i - 1].name, name) == 0)
      return parse_color(ctx, ctx->defs.items[i - 1].value, out, depth + 1);
  }
  static const struct {
    const char *name;
    double light[3], dark[3];
  } theme[] = {
      {"theme_bg_color", {246 / 255.0, 245 / 255.0, 244 / 255.0},
       {36 / 255.0, 36 / 255.0, 36 / 255.0}},
      {"theme_fg_color", {46 / 255.0, 52 / 255.0, 54 / 255.0}, {1, 1, 1}},
      {"theme_base_color", {1, 1, 1}, {30 / 255.0, 30 / 255.0, 30 / 255.0}},
      {"theme_selected_bg_color",
       {53 / 255.0, 132 / 255.0, 228 / 255.0},
       {53 / 255.0, 132 / 255.0, 228 / 255.0}},
  };
  for (size_t i = 0; i < sizeof(theme) / sizeof(theme[0]); i++) {
    if (strcasecmp(name, theme[i].name) == 0) {
      const double *v = ctx->dark ? theme[i].dark : theme[i].light;
      out->r = v[0];
      out->g = v[1];
      out->b = v[2];
      out->a = 1;
      return true;
    }
  }
  return false;
}

static bool strip_function(const char *s, const char *name, char *out,
                           size_t out_sz) {
  size_t n = strlen(name);
  if (strncasecmp(s, name, n) != 0 || s[n] != '(')
    return false;
  const char *p = s + n + 1;
  int depth = 1;
  const char *end = NULL;
  for (; *p; p++) {
    if (*p == '(')
      depth++;
    else if (*p == ')') {
      depth--;
      if (depth == 0) {
        end = p;
        break;
      }
    }
  }
  if (!end)
    return false;
  const char *after = end + 1;
  while (*after && isspace((unsigned char)*after))
    after++;
  if (*after)
    return false;
  size_t len = (size_t)(end - (s + n + 1));
  if (len >= out_sz)
    return false;
  memcpy(out, s + n + 1, len);
  out[len] = '\0';
  return true;
}

static int split_args(char *s, char **args, int max_args) {
  int n = 0;
  int depth = 0;
  char *start = s;
  for (char *p = s;; p++) {
    if (*p == '(')
      depth++;
    else if (*p == ')')
      depth--;
    if (*p == '\0' || (*p == ',' && depth == 0)) {
      char saved = *p;
      *p = '\0';
      if (n < max_args)
        args[n++] = trim(start);
      if (saved == '\0')
        break;
      start = p + 1;
    }
  }
  return n;
}

static bool parse_component(const char *s, double *out, bool rgb) {
  char *end = NULL;
  double v = strtod(s, &end);
  if (end == s)
    return false;
  bool percent = *end == '%';
  if (percent)
    end++;
  while (*end && isspace((unsigned char)*end))
    end++;
  if (*end)
    return false;
  *out = percent ? v / 100.0 : (rgb ? v / 255.0 : v);
  if (*out < 0)
    *out = 0;
  if (*out > 1)
    *out = 1;
  return true;
}

static int hex_val(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  return -1;
}

static bool parse_hex(const char *s, Color *out) {
  size_t len = strlen(s);
  if (len != 3 && len != 4 && len != 6 && len != 8)
    return false;
  int d[8];
  for (size_t i = 0; i < len; i++) {
    d[i] = hex_val(s[i]);
    if (d[i] < 0)
      return false;
  }
  double v[4] = {0, 0, 0, 1};
  if (len <= 4) {
    for (size_t i = 0; i < len; i++)
      v[i] = (d[i] * 17) / 255.0;
  } else {
    for (size_t i = 0; i < len / 2; i++)
      v[i] = (d[i * 2] * 16 + d[i * 2 + 1]) / 255.0;
  }
  *out = (Color){v[0], v[1], v[2], v[3]};
  return true;
}

static bool parse_color(const StyleCtx *ctx, const char *expr, Color *out,
                        int depth) {
  if (depth > 16)
    return false;
  char buf[1024];
  if (strlen(expr) >= sizeof(buf))
    return false;
  strcpy(buf, expr);
  char *b = trim(buf);
  if (!*b)
    return false;

  if (b[0] == '@')
    return lookup_named(ctx, b + 1, out, depth + 1);

  char inner[1024];
  if (strip_function(b, "alpha", inner, sizeof(inner))) {
    char *args[4];
    int n = split_args(inner, args, 4);
    if (n < 2)
      return false;
    Color c;
    double a;
    if (!parse_color(ctx, args[0], &c, depth + 1))
      return false;
    if (!parse_component(args[1], &a, false))
      return false;
    c.a *= a;
    *out = c;
    return true;
  }
  if (strip_function(b, "rgba", inner, sizeof(inner)) ||
      strip_function(b, "rgb", inner, sizeof(inner))) {
    bool has_alpha = b[3] == 'a' || b[3] == 'A';
    char *args[8];
    int n = split_args(inner, args, 8);
    if (n < 3)
      return false;
    Color c = {0, 0, 0, 1};
    if (!parse_component(args[0], &c.r, true) ||
        !parse_component(args[1], &c.g, true) ||
        !parse_component(args[2], &c.b, true))
      return false;
    if (has_alpha) {
      if (n < 4 || !parse_component(args[3], &c.a, false))
        return false;
    }
    *out = c;
    return true;
  }
  if (b[0] == '#')
    return parse_hex(b + 1, out);
  return named_color(b, out);
}

/* ---------- GTK theme color lookup ---------- */

static char *read_settings_value(const char *path, const char *key) {
  FILE *f = fopen(path, "r");
  if (!f)
    return NULL;
  char line[4096], *result = NULL;
  while (fgets(line, sizeof(line), f)) {
    char *p = trim(line);
    if (*p == '#' || *p == ';' || *p == '[')
      continue;
    char *eq = strchr(p, '=');
    if (!eq)
      continue;
    *eq = '\0';
    if (strcmp(trim(p), key) != 0)
      continue;
    free(result);
    result = strdup(trim(eq + 1));
  }
  fclose(f);
  return result;
}

static void collect_theme_file(Defs *defs, const char *path) {
  char *text = read_file(path);
  if (!text)
    return;
  char *clean = strip_comments(text);
  free(text);
  if (clean) {
    collect_defines(clean, defs);
    free(clean);
  }
}

static void collect_theme_dir(Defs *defs, const char *dir, bool dark) {
  char path[4128];
  snprintf(path, sizeof(path), "%s/gtk.css", dir);
  collect_theme_file(defs, path);
  if (dark) {
    snprintf(path, sizeof(path), "%s/gtk-dark.css", dir);
    collect_theme_file(defs, path);
  }
}

static void collect_theme(Defs *defs, const char *theme, bool dark) {
  const char *home = getenv("HOME");
  const char *data = getenv("XDG_DATA_HOME");
  char name_buf[256];
  const char *names[2] = {theme, NULL};
  int name_count = 1;
  if (dark) {
    size_t tl = strlen(theme);
    if (!(tl >= 5 && strcasecmp(theme + tl - 5, "-dark") == 0)) {
      snprintf(name_buf, sizeof(name_buf), "%s-dark", theme);
      names[name_count++] = name_buf;
    }
  }
  char dir[4096];
  for (int n = 0; n < name_count; n++) {
    const char *nm = names[n];
    if (data && *data) {
      snprintf(dir, sizeof(dir), "%s/themes/%s/gtk-3.0", data, nm);
      collect_theme_dir(defs, dir, n == 0 ? dark : true);
    }
    if (home && *home) {
      snprintf(dir, sizeof(dir), "%s/.themes/%s/gtk-3.0", home, nm);
      collect_theme_dir(defs, dir, n == 0 ? dark : true);
    }
    snprintf(dir, sizeof(dir), "/usr/share/themes/%s/gtk-3.0", nm);
    collect_theme_dir(defs, dir, n == 0 ? dark : true);
  }
}

/* ---------- Stylesheet rules ---------- */

static int class_index(const char *name) {
  if (!name)
    return -1;
  for (int i = 0; i < 8; i++)
    if (surface_cfgs[i].css && strcmp(name, surface_cfgs[i].css) == 0)
      return i;
  return -1;
}

Color style_color_for_class(const char *css_class) {
  int idx = class_index(css_class);
  return idx < 0 ? (Color){0, 0, 0, 0} : surface_colors[idx];
}

int style_border_for_class(const char *css_class) {
  int idx = class_index(css_class);
  return idx < 0 ? 0 : surface_borders[idx];
}

Color style_border_color_for_class(const char *css_class) {
  int idx = class_index(css_class);
  return idx < 0 ? (Color){0, 0, 0, 0} : surface_border_colors[idx];
}

static char *gsettings_get(const char *schema, const char *key) {
  char cmd[256], buf[512];
  snprintf(cmd, sizeof(cmd), "gsettings get %s %s 2>/dev/null", schema, key);
  FILE *f = popen(cmd, "r");
  if (!f)
    return NULL;
  char *line = fgets(buf, sizeof(buf), f);
  pclose(f);
  if (!line)
    return NULL;
  char *s = trim(line);
  size_t len = strlen(s);
  if (len >= 2 && s[0] == '\'' && s[len - 1] == '\'') {
    s[len - 1] = '\0';
    s++;
  }
  if (!*s || strcmp(s, "nothing") == 0)
    return NULL;
  return strdup(s);
}

static void determine_theme(StyleCtx *ctx, char **theme_out) {
  char *theme = NULL;
  bool dark = false, from_settings = false;
  const char *env = getenv("GTK_THEME");
  if (env && *env) {
    theme = strdup(env);
    char *colon = strchr(theme, ':');
    if (colon) {
      *colon = '\0';
      dark = strcasecmp(colon + 1, "dark") == 0;
    }
  }
  if (!theme) {
    const char *home = getenv("HOME"), *xdg = getenv("XDG_CONFIG_HOME");
    char path[4096];
    const char *dirs[2] = {xdg && *xdg ? xdg : NULL,
                           home && *home ? home : NULL};
    for (int i = 0; i < 2 && !theme; i++) {
      if (!dirs[i])
        continue;
      snprintf(path, sizeof(path), i == 0 ? "%s/gtk-3.0/settings.ini"
                                          : "%s/.config/gtk-3.0/settings.ini",
               dirs[i]);
      theme = read_settings_value(path, "gtk-theme-name");
      char *pd = read_settings_value(path, "gtk-application-prefer-dark-theme");
      if (pd) {
        dark = !strcmp(pd, "1") || !strcasecmp(pd, "true");
        free(pd);
      }
      if (theme)
        from_settings = true;
    }
  }
  /* Fall back to the live GSettings/dconf values (no GLib linkage needed). */
  if (!theme)
    theme = gsettings_get("org.gnome.desktop.interface", "gtk-theme");
  if (!dark && !from_settings) {
    char *scheme = gsettings_get("org.gnome.desktop.interface", "color-scheme");
    if (scheme) {
      dark = !strcmp(scheme, "prefer-dark");
      free(scheme);
    }
  }
  if (!theme)
    theme = strdup("Adwaita");
  size_t tl = strlen(theme);
  if (tl >= 5 && !strcasecmp(theme + tl - 5, "-dark"))
    dark = true;
  ctx->dark = dark;
  *theme_out = theme;
}

static char *active_theme = NULL;
static bool active_dark = false;

static bool build_surface_exprs(const char **exprs, double *alphas,
                                const char **bexprs, int *borders) {
  bool need_theme = false;
  for (int i = 0; i < 8; i++) {
    SurfaceConfig *c = &surface_cfgs[i];
    bool eff_gtk = c->gtk_colors_set ? c->gtk_colors : g_style_gtk_colors;
    if (c->color)
      exprs[i] = c->color;
    else if (c->gtk_colors_set && c->gtk_colors)
      exprs[i] = "@theme_bg_color";
    else if (c->gtk_colors_set)
      exprs[i] = g_style_color ? g_style_color : "#000000";
    else if (g_style_color)
      exprs[i] = g_style_color;
    else
      exprs[i] = eff_gtk ? "@theme_bg_color" : "#000000";
    double a = c->alpha_set ? c->alpha : g_style_alpha;
    alphas[i] = a < 0 ? 0 : (a > 1 ? 1 : a);
    borders[i] = c->borders >= 0 ? c->borders : g_style_borders;
    if (borders[i] < 0)
      borders[i] = 0;
    bexprs[i] = c->border_color
                    ? c->border_color
                    : (g_style_border_color ? g_style_border_color
                                            : "@theme_fg_color");
    if (strchr(exprs[i], '@'))
      need_theme = true;
    if (borders[i] > 0 && strchr(bexprs[i], '@'))
      need_theme = true;
  }
  return need_theme;
}

bool style_theme_is_different(void) {
  const char *exprs[8], *bexprs[8];
  double alphas[8];
  int borders[8];
  if (!build_surface_exprs(exprs, alphas, bexprs, borders))
    return false;
  StyleCtx ctx = {0};
  char *theme = NULL;
  determine_theme(&ctx, &theme);
  bool diff = !active_theme || strcmp(theme ? theme : "", active_theme) != 0 ||
              ctx.dark != active_dark;
  free(theme);
  return diff;
}

void load_style(void) {
  const char *exprs[8], *bexprs[8];
  double alphas[8];
  int borders[8];
  bool need_theme = build_surface_exprs(exprs, alphas, bexprs, borders);

  StyleCtx ctx = {0};
  if (need_theme) {
    char *theme = NULL;
    determine_theme(&ctx, &theme);
    free(active_theme);
    active_theme = theme ? strdup(theme) : NULL;
    active_dark = ctx.dark;
    collect_theme(&ctx.defs, theme, ctx.dark);
    free(theme);

    /* User GTK overrides (~/.config/gtk-3.0/gtk.css) come after the theme. */
    const char *home = getenv("HOME");
    const char *xdg = getenv("XDG_CONFIG_HOME");
    char path[4096];
    const char *bases[2] = {xdg && *xdg ? xdg : NULL, NULL};
    if (home && *home)
      snprintf(path, sizeof(path), "%s/.config", home), bases[1] = path;
    char gtk_css[4128];
    for (int i = 0; i < 2; i++) {
      if (!bases[i])
        continue;
      snprintf(gtk_css, sizeof(gtk_css), "%s/gtk-3.0/gtk.css", bases[i]);
      collect_theme_file(&ctx.defs, gtk_css);
    }
  } else {
    free(active_theme);
    active_theme = NULL;
    active_dark = false;
  }

  for (int i = 0; i < 8; i++) {
    Color c = {0, 0, 0, 1};
    if (!parse_color(&ctx, exprs[i], &c, 0)) {
      fprintf(stderr, "roundframe: invalid style color '%s', using default\n",
              exprs[i]);
      SurfaceConfig *sc = &surface_cfgs[i];
      bool eff_gtk =
          sc->gtk_colors_set ? sc->gtk_colors : g_style_gtk_colors;
      if (!parse_color(&ctx,
                       (eff_gtk && need_theme) ? "@theme_bg_color" : "#000000",
                       &c, 0))
        c = (Color){0, 0, 0, 1};
    }
    c.a *= alphas[i];
    surface_colors[i] = c;

    Color bc = {1, 1, 1, 1};
    if (borders[i] > 0) {
      if (!parse_color(&ctx, bexprs[i], &bc, 0)) {
        fprintf(stderr, "roundframe: invalid border color '%s', using default\n",
                bexprs[i]);
        if (!parse_color(&ctx, "@theme_fg_color", &bc, 0))
          bc = (Color){1, 1, 1, 1};
      }
      bc.a *= alphas[i];
    } else {
      bc = (Color){0, 0, 0, 0};
    }
    surface_borders[i] = borders[i];
    surface_border_colors[i] = bc;
  }
  defs_free(&ctx.defs);
}
