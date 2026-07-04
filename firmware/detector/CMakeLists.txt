set(PUBLIC_HEADER_LIST
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    "${ROOT_DIR}/include/middleware/utils"
    "${ROOT_DIR}/middleware/utils"
)

set(SOURCES_LIST
    ${CMAKE_CURRENT_SOURCE_DIR}/src/ai_main.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/sle_fall_detector.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/sle_fall_server_adv.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/xgb_model.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/5050driver.c
)
set(LIBS
    PARENT_SCOPE
)
set(SOURCES "${SOURCES_LIST}" PARENT_SCOPE)
set(PUBLIC_HEADER "${PUBLIC_HEADER_LIST}" PARENT_SCOPE)
