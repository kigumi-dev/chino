cmake_minimum_required(VERSION 3.10)

# xfangfang/borealis, branch wiliwili; other revisions may change the View ownership rules the shim relies on.
set(CHINO_BOREALIS_COMMIT 8eb473b0fe179c4987152b6748ab4365968d9b10)

if (NOT BOREALIS_DIR)
    message(FATAL_ERROR "set -DBOREALIS_DIR to a checkout of https://github.com/xfangfang/borealis at ${CHINO_BOREALIS_COMMIT}")
endif ()
if (NOT CHINO_KIGUMI_ARCHIVE)
    message(FATAL_ERROR "set -DCHINO_KIGUMI_ARCHIVE to the archive from `kigumi build --sys none` (desktop) or `--sys sdk` (console)")
endif ()

set(CHINO_APP_NAME "chino_app" CACHE STRING "executable and package name")
set(CHINO_APP_TITLE "chino" CACHE STRING "title shown by the system")
set(CHINO_APP_AUTHOR "chino" CACHE STRING "author shown by the system")
set(CHINO_SWITCH_TITLEID "" CACHE STRING "Switch title id; leave empty for a plain homebrew NRO")
set(CHINO_PSV_TITLEID "CHIN00002" CACHE STRING "PS Vita title id (9 characters)")

set(BOREALIS_LIBRARY ${BOREALIS_DIR}/library)
include(${BOREALIS_LIBRARY}/cmake/commonOption.cmake)
include(${BOREALIS_LIBRARY}/cmake/toolchain.cmake)

project(${CHINO_APP_NAME})
set(VERSION_MAJOR "0")
set(VERSION_MINOR "1")
set(VERSION_ALTER "0")
set(VERSION_BUILD "0")
set(PSN_TITLE_ID ${CHINO_PSV_TITLEID})
set(PSN_VERSION "01.00")
set(PROJECT_AUTHOR ${CHINO_APP_AUTHOR})
set(PROJECT_ICON ${BOREALIS_DIR}/resources/img/demo_icon.jpg)

add_subdirectory(${BOREALIS_LIBRARY} borealis)

find_package(Threads REQUIRED)

set(CHINO_RESOURCES ${CMAKE_BINARY_DIR}/resources)
add_custom_target(${PROJECT_NAME}.data
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CHINO_RESOURCES}/img
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${BOREALIS_DIR}/resources/font ${CHINO_RESOURCES}/font
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${BOREALIS_DIR}/resources/i18n ${CHINO_RESOURCES}/i18n
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${BOREALIS_DIR}/resources/material ${CHINO_RESOURCES}/material
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${BOREALIS_DIR}/resources/img/sys ${CHINO_RESOURCES}/img/sys
)

set(MAIN_SRC ${CMAKE_CURRENT_LIST_DIR}/brls_shim.cpp ${CMAKE_CURRENT_LIST_DIR}/brls_main.cpp)
if (PLATFORM_SWITCH)
    list(APPEND MAIN_SRC ${BOREALIS_LIBRARY}/lib/platforms/switch/switch_wrapper.c)
elseif (PLATFORM_PSV)
    add_definitions(-D__psp2__ -D__PSV__)
endif ()

program_target(${PROJECT_NAME} "${MAIN_SRC}")
set_target_properties(${PROJECT_NAME} PROPERTIES CXX_STANDARD 17)
target_link_libraries(${PROJECT_NAME} PRIVATE borealis ${CHINO_KIGUMI_ARCHIVE} ${CMAKE_THREAD_LIBS_INIT})
add_dependencies(${PROJECT_NAME} ${PROJECT_NAME}.data)

if (PLATFORM_SWITCH)
    set(CHINO_NACP_TITLEID)
    if (CHINO_SWITCH_TITLEID)
        set(CHINO_NACP_TITLEID --titleid=${CHINO_SWITCH_TITLEID})
    endif ()
    add_custom_target(${PROJECT_NAME}.nro ALL DEPENDS ${PROJECT_NAME}
        COMMAND ${NX_NACPTOOL_EXE} --create "${CHINO_APP_TITLE}" "${PROJECT_AUTHOR}" "${VERSION_MAJOR}.${VERSION_MINOR}.${VERSION_ALTER}" ${PROJECT_NAME}.nacp ${CHINO_NACP_TITLEID}
        COMMAND ${CMAKE_COMMAND} -E remove_directory ${CHINO_RESOURCES}/font
        COMMAND ${NX_ELF2NRO_EXE} ${PROJECT_NAME}.elf ${PROJECT_NAME}.nro --icon=${PROJECT_ICON} --nacp=${PROJECT_NAME}.nacp --romfsdir=${CHINO_RESOURCES}
    )
elseif (PLATFORM_PSV)
    set(VITA_MKSFOEX_FLAGS "${VITA_MKSFOEX_FLAGS} -d ATTRIBUTE2=12")
    vita_create_self(${PROJECT_NAME}.self ${PROJECT_NAME} UNSAFE)
    vita_create_vpk(${PROJECT_NAME}.vpk ${PSN_TITLE_ID} ${PROJECT_NAME}.self
        VERSION ${PSN_VERSION}
        NAME ${CHINO_APP_TITLE}
        FILE ${BOREALIS_DIR}/psv/sce_sys sce_sys
        FILE ${CHINO_RESOURCES} resources
    )
endif ()
