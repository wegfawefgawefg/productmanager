#include "wm.hpp"

#include <cstdlib>
#include <unistd.h>

#include "focus.hpp"
#include "json.hpp"
#include "transcript_parts.hpp"

using nlohmann::json;

// SWAYSOCK can outlive its sway in a session manager's environment (an i3
// session started after a sway one), so the socket must also be there
bool on_sway() {
    const char* sock = std::getenv("SWAYSOCK");
    return sock && *sock && access(sock, F_OK) == 0;
}

static json get_tree() {
    if (on_sway()) {
        return json::parse(run_program({"swaymsg", "-r", "-t", "get_tree"}), nullptr, false);
    }
    return json::parse(run_program({"i3-msg", "-t", "get_tree"}), nullptr, false);
}

// i3: windows are keyed by their X window id
static void walk_i3(const json& node, const std::string& workspace,
                    std::map<long, std::string>& out) {
    std::string here = workspace;
    if (str_field(node, "type") == "workspace") {
        here = str_field(node, "name");
    }
    auto win = node.find("window");
    if (win != node.end() && win->is_number_integer() && !here.empty()) {
        out[win->get<long>()] = here;
    }
    for (const char* key : {"nodes", "floating_nodes"}) {
        auto kids = node.find(key);
        if (kids == node.end() || !kids->is_array()) {
            continue;
        }
        for (const json& kid : *kids) {
            walk_i3(kid, here, out);
        }
    }
}

// sway: a view is a container with a client pid; keyed by its con id
static bool is_view(const json& node) {
    return num_field(node, "pid", 0) > 0 && num_field(node, "id", 0) > 0;
}

static void walk_sway(const json& node, const std::string& workspace,
                      std::map<long, std::string>& out) {
    std::string here = workspace;
    if (str_field(node, "type") == "workspace") {
        here = str_field(node, "name");
    }
    if (is_view(node) && !here.empty()) {
        out[(long)num_field(node, "id", 0)] = here;
    }
    for (const char* key : {"nodes", "floating_nodes"}) {
        auto kids = node.find(key);
        if (kids == node.end() || !kids->is_array()) {
            continue;
        }
        for (const json& kid : *kids) {
            walk_sway(kid, here, out);
        }
    }
}

std::map<long, std::string> window_workspaces() {
    std::map<long, std::string> out;
    json tree = get_tree();
    if (!tree.is_object()) {
        return out;
    }
    if (on_sway()) {
        walk_sway(tree, "", out);
    } else {
        walk_i3(tree, "", out);
    }
    return out;
}

void move_to_workspace(long window, const std::string& workspace) {
    if (on_sway()) {
        std::string cmd = "[con_id=" + std::to_string(window) +
                          "] move container to workspace \"" + workspace + "\"";
        run_program({"swaymsg", "-q", cmd});
        return;
    }
    std::string cmd = "[id=" + std::to_string(window) + "] move container to workspace \"" +
                      workspace + "\"";
    run_program({"i3-msg", "-q", cmd});
}

static void collect_views(const json& node, std::map<int, long>& out) {
    if (is_view(node)) {
        out.emplace((int)num_field(node, "pid", 0), (long)num_field(node, "id", 0));
    }
    for (const char* key : {"nodes", "floating_nodes"}) {
        auto kids = node.find(key);
        if (kids == node.end() || !kids->is_array()) {
            continue;
        }
        for (const json& kid : *kids) {
            collect_views(kid, out);
        }
    }
}

std::map<int, long> sway_windows_by_pid() {
    std::map<int, long> out;
    json tree = get_tree();
    if (tree.is_object()) {
        collect_views(tree, out);
    }
    return out;
}

long sway_window_of_pid(int pid) {
    std::map<int, long> views = sway_windows_by_pid();
    auto it = views.find(pid);
    return it == views.end() ? 0 : it->second;
}

void sway_focus(long con_id) {
    run_program({"swaymsg", "-q", "[con_id=" + std::to_string(con_id) + "] focus"});
}
