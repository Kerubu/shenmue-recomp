# The player-facing launcher (docs/FRONTEND.md): an RmlUi window that opens before the game when a
# port executable starts with no arguments or with --launcher.
#
# Included from the root CMakeLists.txt when DREAMCOMP_FRONTEND is on and SDL3 is found. Nothing
# third-party is committed: FreeType and RmlUi are fetched at configure time at pinned tags, the
# fonts are downloaded and checked against their SHA-256. Licences: THIRD_PARTY_NOTICES.md.
#
# Defines:
#   dreamcomp_frontend           static library (launcher + RmlUi SDL3 backends)
#   DREAMCOMP_FRONTEND_FONTS_DIR the downloaded fonts and their licence files
# dreamcomp_add_port() links the library and copies frontend/ plus the fonts next to the exe.

# FreeType, RmlUi and the fonts lie in the package (DREAMCOMP_THIRD_PARTY); nothing is downloaded.
set(DREAMCOMP_THIRD_PARTY ${DREAMCOMP_ROOT}/../third-party CACHE PATH "FreeType, RmlUi and the fonts")

# Silences a third-party target's warnings (cl and clang-cl spell it /w, everything else -w).
if(MSVC OR CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
  set(DREAMCOMP_NO_WARNINGS /w)
else()
  set(DREAMCOMP_NO_WARNINGS -w)
endif()

set(DREAMCOMP_FREETYPE_TAG VER-2-14-3)
set(DREAMCOMP_RMLUI_TAG 6.3)

# Variables set inside a function stay local, so BUILD_SHARED_LIBS and the dependency options do
# not leak into the engine or the port.
function(_dreamcomp_fetch_frontend_deps)
  set(BUILD_SHARED_LIBS OFF)
  set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
  # Third-party code is not ours to fix: no warnings-as-errors, quiet warnings.
  set(CMAKE_COMPILE_WARNING_AS_ERROR OFF)

  # FreeType: only the TrueType path is needed (fonts are plain .ttf).
  set(FT_DISABLE_ZLIB ON)
  set(FT_DISABLE_BZIP2 ON)
  set(FT_DISABLE_PNG ON)
  set(FT_DISABLE_HARFBUZZ ON)
  set(FT_DISABLE_BROTLI ON)
  set(SKIP_INSTALL_ALL ON)
  add_subdirectory(${DREAMCOMP_THIRD_PARTY}/freetype ${CMAKE_BINARY_DIR}/freetype EXCLUDE_FROM_ALL)
  if(NOT TARGET Freetype::Freetype)
    add_library(Freetype::Freetype ALIAS freetype)
  endif()
  # RmlUi calls find_package(Freetype); the target above is what it actually checks for. Stop the
  # module from picking up some other FreeType installed on the machine.
  set(CMAKE_DISABLE_FIND_PACKAGE_Freetype TRUE)

  set(RMLUI_SAMPLES OFF)
  set(BUILD_TESTING OFF)
  set(RMLUI_FONT_ENGINE freetype)
  set(RMLUI_LUA_BINDINGS OFF)
  set(RMLUI_PRECOMPILED_HEADERS OFF)
  set(RMLUI_COMPILER_OPTIONS OFF)
  set(RMLUI_INSTALL_RUNTIME_DEPENDENCIES OFF)
  add_subdirectory(${DREAMCOMP_THIRD_PARTY}/rmlui ${CMAKE_BINARY_DIR}/rmlui EXCLUDE_FROM_ALL)
  # Third-party code: its warnings are not ours to act on, keep the build log readable.
  foreach(t freetype rmlui_core rmlui_debugger)
    if(TARGET ${t})
      target_compile_options(${t} PRIVATE ${DREAMCOMP_NO_WARNINGS})
    endif()
  endforeach()
  set(DREAMCOMP_RMLUI_SOURCE_DIR ${DREAMCOMP_THIRD_PARTY}/rmlui PARENT_SCOPE)
endfunction()
_dreamcomp_fetch_frontend_deps()

# Fonts (SIL OFL 1.1): Inter 4.1 and PromptFont 1.10, with their licences.
set(DREAMCOMP_FRONTEND_FONTS_DIR ${DREAMCOMP_THIRD_PARTY}/fonts CACHE INTERNAL "")

# Dear ImGui 1.93.1 (MIT, third_party/imgui, as published): a port's own settings page (src/frontend/recomp_menu.cpp). The page is drawn on the processor like
# the other overlays, so none of ImGui's backends is used, and it neither opens files nor talks to Windows.
set(_im ${DREAMCOMP_ROOT}/third_party/imgui)
set(_im_sources ${_im}/imgui.cpp ${_im}/imgui_draw.cpp ${_im}/imgui_tables.cpp ${_im}/imgui_widgets.cpp)
add_library(dreamcomp_imgui STATIC ${_im_sources})
target_include_directories(dreamcomp_imgui SYSTEM PUBLIC ${_im})
target_compile_definitions(dreamcomp_imgui PUBLIC IMGUI_DISABLE_WIN32_FUNCTIONS IMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS
  IMGUI_DISABLE_FILE_FUNCTIONS IMGUI_DISABLE_DEMO_WINDOWS IMGUI_DISABLE_DEBUG_TOOLS)
target_compile_features(dreamcomp_imgui PUBLIC cxx_std_20)
set_source_files_properties(${_im_sources} PROPERTIES COMPILE_OPTIONS "${DREAMCOMP_NO_WARNINGS}")

set(_be ${DREAMCOMP_RMLUI_SOURCE_DIR}/Backends)
add_library(dreamcomp_frontend STATIC
  ${DREAMCOMP_ROOT}/src/frontend/launcher.cpp
  ${DREAMCOMP_ROOT}/src/frontend/menu_ui.cpp
  ${DREAMCOMP_ROOT}/src/frontend/overlay.cpp
  ${DREAMCOMP_ROOT}/src/frontend/recomp_menu.cpp
  ${DREAMCOMP_ROOT}/src/frontend/marks.cpp
  ${DREAMCOMP_ROOT}/src/frontend/hud_editor.cpp
  ${DREAMCOMP_ROOT}/src/frontend/soft_render.cpp
  ${DREAMCOMP_ROOT}/src/frontend/launcher_model.cpp
  ${DREAMCOMP_ROOT}/src/frontend/sdl_image_shim.cpp
  ${DREAMCOMP_ROOT}/src/frontend/window_icon.cpp
  ${_be}/RmlUi_Platform_SDL.cpp
  ${_be}/RmlUi_Renderer_SDL.cpp)
target_include_directories(dreamcomp_frontend
  PUBLIC ${DREAMCOMP_ROOT}/include
  PRIVATE ${DREAMCOMP_ROOT}/src/frontend ${DREAMCOMP_ROOT}/src/frontend/shim ${_be})
target_compile_definitions(dreamcomp_frontend PRIVATE RMLUI_SDL_VERSION_MAJOR=3)
target_compile_features(dreamcomp_frontend PUBLIC cxx_std_20)
target_link_libraries(dreamcomp_frontend
  PUBLIC dream::runtime dream::translator dream::render dream::render_vk
  PRIVATE RmlUi::RmlUi SDL3::SDL3 dreamcomp_imgui)
# The backends are third-party code: keep the build log about our own.
set_source_files_properties(${_be}/RmlUi_Platform_SDL.cpp ${_be}/RmlUi_Renderer_SDL.cpp
  PROPERTIES COMPILE_OPTIONS "${DREAMCOMP_NO_WARNINGS}")
