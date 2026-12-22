cmake_minimum_required(VERSION 3.25)
set(CMAKE_POLICY_VERSION_MINIMUM 3.5 CACHE STRING "" FORCE)
project(navmesh-tools VERSION 0.1.0 LANGUAGES C CXX DESCRIPTION "LEGO Universe navmesh generator and editor")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(FetchContent)
FetchContent_Declare(lu_assets
    GIT_REPOSITORY https://github.com/LU-Rebuilt/lu-assets.git
    GIT_TAG main
)
FetchContent_MakeAvailable(lu_assets)

FetchContent_Declare(tool_common
    GIT_REPOSITORY https://github.com/LU-Rebuilt/tool-common.git
    GIT_TAG main
)
FetchContent_MakeAvailable(tool_common)

if(NOT TARGET SQLite::SQLite3)
    find_package(SQLite3 REQUIRED)
endif()

# The patch bounds the region-neighbour list in dtBuildTileCacheRegions, which
# v1.6.0 lets run past its 16 entries (heap corruption) on busy layers.
FetchContent_Declare(recastnavigation
    GIT_REPOSITORY https://github.com/recastnavigation/recastnavigation.git
    GIT_TAG v1.6.0
    # Windows would check the sources out with CRLF, and the LF patch would not apply.
    GIT_CONFIG core.autocrlf=false
    PATCH_COMMAND git apply --reverse --check ${CMAKE_CURRENT_SOURCE_DIR}/patches/recast-tilecache-region-neighbours.patch
                  || git apply ${CMAKE_CURRENT_SOURCE_DIR}/patches/recast-tilecache-region-neighbours.patch
)
set(RECASTNAVIGATION_DEMO OFF CACHE BOOL "" FORCE)
set(RECASTNAVIGATION_TESTS OFF CACHE BOOL "" FORCE)
set(RECASTNAVIGATION_EXAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(recastnavigation)

# Everything but the UI: zone geometry, Recast build, MSET I/O, stats.
add_library(navmesh_core STATIC
    src/zone_geometry.cpp src/zone_geometry.h
    src/recast_builder.cpp src/recast_builder.h
    src/mset_writer.cpp src/mset_writer.h
    src/cdclient_db.cpp src/cdclient_db.h
   
    src/navmesh_stats.cpp src/navmesh_stats.h
    src/zone_edits.cpp src/zone_edits.h
    src/tilecache_io.cpp src/tilecache_io.h
    src/footprints.cpp src/footprints.h
    # FastLZ (MIT), the TileCache layer compressor the Recast demo uses.
    ${recastnavigation_SOURCE_DIR}/RecastDemo/Contrib/fastlz/fastlz.c
)
target_include_directories(navmesh_core PUBLIC src ${recastnavigation_SOURCE_DIR}/RecastDemo/Contrib/fastlz)
target_link_libraries(navmesh_core PUBLIC
    lu_assets nlohmann_json::nlohmann_json SQLite::SQLite3 RecastNavigation::Recast RecastNavigation::Detour
    RecastNavigation::DetourTileCache
)

find_package(Threads REQUIRED)
target_link_libraries(navmesh_core PUBLIC Threads::Threads)

add_executable(navmesh_cli src/navmesh_cli.cpp)
target_link_libraries(navmesh_cli PRIVATE navmesh_core)

find_package(Qt6 REQUIRED COMPONENTS Widgets OpenGLWidgets)
find_package(OpenGL REQUIRED)
set(CMAKE_AUTOMOC ON)

add_executable(navmesh_editor
    src/navmesh_editor.cpp
    src/editor_window.cpp src/editor_window.h src/editor_help.cpp src/editor_help.h src/object_browser.cpp src/object_browser.h
    src/navmesh_gl_widget.cpp src/navmesh_gl_widget.h
)
target_link_libraries(navmesh_editor PRIVATE navmesh_core gl_viewport qt_common)
