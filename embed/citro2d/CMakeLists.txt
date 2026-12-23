cmake_minimum_required(VERSION 3.13)

project(chino_citro_app C)

if (NOT CHINO_KIGUMI_ARCHIVE)
    message(FATAL_ERROR "set -DCHINO_KIGUMI_ARCHIVE to the archive from `kigumi build --target arm-3ds --sys sdk`")
endif ()

set(CHINO_APP_NAME "chino_app" CACHE STRING "executable and package name")
set(CHINO_APP_TITLE "chino" CACHE STRING "title shown by the HOME Menu")
set(CHINO_APP_DESCRIPTION "Made with chino" CACHE STRING "description shown by the HOME Menu")
set(CHINO_APP_AUTHOR "chino" CACHE STRING "author shown by the HOME Menu")
set(CHINO_APP_ICON "$ENV{DEVKITPRO}/libctru/default_icon.png" CACHE FILEPATH "48x48 PNG icon")

add_executable(${CHINO_APP_NAME} ${CMAKE_CURRENT_LIST_DIR}/citro_shim.c)
target_compile_options(${CHINO_APP_NAME} PRIVATE -O2 -Wall)
target_link_libraries(${CHINO_APP_NAME} PRIVATE ${CHINO_KIGUMI_ARCHIVE} citro2d citro3d ctru m)

ctr_generate_smdh(${CHINO_APP_NAME}.smdh
    NAME "${CHINO_APP_TITLE}"
    DESCRIPTION "${CHINO_APP_DESCRIPTION}"
    AUTHOR "${CHINO_APP_AUTHOR}"
    ICON "${CHINO_APP_ICON}"
)
ctr_create_3dsx(${CHINO_APP_NAME} SMDH ${CHINO_APP_NAME}.smdh)
