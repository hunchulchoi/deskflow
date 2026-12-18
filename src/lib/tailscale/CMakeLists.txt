# SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
# SPDX-License-Identifier: MIT

find_program(GO_EXECUTABLE go REQUIRED)

set(TSNET_GO_DIR "${CMAKE_CURRENT_SOURCE_DIR}/go")
set(TSNET_OUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/tsnet_out")
file(MAKE_DIRECTORY "${TSNET_OUT_DIR}")

if(APPLE)
  set(TSNET_LIB_NAME "libdeskflow_tsnet.dylib")
elseif(WIN32)
  set(TSNET_LIB_NAME "deskflow_tsnet.dll")
else()
  set(TSNET_LIB_NAME "libdeskflow_tsnet.so")
endif()

set(TSNET_LIB_PATH "${TSNET_OUT_DIR}/${TSNET_LIB_NAME}")
set(TSNET_HEADER_PATH "${TSNET_OUT_DIR}/libdeskflow_tsnet.h")

set(TSNET_GO_SOURCES
  "${TSNET_GO_DIR}/go.mod"
  "${TSNET_GO_DIR}/go.sum"
  "${TSNET_GO_DIR}/handles.go"
  "${TSNET_GO_DIR}/node.go"
  "${TSNET_GO_DIR}/bridge.go"
)

if(APPLE)
  add_custom_command(
    OUTPUT "${TSNET_LIB_PATH}" "${TSNET_HEADER_PATH}"
    COMMAND ${CMAKE_COMMAND} -E env CGO_ENABLED=1 ${GO_EXECUTABLE} build -buildmode=c-shared -o "${TSNET_LIB_PATH}" .
    COMMAND install_name_tool -id "@rpath/${TSNET_LIB_NAME}" "${TSNET_LIB_PATH}"
    WORKING_DIRECTORY "${TSNET_GO_DIR}"
    DEPENDS ${TSNET_GO_SOURCES}
    COMMENT "Building Go tsnet c-shared library (${TSNET_LIB_NAME})"
  )
elseif(WIN32)
  set(TSNET_DEF_PATH "${TSNET_GO_DIR}/deskflow_tsnet.def")
  set(TSNET_IMPLIB_PATH "${TSNET_OUT_DIR}/deskflow_tsnet.lib")
  if(MSVC)
    find_program(MSVC_LIB_TOOL lib REQUIRED)
    add_custom_command(
      OUTPUT "${TSNET_LIB_PATH}" "${TSNET_HEADER_PATH}" "${TSNET_IMPLIB_PATH}"
      COMMAND ${CMAKE_COMMAND} -E env CGO_ENABLED=1 ${GO_EXECUTABLE} build -buildmode=c-shared -o "${TSNET_LIB_PATH}" .
      COMMAND ${CMAKE_COMMAND} -E copy_if_different "${TSNET_OUT_DIR}/deskflow_tsnet.h" "${TSNET_HEADER_PATH}"
      COMMAND ${MSVC_LIB_TOOL} /nologo /def:"${TSNET_DEF_PATH}" /out:"${TSNET_IMPLIB_PATH}" /machine:${BUILD_ARCHITECTURE}
      WORKING_DIRECTORY "${TSNET_GO_DIR}"
      DEPENDS ${TSNET_GO_SOURCES} "${TSNET_DEF_PATH}"
      COMMENT "Building Go tsnet c-shared DLL and MSVC import lib (${TSNET_LIB_NAME})"
    )
  else()
    add_custom_command(
      OUTPUT "${TSNET_LIB_PATH}" "${TSNET_HEADER_PATH}"
      COMMAND ${CMAKE_COMMAND} -E env CGO_ENABLED=1 ${GO_EXECUTABLE} build -buildmode=c-shared -o "${TSNET_LIB_PATH}" .
      COMMAND ${CMAKE_COMMAND} -E copy_if_different "${TSNET_OUT_DIR}/deskflow_tsnet.h" "${TSNET_HEADER_PATH}"
      WORKING_DIRECTORY "${TSNET_GO_DIR}"
      DEPENDS ${TSNET_GO_SOURCES}
      COMMENT "Building Go tsnet c-shared DLL (${TSNET_LIB_NAME})"
    )
  endif()
else()
  add_custom_command(
    OUTPUT "${TSNET_LIB_PATH}" "${TSNET_HEADER_PATH}"
    COMMAND ${CMAKE_COMMAND} -E env CGO_ENABLED=1 ${GO_EXECUTABLE} build -buildmode=c-shared -o "${TSNET_LIB_PATH}" .
    WORKING_DIRECTORY "${TSNET_GO_DIR}"
    DEPENDS ${TSNET_GO_SOURCES}
    COMMENT "Building Go tsnet c-shared library (${TSNET_LIB_NAME})"
  )
endif()

if(WIN32 AND MSVC)
  add_custom_target(deskflow_tsnet_go DEPENDS "${TSNET_LIB_PATH}" "${TSNET_HEADER_PATH}" "${TSNET_IMPLIB_PATH}")
else()
  add_custom_target(deskflow_tsnet_go DEPENDS "${TSNET_LIB_PATH}" "${TSNET_HEADER_PATH}")
endif()

add_library(deskflow_tsnet_shared SHARED IMPORTED GLOBAL)
add_dependencies(deskflow_tsnet_shared deskflow_tsnet_go)
set_target_properties(deskflow_tsnet_shared PROPERTIES
  IMPORTED_LOCATION "${TSNET_LIB_PATH}"
)
if(WIN32 AND MSVC)
  set_target_properties(deskflow_tsnet_shared PROPERTIES
    IMPORTED_IMPLIB "${TSNET_IMPLIB_PATH}"
  )
endif()

# Pure C++ socket/node logic (linkable without Go runtime in unit tests)
add_library(deskflow_tailscale_core STATIC
  ITailscaleTransport.h
  TailscaleNode.h
  TailscaleNode.cpp
  TailscaleListenSocket.h
  TailscaleListenSocket.cpp
  TailscaleDataSocket.h
  TailscaleDataSocket.cpp
  TailscaleSocketFactory.h
  TailscaleSocketFactory.cpp
)

target_link_libraries(deskflow_tailscale_core
  PUBLIC
    net
    base
    io
    mt
    common
)

# Full Tailscale library including CGO bridge
add_library(deskflow_tailscale STATIC
  CgoTailscaleTransport.h
  CgoTailscaleTransport.cpp
)

add_dependencies(deskflow_tailscale deskflow_tsnet_go)
target_include_directories(deskflow_tailscale PRIVATE "${TSNET_OUT_DIR}")
target_link_libraries(deskflow_tailscale
  PUBLIC
    deskflow_tailscale_core
    deskflow_tsnet_shared
)

set(DESKFLOW_TSNET_LIB_PATH "${TSNET_LIB_PATH}" PARENT_SCOPE)
set(DESKFLOW_TSNET_LIB_NAME "${TSNET_LIB_NAME}" PARENT_SCOPE)
