# RoundFrame

A lightweight application that creates rounded screen frames for multiple monitors using the Wayland layer-shell protocol.

<img width="1920" height="1080" alt="frame_light" src="https://github.com/user-attachments/assets/f39d2bc2-9180-4f95-b2d4-c9c98d5e0f9c" />
<img width="1920" height="1080" alt="frame_dark" src="https://github.com/user-attachments/assets/c1de54dc-978c-48e5-a895-780f4631a242" />

## Prerequisites

- Wayland client library (`wayland-client`)
- `wayland-protocols` and `wayland-scanner` (build time)

## Build Instructions

1. Install dependencies (`wayland wayland-protocols`).
2. Clone the repo `git clone https://github.com/SsubezZ/roundframe.git`.
3. Run `make` to build the project.
4. Run `./roundframe` to execute the application.


## Usage

### Start

```
roundframe
```

### Reload

```
killall -USR1 roundframe
```

Reloads automatic on config/theme update.

## Config

Configuration is read from `~/.config/roundframe/config.ini`. Example:

```ini
[frame]
name=roundframe
unique_names=true
layer=top # top, bottom, overlay, background
multi_layers=1 # 1: 8 surfaces per monitor[low usages], 0: 1 fullscreen surface per monitor
monitors=

[top]
thickness=0
exclusive=true

[bottom]
thickness=4
exclusive=true

[left]
thickness=4
exclusive=true

[right]
thickness=4
exclusive=true

[top-left]
radius=12
exclusive=false

[top-right]
radius=12
exclusive=false

[bottom-left]
radius=12
exclusive=false

[bottom-right]
radius=12
exclusive=false

[style]
radius=10
alpha=0.95
borders=1
gtk_colors=1
color=#0F0F0F
border_color=#CCCCCC
```

Styling is configured in the `[style]` section:

- `gtk_colors=1` uses the active GTK theme background color; `0` uses `color`.
- `color` sets the base color (hex, `rgb()`/`rgba()`, named, or `@theme_*`).
- `alpha` sets opacity (default `0.75`).
- `borders` sets the inner border width in px (default `0`).
- `border_color` sets the border color (any color syntax above; default `@theme_fg_color`).
- `radius` sets the default corner radius in px.

Any edge or corner section can override the style defaults with its own `color`, `alpha`, `gtk_colors`, `borders`, and `border_color` keys. `thickness`/`radius` in those sections still control geometry and override the `[style]` defaults.
