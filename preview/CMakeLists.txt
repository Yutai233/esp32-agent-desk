cmake_minimum_required(VERSION 3.20)
project(buddy_preview C)

if(NOT EXISTS "${LVGL_SOURCE_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "Set LVGL_SOURCE_DIR to the locked LVGL source directory")
endif()
if(NOT EXISTS "${SDL2_SDK}/bin/SDL2.dll" OR NOT EXISTS "${SDL2_SDK}/lib/libSDL2.dll.a")
    message(FATAL_ERROR "Set SDL2_SDK to the SDL2 x86_64-w64-mingw32 development directory")
endif()
add_library(buddy_sdl2 SHARED IMPORTED)
set_target_properties(buddy_sdl2 PROPERTIES
    IMPORTED_LOCATION "${SDL2_SDK}/bin/SDL2.dll"
    IMPORTED_IMPLIB "${SDL2_SDK}/lib/libSDL2.dll.a"
    INTERFACE_INCLUDE_DIRECTORIES "${SDL2_SDK}/include")

set(LV_CONF_SKIP ON CACHE BOOL "")
set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "")
set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "")
set(CONFIG_LV_USE_THORVG_INTERNAL OFF CACHE BOOL "")
set(CONFIG_LV_USE_THORVG OFF CACHE BOOL "")
set(LV_FETCH_DEPENDENCIES OFF CACHE BOOL "")
add_subdirectory("${LVGL_SOURCE_DIR}" lvgl)
target_compile_definitions(lvgl PUBLIC LV_USE_SDL=1 LV_COLOR_FORMAT_DEFAULT=LV_COLOR_FORMAT_RGB565
                           LV_SDL_DIRECT_EXIT=0 LV_USE_STDLIB_MALLOC=LV_STDLIB_CLIB)
target_link_libraries(lvgl PUBLIC buddy_sdl2)
if(MINGW)
    # LVGL 9.6.0's SDL backend uses _aligned_malloc/_aligned_free without <malloc.h>.
    set_property(SOURCE "${LVGL_SOURCE_DIR}/src/drivers/sdl/lv_sdl_sw.c" TARGET_DIRECTORY lvgl
                 APPEND PROPERTY COMPILE_OPTIONS -include malloc.h)
endif()

set(BUDDY_PROJECT_SOURCE "${CMAKE_CURRENT_LIST_DIR}/.." CACHE PATH "ESP32 Agent Desk firmware project directory")
set(FW "${BUDDY_PROJECT_SOURCE}/main")
# ESP board and device services are replaced by the SDL/simulated implementations.
set(manifest "${FW}/sources.cmake")
if(EXISTS "${manifest}")
    include("${manifest}")
    set(buddy_preview_sources ${BUDDY_SHARED_SOURCES})
    set(buddy_preview_includes ${BUDDY_MODULE_INCLUDE_DIRS})
else()
    # BUDDY_PROJECT_SOURCE can also select an older firmware checkout.
    set(manifest "${FW}/ui/sources.cmake")
    if(EXISTS "${manifest}")
        include("${manifest}")
        if(NOT BUDDY_UI_SOURCES)
            message(FATAL_ERROR "No BUDDY_UI_SOURCES in ${manifest}")
        endif()
        set(buddy_preview_includes "${BUDDY_UI_PRIVATE_INCLUDE_DIR}")
    elseif(NOT IS_DIRECTORY "${FW}/ui" AND EXISTS "${FW}/ui.c")
        set(BUDDY_UI_SOURCES "${FW}/ui.c")
        set(buddy_preview_includes "")
    else()
        message(FATAL_ERROR "UI source manifest not found: ${manifest}")
    endif()
    set(buddy_preview_sources ${BUDDY_UI_SOURCES} "${FW}/dsh_model.c"
        "${FW}/mock_source.c" "${FW}/pixel_font.c" "${FW}/device_model.c")
endif()
foreach(source IN LISTS buddy_preview_sources)
    if(NOT EXISTS "${source}")
        message(FATAL_ERROR "Preview source not found: ${source}. Check ${manifest} and the selected project.")
    endif()
endforeach()
option(BUDDY_PREVIEW_QUICK "Use 5 s standby / 10 s display-off for preview" OFF)
add_executable(buddy_preview preview.c ${buddy_preview_sources})
target_compile_definitions(buddy_preview PRIVATE SDL_MAIN_HANDLED
                           $<$<NOT:$<BOOL:${BUDDY_PREVIEW_QUICK}>>:BUDDY_HOST_REAL_TIMING>)
target_include_directories(buddy_preview PRIVATE "${FW}" ${buddy_preview_includes}
                           "${CMAKE_CURRENT_LIST_DIR}/../tests/ui_host/stubs")
target_link_libraries(buddy_preview PRIVATE lvgl::lvgl)
