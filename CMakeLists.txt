cmake_minimum_required(VERSION 3.16)

set(IDF_TARGET esp32s3)
# The normal firmware includes USB and BLE. Explicit profiles can override this.
if(NOT DEFINED SDKCONFIG_DEFAULTS AND NOT DEFINED ENV{SDKCONFIG_DEFAULTS})
    set(SDKCONFIG_DEFAULTS "sdkconfig.defaults;sdkconfig.ble")
endif()
# Use a normal variable, not a forced cache entry: neither git describe nor a
# cached -DPROJECT_VER may turn a local build into a release.
set(_agent_desk_version "dev")
set(_agent_desk_release_version "$ENV{ESP32_AGENT_DESK_RELEASE_VERSION}")
if(NOT _agent_desk_release_version STREQUAL "")
    set(_version_part "(0|[1-9][0-9]?[0-9]?)")
    if(NOT _agent_desk_release_version MATCHES "^v${_version_part}\\.${_version_part}\\.${_version_part}$")
        message(FATAL_ERROR "ESP32_AGENT_DESK_RELEASE_VERSION must be vX.Y.Z (0–999 per component, no leading zeros)")
    endif()
    set(_local_finished "${CMAKE_CURRENT_SOURCE_DIR}/main/audio/assets/finished.local.pcm")
    if(EXISTS "${_local_finished}" OR IS_SYMLINK "${_local_finished}")
        message(FATAL_ERROR "Release builds must not include finished.local.pcm. Use a clean release checkout without this local-only audio.")
    endif()
    set(_agent_desk_version "${_agent_desk_release_version}")
endif()
set(PROJECT_VER "${_agent_desk_version}")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(ESP32_Agent_Desk)

idf_build_get_config(_audio_test_init_oom CONFIG_BUDDY_AUDIO_TEST_INIT_OOM)
if(NOT _agent_desk_release_version STREQUAL "" AND _audio_test_init_oom)
    message(FATAL_ERROR "Disable CONFIG_BUDDY_AUDIO_TEST_INIT_OOM for release builds.")
endif()

# ESP-IDF can otherwise override or omit the version in esp_app_desc_t.
# Reject conflicting options instead of changing the user's sdkconfig.
idf_build_get_config(_version_from_config CONFIG_APP_PROJECT_VER_FROM_CONFIG)
idf_build_get_config(_exclude_project_version CONFIG_APP_EXCLUDE_PROJECT_VER_VAR)
if(_version_from_config OR _exclude_project_version)
    message(FATAL_ERROR "Disable CONFIG_APP_PROJECT_VER_FROM_CONFIG and CONFIG_APP_EXCLUDE_PROJECT_VER_VAR to use the Agent Desk version stamp.")
endif()

# Build tools do not track environment changes. Refuse to reuse an artifact for
# the wrong mode/tag and let the user reconfigure without changing cache options.
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/agent_desk_version_check.cmake" CONTENT [=[
if(NOT "$ENV{ESP32_AGENT_DESK_RELEASE_VERSION}" STREQUAL "${configured}")
    message(FATAL_ERROR "ESP32_AGENT_DESK_RELEASE_VERSION changed since configure. Run idf.py reconfigure for this build directory, or use a separate build directory for the release.")
endif()
]=])
add_custom_target(agent_desk_version_check ALL
    COMMAND "${CMAKE_COMMAND}" "-Dconfigured=${_agent_desk_release_version}"
            -P "${CMAKE_CURRENT_BINARY_DIR}/agent_desk_version_check.cmake"
    VERBATIM)
add_dependencies(${CMAKE_PROJECT_NAME}.elf agent_desk_version_check)
