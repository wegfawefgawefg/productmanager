#include "layer_shell.hpp"

#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

void prefer_wayland_driver() {
    const char* socket = std::getenv("WAYLAND_DISPLAY");
    if (socket && *socket) {
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "wayland,x11");
    }
}

bool sdl_on_wayland() {
    const char* driver = SDL_GetCurrentVideoDriver();
    return driver && std::strcmp(driver, "wayland") == 0;
}

SDL_Window* create_layer_window(const char* title, int w, int h, SDL_WindowFlags flags) {
    SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, title);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, w);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, h);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_FLAGS_NUMBER, (Sint64)flags);
    SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_WAYLAND_SURFACE_ROLE_CUSTOM_BOOLEAN,
                           true);
    SDL_Window* window = SDL_CreateWindowWithProperties(props);
    SDL_DestroyProperties(props);
    return window;
}

#ifdef WEG_LAYER_SHELL

#include <wayland-client.h>

// the generated C header names a parameter "namespace"
#define namespace name_space
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#undef namespace
#include "fractional-scale-v1-client-protocol.h"
#include "viewporter-client-protocol.h"

struct LayerSurface {
    SDL_Window* window = nullptr;
    wl_display* display = nullptr;
    wl_surface* surface = nullptr;
    wl_compositor* compositor = nullptr;
    zwlr_layer_shell_v1* shell = nullptr;
    zwlr_layer_surface_v1* role = nullptr; // only while shown
    wp_viewporter* viewporter = nullptr;   // scale_per_show only
    wp_viewport* viewport = nullptr;
    wp_fractional_scale_manager_v1* fractional = nullptr; // scale_per_show only
    LayerSpec spec;
    int logical_w = 0;
    int logical_h = 0;
    float scale = 1.0f; // scale_per_show only
    bool configured = false;
    bool closed = false;
};

struct Globals {
    wl_compositor* compositor = nullptr;
    zwlr_layer_shell_v1* shell = nullptr;
    wp_viewporter* viewporter = nullptr;
    wp_fractional_scale_manager_v1* fractional = nullptr;
};

static void on_global(void* data, wl_registry* registry, uint32_t name, const char* interface,
                      uint32_t version) {
    Globals* globals = static_cast<Globals*>(data);
    if (std::strcmp(interface, wl_compositor_interface.name) == 0 && !globals->compositor) {
        globals->compositor = static_cast<wl_compositor*>(
            wl_registry_bind(registry, name, &wl_compositor_interface, 1));
    } else if (std::strcmp(interface, zwlr_layer_shell_v1_interface.name) == 0 &&
               !globals->shell) {
        uint32_t use = version < 4 ? version : 4;
        globals->shell = static_cast<zwlr_layer_shell_v1*>(
            wl_registry_bind(registry, name, &zwlr_layer_shell_v1_interface, use));
    } else if (std::strcmp(interface, wp_viewporter_interface.name) == 0 &&
               !globals->viewporter) {
        globals->viewporter = static_cast<wp_viewporter*>(
            wl_registry_bind(registry, name, &wp_viewporter_interface, 1));
    } else if (std::strcmp(interface, wp_fractional_scale_manager_v1_interface.name) == 0 &&
               !globals->fractional) {
        globals->fractional = static_cast<wp_fractional_scale_manager_v1*>(
            wl_registry_bind(registry, name, &wp_fractional_scale_manager_v1_interface, 1));
    }
}

static void on_global_remove(void*, wl_registry*, uint32_t) {}

static const wl_registry_listener registry_listener = {on_global, on_global_remove};

static bool has_layer_shell(wl_display* display, Globals& globals) {
    wl_registry* registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &registry_listener, &globals);
    wl_display_roundtrip(display);
    wl_registry_destroy(registry);
    return globals.shell != nullptr && globals.compositor != nullptr;
}

static void free_globals(Globals& globals) {
    if (globals.shell) {
        zwlr_layer_shell_v1_destroy(globals.shell);
    }
    if (globals.compositor) {
        wl_compositor_destroy(globals.compositor);
    }
    if (globals.viewporter) {
        wp_viewporter_destroy(globals.viewporter);
    }
    if (globals.fractional) {
        wp_fractional_scale_manager_v1_destroy(globals.fractional);
    }
    globals = {};
}

bool layer_shell_offered() {
    const char* socket = std::getenv("WAYLAND_DISPLAY");
    if ((!socket || !*socket) && !std::getenv("WAYLAND_SOCKET")) {
        return false;
    }
    wl_display* display = wl_display_connect(nullptr);
    if (!display) {
        return false;
    }
    Globals globals;
    bool offered = has_layer_shell(display, globals);
    free_globals(globals);
    wl_display_disconnect(display);
    return offered;
}

static void on_configure(void* data, zwlr_layer_surface_v1* role, uint32_t serial, uint32_t,
                         uint32_t) {
    LayerSurface* layer = static_cast<LayerSurface*>(data);
    // the size is always ours (we set one and anchor to a corner, never to
    // two opposite edges), so it is echoed back and not applied here: a late
    // echo of an older size must not undo a newer resize. The ack takes
    // effect with the next frame's commit.
    zwlr_layer_surface_v1_ack_configure(role, serial);
    layer->configured = true;
}

static void drop_role(LayerSurface* layer) {
    if (!layer->role) {
        return;
    }
    // a null buffer unmaps it; with no buffer left the surface can take a
    // new layer role on the next show
    wl_surface_attach(layer->surface, nullptr, 0, 0);
    wl_surface_commit(layer->surface);
    zwlr_layer_surface_v1_destroy(layer->role);
    layer->role = nullptr;
    layer->configured = false;
    wl_display_flush(layer->display);
}

static void on_closed(void* data, zwlr_layer_surface_v1*) {
    LayerSurface* layer = static_cast<LayerSurface*>(data);
    layer->closed = true;
    drop_role(layer);
}

static const zwlr_layer_surface_v1_listener role_listener = {on_configure, on_closed};

// --- finding an output by name ----------------------------------------------
// A fresh registry each time, so outputs plugged in or out since the last show
// count. wl_output's "name" event needs version 4 (sway 1.8+).

struct NamedOutput {
    wl_output* output = nullptr;
    std::string name;
};

static void out_geometry(void*, wl_output*, int32_t, int32_t, int32_t, int32_t, int32_t,
                         const char*, const char*, int32_t) {}
static void out_mode(void*, wl_output*, uint32_t, int32_t, int32_t, int32_t) {}
static void out_done(void*, wl_output*) {}
static void out_scale(void*, wl_output*, int32_t) {}
static void out_name(void* data, wl_output*, const char* name) {
    static_cast<NamedOutput*>(data)->name = name;
}
static void out_description(void*, wl_output*, const char*) {}

static const wl_output_listener output_listener = {out_geometry, out_mode,  out_done,
                                                   out_scale,    out_name,  out_description};

static void outputs_global(void* data, wl_registry* registry, uint32_t name,
                           const char* interface, uint32_t version) {
    if (std::strcmp(interface, wl_output_interface.name) != 0 || version < 4) {
        return;
    }
    auto* list = static_cast<std::vector<NamedOutput*>*>(data);
    NamedOutput* entry = new NamedOutput;
    entry->output =
        static_cast<wl_output*>(wl_registry_bind(registry, name, &wl_output_interface, 4));
    wl_output_add_listener(entry->output, &output_listener, entry);
    list->push_back(entry);
}

static const wl_registry_listener outputs_listener = {outputs_global, on_global_remove};

// the output called name, or null; the caller releases it
static wl_output* find_output(wl_display* display, const char* name) {
    if (!name || !*name) {
        return nullptr;
    }
    std::vector<NamedOutput*> list;
    wl_registry* registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &outputs_listener, &list);
    wl_display_roundtrip(display); // the globals
    wl_display_roundtrip(display); // each output's events
    wl_registry_destroy(registry);
    wl_output* found = nullptr;
    for (NamedOutput* entry : list) {
        if (!found && entry->name == name) {
            found = entry->output;
        } else {
            wl_output_release(entry->output);
        }
        delete entry;
    }
    return found;
}

LayerSurface* layer_surface_new(SDL_Window* window, const LayerSpec& spec) {
    SDL_PropertiesID props = SDL_GetWindowProperties(window);
    auto* display = static_cast<wl_display*>(
        SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, nullptr));
    auto* surface = static_cast<wl_surface*>(
        SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr));
    if (!display || !surface) {
        return nullptr;
    }
    Globals globals;
    if (!has_layer_shell(display, globals) || (spec.scale_per_show && !globals.viewporter)) {
        free_globals(globals);
        return nullptr;
    }
    LayerSurface* layer = new LayerSurface;
    layer->window = window;
    layer->display = display;
    layer->surface = surface;
    layer->compositor = globals.compositor;
    layer->shell = globals.shell;
    layer->spec = spec;
    SDL_GetWindowSize(window, &layer->logical_w, &layer->logical_h);
    if (spec.scale_per_show) {
        layer->viewporter = globals.viewporter;
        layer->fractional = globals.fractional; // may be missing: then SDL's guess
        layer->viewport = wp_viewporter_get_viewport(layer->viewporter, surface);
        wp_viewport_set_destination(layer->viewport, layer->logical_w, layer->logical_h);
    } else {
        if (globals.viewporter) {
            wp_viewporter_destroy(globals.viewporter);
        }
        if (globals.fractional) {
            wp_fractional_scale_manager_v1_destroy(globals.fractional);
        }
    }
    if (spec.click_through) {
        // an empty input region; it stays on the surface across shows
        wl_region* region = wl_compositor_create_region(layer->compositor);
        wl_surface_set_input_region(surface, region);
        wl_region_destroy(region);
    }
    return layer;
}

void layer_surface_free(LayerSurface* layer) {
    if (!layer) {
        return;
    }
    drop_role(layer);
    if (layer->viewport) {
        wp_viewport_destroy(layer->viewport);
        wp_viewporter_destroy(layer->viewporter);
    }
    if (layer->fractional) {
        wp_fractional_scale_manager_v1_destroy(layer->fractional);
    }
    zwlr_layer_shell_v1_destroy(layer->shell);
    wl_compositor_destroy(layer->compositor);
    wl_display_flush(layer->display);
    delete layer;
}

struct Probe {
    float scale = 0.0f;
    bool configured = false;
    bool closed = false;
};

static void probe_scale(void* data, wp_fractional_scale_v1*, uint32_t scale) {
    static_cast<Probe*>(data)->scale = (float)scale / 120.0f;
}

static const wp_fractional_scale_v1_listener probe_scale_listener = {probe_scale};

static void probe_configure(void* data, zwlr_layer_surface_v1*, uint32_t, uint32_t, uint32_t) {
    static_cast<Probe*>(data)->configured = true;
}

static void probe_closed(void* data, zwlr_layer_surface_v1*) {
    static_cast<Probe*>(data)->closed = true;
}

static const zwlr_layer_surface_v1_listener probe_role_listener = {probe_configure, probe_closed};

// The scale of the output a new layer surface lands on, 0 when unknown. A
// throwaway surface asks, and is destroyed before it ever gets a buffer, so
// nothing shows. Our long-lived surface cannot be asked: sway 1.9 never sends
// a layer surface "leave", so its scale hint (and its "enter" events) stay
// stuck at the largest scale of every output it was ever shown on, while a
// fresh surface hears the scale of the output sway picks for it at once.
static float probe_output_scale(LayerSurface* layer, wl_output* output) {
    if (!layer->fractional) {
        return 0.0f;
    }
    Probe probe;
    wl_surface* surface = wl_compositor_create_surface(layer->compositor);
    wp_fractional_scale_v1* fractional =
        wp_fractional_scale_manager_v1_get_fractional_scale(layer->fractional, surface);
    wp_fractional_scale_v1_add_listener(fractional, &probe_scale_listener, &probe);
    zwlr_layer_surface_v1* role = zwlr_layer_shell_v1_get_layer_surface(
        layer->shell, surface, output, (uint32_t)layer->spec.level, layer->spec.name);
    zwlr_layer_surface_v1_add_listener(role, &probe_role_listener, &probe);
    zwlr_layer_surface_v1_set_size(role, 1, 1);
    zwlr_layer_surface_v1_set_anchor(role, layer->spec.edges);
    wl_surface_commit(surface);
    for (int i = 0; i < 20 && !probe.configured && !probe.closed; i++) {
        if (wl_display_roundtrip(layer->display) < 0) {
            break;
        }
    }
    zwlr_layer_surface_v1_destroy(role);
    wp_fractional_scale_v1_destroy(fractional);
    wl_surface_destroy(surface);
    return probe.scale;
}

// buffer pixels for the output this show lands on; the viewport keeps the
// logical size
static void apply_output_scale(LayerSurface* layer, float probed) {
    float scale = probed;
    if (scale <= 0.0f) {
        // SDL's desktop mode of an output carries its fractional scale
        const SDL_DisplayMode* mode =
            SDL_GetDesktopDisplayMode(SDL_GetDisplayForWindow(layer->window));
        scale = mode && mode->pixel_density > 0.0f ? mode->pixel_density : 1.0f;
    }
    layer->scale = scale;
    SDL_SetWindowSize(layer->window, (int)SDL_lroundf(layer->logical_w * scale),
                      (int)SDL_lroundf(layer->logical_h * scale));
}

bool layer_surface_show(LayerSurface* layer) {
    if (!layer) {
        return false;
    }
    if (layer->role) {
        return layer->configured;
    }
    const LayerSpec& spec = layer->spec;
    layer->closed = false;
    layer->configured = false;
    // the named output when it is there; none: the compositor picks the
    // focused one
    wl_output* output = find_output(layer->display, spec.output);
    // asked first, at the same moment, so sway picks the same output for both
    float probed = spec.scale_per_show ? probe_output_scale(layer, output) : 0.0f;
    layer->role = zwlr_layer_shell_v1_get_layer_surface(layer->shell, layer->surface, output,
                                                        (uint32_t)spec.level, spec.name);
    if (output) {
        wl_output_release(output); // the surface keeps its output
    }
    zwlr_layer_surface_v1_add_listener(layer->role, &role_listener, layer);
    zwlr_layer_surface_v1_set_size(layer->role, (uint32_t)layer->logical_w,
                                   (uint32_t)layer->logical_h);
    zwlr_layer_surface_v1_set_anchor(layer->role, spec.edges);
    zwlr_layer_surface_v1_set_margin(layer->role, spec.margin_top, spec.margin_right,
                                     spec.margin_bottom, spec.margin_left);
    zwlr_layer_surface_v1_set_keyboard_interactivity(
        layer->role, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
    wl_surface_commit(layer->surface);
    // the first configure answers this commit; a few roundtrips at most
    for (int i = 0; i < 20 && !layer->configured && !layer->closed; i++) {
        if (wl_display_roundtrip(layer->display) < 0) {
            break;
        }
    }
    if (layer->configured && spec.scale_per_show) {
        apply_output_scale(layer, probed);
    }
    return layer->configured;
}

void layer_surface_hide(LayerSurface* layer) {
    if (layer) {
        drop_role(layer);
    }
}

bool layer_surface_shown(const LayerSurface* layer) {
    return layer && layer->role && layer->configured;
}

float layer_surface_scale(const LayerSurface* layer) {
    if (!layer) {
        return 1.0f;
    }
    if (layer->spec.scale_per_show) {
        return layer->scale;
    }
    return SDL_GetWindowPixelDensity(layer->window);
}

void layer_surface_resize(LayerSurface* layer, int w, int h) {
    if (!layer) {
        return;
    }
    layer->logical_w = w;
    layer->logical_h = h;
    if (layer->viewport) {
        wp_viewport_set_destination(layer->viewport, w, h);
        SDL_SetWindowSize(layer->window, (int)SDL_lroundf(w * layer->scale),
                          (int)SDL_lroundf(h * layer->scale));
    } else {
        SDL_SetWindowSize(layer->window, w, h);
    }
    if (layer->role) {
        zwlr_layer_surface_v1_set_size(layer->role, (uint32_t)w, (uint32_t)h);
    }
}

void layer_surface_set_margins(LayerSurface* layer, int top, int right, int bottom, int left) {
    if (!layer) {
        return;
    }
    layer->spec.margin_top = top;
    layer->spec.margin_right = right;
    layer->spec.margin_bottom = bottom;
    layer->spec.margin_left = left;
    if (layer->role) {
        zwlr_layer_surface_v1_set_margin(layer->role, top, right, bottom, left);
    }
}

int layer_surface_fd(const LayerSurface* layer) {
    return layer ? wl_display_get_fd(layer->display) : -1;
}

void layer_surface_flush(LayerSurface* layer) {
    if (layer) {
        wl_display_flush(layer->display);
    }
}

#else // built without Wayland: no layer shell, the X11 paths only

struct LayerSurface {};

bool layer_shell_offered() { return false; }
LayerSurface* layer_surface_new(SDL_Window*, const LayerSpec&) { return nullptr; }
void layer_surface_free(LayerSurface*) {}
bool layer_surface_show(LayerSurface*) { return false; }
void layer_surface_hide(LayerSurface*) {}
bool layer_surface_shown(const LayerSurface*) { return false; }
float layer_surface_scale(const LayerSurface*) { return 1.0f; }
void layer_surface_resize(LayerSurface*, int, int) {}
void layer_surface_set_margins(LayerSurface*, int, int, int, int) {}
int layer_surface_fd(const LayerSurface*) { return -1; }
void layer_surface_flush(LayerSurface*) {}

#endif
