set(PUBLIC_HEADER_LIST
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/src/wifi
    ${CMAKE_CURRENT_SOURCE_DIR}/src/bsp
    "${ROOT_DIR}/include/middleware/utils"
    "${ROOT_DIR}/middleware/utils"
)

set(SOURCES_LIST
    ${CMAKE_CURRENT_SOURCE_DIR}/src/ai_main.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/sle_fall_collector.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/sle_fall_mqtt.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/wifi/wifi_connect.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/bsp/bsp.c
)
set(LIBS
    PARENT_SCOPE
)
set(SOURCES "${SOURCES_LIST}" PARENT_SCOPE)
set(PUBLIC_HEADER "${PUBLIC_HEADER_LIST}" PARENT_SCOPE)
