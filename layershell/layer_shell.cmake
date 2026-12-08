# Layer-shell surfaces (zwlr_layer_shell_v1) for SDL windows under sway and
# other wlroots compositors:
#
#   include(${CMAKE_CURRENT_SOURCE_DIR}/layershell/layer_shell.cmake)
#   layer_shell_add(my_target)
#
# Without wayland-client or wayland-scanner the helper still builds, as stubs
# that report "no layer shell", and the app keeps its X11 path only.

set(LAYER_SHELL_DIR ${CMAKE_CURRENT_LIST_DIR})

function(layer_shell_add target)
  target_sources(${target} PRIVATE ${LAYER_SHELL_DIR}/layer_shell.cpp)
  target_include_directories(${target} PRIVATE ${LAYER_SHELL_DIR})

  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(WAYLAND_CLIENT QUIET IMPORTED_TARGET wayland-client)
    pkg_get_variable(WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)
  endif()
  find_program(WAYLAND_SCANNER wayland-scanner)
  if(NOT WAYLAND_PROTOCOLS_DIR)
    set(WAYLAND_PROTOCOLS_DIR /usr/share/wayland-protocols)
  endif()
  set(xdg_shell_xml ${WAYLAND_PROTOCOLS_DIR}/stable/xdg-shell/xdg-shell.xml)
  set(viewporter_xml ${WAYLAND_PROTOCOLS_DIR}/stable/viewporter/viewporter.xml)
  set(fractional_xml
      ${WAYLAND_PROTOCOLS_DIR}/staging/fractional-scale/fractional-scale-v1.xml)
  if(NOT WAYLAND_CLIENT_FOUND OR NOT WAYLAND_SCANNER OR NOT EXISTS ${xdg_shell_xml}
     OR NOT EXISTS ${viewporter_xml} OR NOT EXISTS ${fractional_xml})
    message(STATUS "layer shell for ${target}: off (needs wayland-client, "
                   "wayland-scanner and wayland-protocols)")
    return()
  endif()

  set(layer_xml ${LAYER_SHELL_DIR}/wlr-layer-shell-unstable-v1.xml)
  set(gen ${CMAKE_CURRENT_BINARY_DIR}/layershell-gen)
  file(MAKE_DIRECTORY ${gen})
  add_custom_command(
    OUTPUT ${gen}/wlr-layer-shell-unstable-v1-client-protocol.h
           ${gen}/wlr-layer-shell-unstable-v1-protocol.c
           ${gen}/xdg-shell-protocol.c
           ${gen}/viewporter-client-protocol.h
           ${gen}/viewporter-protocol.c
           ${gen}/fractional-scale-v1-client-protocol.h
           ${gen}/fractional-scale-v1-protocol.c
    COMMAND ${WAYLAND_SCANNER} client-header ${layer_xml}
            ${gen}/wlr-layer-shell-unstable-v1-client-protocol.h
    COMMAND ${WAYLAND_SCANNER} private-code ${layer_xml}
            ${gen}/wlr-layer-shell-unstable-v1-protocol.c
    COMMAND ${WAYLAND_SCANNER} private-code ${xdg_shell_xml}
            ${gen}/xdg-shell-protocol.c
    COMMAND ${WAYLAND_SCANNER} client-header ${viewporter_xml}
            ${gen}/viewporter-client-protocol.h
    COMMAND ${WAYLAND_SCANNER} private-code ${viewporter_xml}
            ${gen}/viewporter-protocol.c
    COMMAND ${WAYLAND_SCANNER} client-header ${fractional_xml}
            ${gen}/fractional-scale-v1-client-protocol.h
    COMMAND ${WAYLAND_SCANNER} private-code ${fractional_xml}
            ${gen}/fractional-scale-v1-protocol.c
    DEPENDS ${layer_xml} ${xdg_shell_xml} ${viewporter_xml} ${fractional_xml}
    VERBATIM)

  # The layer-shell code names xdg_popup_interface. A static SDL carries its
  # own xdg-shell, viewporter and fractional-scale interfaces, so ours are renamed to keep the
  # link clean (the C++ side sees the same names through the same defines).
  set(renames
      wp_viewporter_interface=weg_wp_viewporter_interface
      wp_viewport_interface=weg_wp_viewport_interface
      wp_fractional_scale_manager_v1_interface=weg_wp_fractional_scale_manager_v1_interface
      wp_fractional_scale_v1_interface=weg_wp_fractional_scale_v1_interface
      xdg_wm_base_interface=weg_xdg_wm_base_interface
      xdg_positioner_interface=weg_xdg_positioner_interface
      xdg_surface_interface=weg_xdg_surface_interface
      xdg_toplevel_interface=weg_xdg_toplevel_interface
      xdg_popup_interface=weg_xdg_popup_interface)
  set(generated_code ${gen}/wlr-layer-shell-unstable-v1-protocol.c
                     ${gen}/xdg-shell-protocol.c ${gen}/viewporter-protocol.c
                     ${gen}/fractional-scale-v1-protocol.c)
  set_source_files_properties(${generated_code} ${LAYER_SHELL_DIR}/layer_shell.cpp
                              PROPERTIES COMPILE_DEFINITIONS "${renames}")
  target_sources(${target} PRIVATE ${generated_code}
                 ${gen}/wlr-layer-shell-unstable-v1-client-protocol.h
                 ${gen}/viewporter-client-protocol.h
                 ${gen}/fractional-scale-v1-client-protocol.h)
  target_include_directories(${target} PRIVATE ${gen})
  target_compile_definitions(${target} PRIVATE WEG_LAYER_SHELL=1)
  target_link_libraries(${target} PRIVATE PkgConfig::WAYLAND_CLIENT)
  message(STATUS "layer shell for ${target}: on")
endfunction()
