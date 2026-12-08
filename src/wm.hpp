#pragma once

#include <map>
#include <string>

// Windows are named by one number in both window managers:
// - i3: the X window id;
// - sway (SWAYSOCK is set): the container id ("con_id"). Native Wayland
//   windows there have no X window id, and XWayland ones are found the same way.

// true when running under sway
bool on_sway();
// every window in the tree mapped to the name of its workspace
std::map<long, std::string> window_workspaces();
// move one window to a workspace by name, without following it
void move_to_workspace(long window, const std::string& workspace);
// sway: each client pid mapped to its first container's con id
std::map<int, long> sway_windows_by_pid();
// sway: the container showing a window owned by this process, 0 when none
long sway_window_of_pid(int pid);
// sway: focus a container
void sway_focus(long con_id);
