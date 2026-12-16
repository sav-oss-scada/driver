cmake_minimum_required(VERSION 3.20)

# The zlib, lua and toluapp submodules still carry pre-3.5
# cmake_minimum_required() lines. Keep them configurable with CMake >= 4.
# The variable is ignored by older CMake versions.
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)

set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POLICY_DEFAULT_CMP0048 NEW)

project(easy_drv VERSION 2022.09.27.0)

set(CMAKE_CXX_STANDARD 11)

set(COMMON_DIR
        ${CMAKE_CURRENT_SOURCE_DIR}/common)

set(DRIVER_DIR
        ${CMAKE_CURRENT_SOURCE_DIR}/drivers/easy_drv)

set(ZLIB_DIR
        ${CMAKE_CURRENT_SOURCE_DIR}/zlib)

set(LUA_DIR
        ${CMAKE_CURRENT_SOURCE_DIR}/lua)
set(LUA_SRC_DIR
        ${CMAKE_CURRENT_SOURCE_DIR}/lua/src)

set(TO_LUA_DIR
        ${CMAKE_CURRENT_SOURCE_DIR}/toluapp)

set(GENERAL_INCLUDES
        $<BUILD_INTERFACE:${COMMON_DIR}/win_util>
        $<BUILD_INTERFACE:${COMMON_DIR}/WTL>
        $<BUILD_INTERFACE:${COMMON_DIR}/WTL/list_control>
        $<BUILD_INTERFACE:${COMMON_DIR}/QuickLZ>
        $<BUILD_INTERFACE:${DRIVER_DIR}>
        $<BUILD_INTERFACE:${DRIVER_DIR}/easy_drv_vc>
        $<BUILD_INTERFACE:${ZLIB_DIR}>
        $<BUILD_INTERFACE:${CMAKE_BINARY_DIR}/zlib>
        $<BUILD_INTERFACE:${CMAKE_BINARY_DIR}/lua>
        $<BUILD_INTERFACE:${COMMON_DIR}/PAC-driver>
        $<BUILD_INTERFACE:${LUA_SRC_DIR}>
        $<BUILD_INTERFACE:${TO_LUA_DIR}/include>)

add_subdirectory(${ZLIB_DIR} EXCLUDE_FROM_ALL)
add_subdirectory(${LUA_DIR} EXCLUDE_FROM_ALL)
# toluapp resolves Lua through find_package(); feed it the submodule
# sources and the luaconf.h configured in the build tree.
if(NOT LUA_INCLUDE_DIR)
    set(LUA_INCLUDE_DIR "${LUA_SRC_DIR};${CMAKE_BINARY_DIR}/lua"
            CACHE PATH "Lua include directories")
endif()
if(NOT LUA_LIBRARIES)
    set(LUA_LIBRARIES "liblua_static" CACHE STRING "Lua libraries")
endif()
add_subdirectory(${TO_LUA_DIR} EXCLUDE_FROM_ALL)

file(GLOB SRC_FILES
        ${DRIVER_DIR}/*.cpp
        ${DRIVER_DIR}/easy_drv_vc/*.cpp
        ${COMMON_DIR}/win_util/*.cpp
        ${COMMON_DIR}/WTL/*.cpp
        ${COMMON_DIR}/WTL/list_control/*.cpp
        ${COMMON_DIR}/QuickLZ/*.c
        ${COMMON_DIR}/PAC-driver/errors.cpp)

# easy_drv.rc carries the DLL version resource (VS_VERSION_INFO) that used
# to be compiled only by the deleted Visual Studio project.
add_library(${PROJECT_NAME} SHARED ${SRC_FILES}
        ${DRIVER_DIR}/easy_drv_vc/dllmain.cpp
        ${DRIVER_DIR}/easy_drv_vc/easy_drv.rc)

target_compile_definitions(${PROJECT_NAME}
        PUBLIC DRIVER WIN_OS)
target_link_libraries(${PROJECT_NAME} PRIVATE liblua_static toluapp_lib_static zlibstatic)
if (WIN32)
    target_link_libraries(${PROJECT_NAME} PRIVATE ws2_32)
endif()
target_include_directories(${PROJECT_NAME} PUBLIC ${GENERAL_INCLUDES})

# The former VC pre-build step regenerated the Lua bindings of
# errors_manager.h with tolua++ (expected on PATH). The generated
# errors_lua.cpp is committed, so regeneration stays an explicit opt-in:
#     cmake --build build --target generate_errors_lua
find_program(TOLUA_PP NAMES tolua++ tolua)
if(TOLUA_PP)
    add_custom_target(generate_errors_lua
            COMMAND ${TOLUA_PP} -n PAC_dev
                    -o ${DRIVER_DIR}/errors_lua.cpp
                    ${DRIVER_DIR}/tolua++/pkg/errors.hh
            WORKING_DIRECTORY ${DRIVER_DIR}/easy_drv_vc
            COMMENT "Regenerating errors_lua.cpp with tolua++")
else()
    message(STATUS "tolua++ was not found: generate_errors_lua is unavailable")
endif()

# The former VC post-build step copied the built DLL to the Monitor
# drivers directory. Pass -DDRV_DEPLOY_DIR=<path> for the same behavior.
set(DRV_DEPLOY_DIR "" CACHE PATH
        "Optional directory to deploy the built driver DLL into")
if(DRV_DEPLOY_DIR)
    add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:${PROJECT_NAME}> ${DRV_DEPLOY_DIR})
endif()

# The log window switch is read from easy_drv.ini located next to the
# loaded DLL, so put the template into the build output (issue #12).
add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${DRIVER_DIR}/easy_drv.ini $<TARGET_FILE_DIR:${PROJECT_NAME}>)
