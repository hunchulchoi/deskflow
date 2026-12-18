# SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
# SPDX-License-Identifier: MIT

if(WIN32)
  set(extra_libs version)
endif()

create_test(
  NAME TailscaleSocketTests
  DEPENDS deskflow_tailscale_core
  LIBS net base arch mt io common ${extra_libs}
  SOURCE TailscaleSocketTests.cpp
  WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/src/lib/tailscale"
)
