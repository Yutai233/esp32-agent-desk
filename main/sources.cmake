# Shared portable sources for firmware, desktop preview, and host tests.
include("${CMAKE_CURRENT_LIST_DIR}/ui/sources.cmake")

set(BUDDY_DSH_MODEL_SOURCE "${CMAKE_CURRENT_LIST_DIR}/model/dsh_model.c")
set(BUDDY_HEADSET_MODEL_SOURCE "${CMAKE_CURRENT_LIST_DIR}/model/headset_model.c")
set(BUDDY_PC_MODEL_SOURCE "${CMAKE_CURRENT_LIST_DIR}/model/pc_model.c")
set(BUDDY_PC_HISTORY_SOURCE "${CMAKE_CURRENT_LIST_DIR}/model/pc_history.c")
set(BUDDY_MOCK_SOURCE "${CMAKE_CURRENT_LIST_DIR}/bridge/mock_source.c")
set(BUDDY_BRIDGE_PROTOCOL_SOURCE "${CMAKE_CURRENT_LIST_DIR}/bridge/bridge_protocol.c")
set(BUDDY_DEVICE_MODEL_SOURCE "${CMAKE_CURRENT_LIST_DIR}/device/device_model.c")
set(BUDDY_SHARED_SOURCES
    ${BUDDY_UI_SOURCES}
    "${BUDDY_DSH_MODEL_SOURCE}"
    "${BUDDY_PC_MODEL_SOURCE}"
    "${BUDDY_PC_HISTORY_SOURCE}"
    "${BUDDY_HEADSET_MODEL_SOURCE}"
    "${BUDDY_MOCK_SOURCE}"
    "${BUDDY_DEVICE_MODEL_SOURCE}"
)
set(BUDDY_MODULE_INCLUDE_DIRS
    "${BUDDY_UI_PRIVATE_INCLUDE_DIR}"
    "${BUDDY_UI_PRIVATE_INCLUDE_DIR}/fonts"
    "${CMAKE_CURRENT_LIST_DIR}/model"
    "${CMAKE_CURRENT_LIST_DIR}/bridge"
    "${CMAKE_CURRENT_LIST_DIR}/device"
)
