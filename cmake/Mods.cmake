# The mods loader of `larp run` (apps/larp/mods.h, host_name.h: ports of the release's mods.rs and
# host_name.rs). Included after cmake/RustGpu.cmake, which says which Rust source the program is built with.
#
# - The loader's sources, in the program whatever its GPU layer, and its plain parts in the unit tests.
# - mod_hosts.inc (apps/larp/mods_hosts.cpp): the plugin hosts that load the `.asi` files beside them
#   themselves, read from the `ASI_HOSTS` line of the Rust source's own apps/larp/src/mods.rs, so that
#   each flavor leaves to a host what its release leaves (the AMD line has no such line: none). The names
#   are the release's; they are written nowhere in this tree.
# - `winmm.dll` is delay-loaded, as the release's build.rs has it: a `winmm.dll` proxy beside the program
#   is then loaded by `mods::load_all`, under LARP_HOST_NAME, and not while Windows starts the process.
#   The program imports nothing of `winmm.dll` today (LNK4199 says so and is passed over); the option
#   keeps the proxy out of the process' start should an import of it ever come in with a library.

if(TARGET larp)
  target_sources(larp PRIVATE apps/larp/mods.cpp apps/larp/mods_text.cpp apps/larp/host_name.cpp
    apps/larp/mods_layer_rust.cpp apps/larp/mods_hosts.cpp)

  set(larp_mods_rs "")
  if(LARP_RUST_GPU AND (LARP_RUST_SRC STREQUAL "release" OR LARP_RUST_SRC STREQUAL "amd"))
    set(larp_mods_rs "${LARP_RUST_RELEASE_DIR}/apps/larp/src/mods.rs")
  elseif(LARP_RUST_GPU)
    set(larp_mods_rs "${PROJECT_SOURCE_DIR}/ref/src/apps/larp/src/mods.rs")
  endif()
  set(larp_mod_hosts "")
  if(larp_mods_rs AND EXISTS "${larp_mods_rs}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${larp_mods_rs}")
    file(STRINGS "${larp_mods_rs}" larp_mods_line REGEX "^const ASI_HOSTS: &\\[&str\\] = &\\[.*\\];")
    if(larp_mods_line)
      # Lowercase file names only: anything else in the line stops the configure step.
      string(REGEX REPLACE "^const ASI_HOSTS: &\\[&str\\] = &\\[([^]]*)\\].*$" "\\1" larp_mods_names "${larp_mods_line}")
      string(REGEX MATCHALL "\"[a-z0-9_.-]+\"" larp_mod_hosts "${larp_mods_names}")
      string(REGEX REPLACE "\"[a-z0-9_.-]+\"|[, ]" "" larp_mods_rest "${larp_mods_names}")
      if(NOT larp_mods_rest STREQUAL "")
        message(FATAL_ERROR "cmake/Mods.cmake: the ASI_HOSTS line of ${larp_mods_rs} is not a list of lowercase file names")
      endif()
    endif()
  endif()
  set(larp_mod_hosts_text "")
  foreach(host IN LISTS larp_mod_hosts)
    string(APPEND larp_mod_hosts_text "${host}sv,\n")
  endforeach()
  list(LENGTH larp_mod_hosts larp_mod_hosts_count)
  message(STATUS "mods: ${larp_mod_hosts_count} plugin host(s) from the Rust source's mods.rs")
  set(larp_mods_generated "${PROJECT_BINARY_DIR}/generated/mods")
  # Written only when it changed, so a configure step alone rebuilds nothing.
  file(CONFIGURE OUTPUT "${larp_mods_generated}/mod_hosts.inc" CONTENT "${larp_mod_hosts_text}" @ONLY)
  target_include_directories(larp PRIVATE "${larp_mods_generated}")

  target_link_options(larp PRIVATE /DELAYLOAD:winmm.dll /IGNORE:4199)
  target_link_libraries(larp PRIVATE delayimp)
endif()

if(TARGET larp_unit)
  target_sources(larp_unit PRIVATE tests/unit/apps/mods_test.cpp tests/unit/apps/host_name_test.cpp
    apps/larp/mods.cpp apps/larp/mods_text.cpp apps/larp/host_name.cpp)
endif()
