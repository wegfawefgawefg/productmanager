#pragma once

// An SDL window shown as a wlr layer-shell surface (sway and other wlroots
// compositors): no window frame, not tiled, never in the focus order, on
// every workspace, at a fixed spot of an output.
//
// SDL keeps rendering and input. The window must be made with
// create_layer_window() (an SDL custom-role surface) after SDL_Init chose the
// wayland driver. SDL_ShowWindow, SDL_HideWindow and SDL_SetWindowPosition do
// nothing on such a window; use layer_surface_show/hide and the margins.
//
// Built without Wayland, every function here reports "no layer shell".

#include <SDL3/SDL.h>

#include <cstdint>

enum LayerEdge : uint32_t {
    layer_edge_top = 1,
    layer_edge_bottom = 2,
    layer_edge_left = 4,
    layer_edge_right = 8,
};

enum class LayerLevel { background = 0, bottom = 1, top = 2, overlay = 3 };

struct LayerSpec {
    LayerLevel level = LayerLevel::top;
    uint32_t edges = 0; // LayerEdge bits: the corner or side it sits against
    int margin_top = 0;
    int margin_right = 0;
    int margin_bottom = 0;
    int margin_left = 0;
    bool click_through = false; // empty input region: clicks fall through
    const char* name = "";      // the layer-shell namespace
    // the output to show on, by its name ("DP-2"); null, or no output of that
    // name right now: the compositor picks the focused one
    const char* output = nullptr;
    // Scale the buffer ourselves to the output each show lands on. For a
    // surface that is shown again and again on whichever output has focus:
    // sway 1.9 never sends a layer surface "leave", so its fractional-scale
    // hint becomes the largest scale of every output the surface was ever
    // on. The window must then be made WITHOUT SDL_WINDOW_HIGH_PIXEL_DENSITY
    // (SDL sizes are buffer pixels); input is not scaled, so only use this
    // for click-through surfaces.
    bool scale_per_show = false;
};

struct LayerSurface;

// true when WAYLAND_DISPLAY reaches a compositor that offers layer shell;
// call before SDL_Init to decide on the wayland driver
bool layer_shell_offered();

// before SDL_Init: when WAYLAND_DISPLAY is set, ask SDL for its wayland
// driver first, then x11. SDL 3.2+ only picks Wayland by itself when the
// compositor has fifo-v1 and commit-timing, which sway 1.9 lacks, so it
// would run under XWayland, blurry at fractional scales. An SDL_VIDEO_DRIVER
// in the environment still wins.
void prefer_wayland_driver();

// true when SDL runs on its wayland driver
bool sdl_on_wayland();

// an SDL window with a custom-role surface, sized in logical units, drawn at
// the output's real pixel density when SDL_WINDOW_HIGH_PIXEL_DENSITY is set
SDL_Window* create_layer_window(const char* title, int w, int h, SDL_WindowFlags flags);

// binds layer shell on SDL's connection; nullptr when it is not offered.
// The surface is not shown yet.
LayerSurface* layer_surface_new(SDL_Window* window, const LayerSpec& spec);
void layer_surface_free(LayerSurface* layer);

// maps the surface on the focused output, at the window's current size, and
// waits for the compositor's first configure; render and present right after
bool layer_surface_show(LayerSurface* layer);
// unmaps it; the next show places it again on whichever output has focus
void layer_surface_hide(LayerSurface* layer);
// shown and not closed by the compositor (it closes ours when the output goes)
bool layer_surface_shown(const LayerSurface* layer);

// buffer pixels per logical pixel: with scale_per_show, the scale of the
// output the surface is on now; otherwise SDL's pixel density
float layer_surface_scale(const LayerSurface* layer);

// new logical size; the anchored corner stays put. Present a frame after.
void layer_surface_resize(LayerSurface* layer, int w, int h);
void layer_surface_set_margins(LayerSurface* layer, int top, int right, int bottom, int left);

// the Wayland connection's fd, to poll() while idle; flush before polling
int layer_surface_fd(const LayerSurface* layer);
void layer_surface_flush(LayerSurface* layer);
