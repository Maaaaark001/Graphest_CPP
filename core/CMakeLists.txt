cmake_minimum_required(VERSION 3.20)
project(graphest_core VERSION 0.3.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# MSYS2 UCRT64 math libraries. FLINT/OpenBLAS are kept in third_party/msys2_local
# so the system MSYS2 installation does not need to be upgraded.
# FLINT is the pinned upstream snapshot (3.7.0-dev, includes inverse incomplete
# gamma/beta); the rest (GMP/MPFR/OpenBLAS/zlib) comes from msys2_local.
set(MSYS_UCRT "C:/msys64/ucrt64")
set(MSYS2_LOCAL "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/msys2_local/ucrt64")
set(FLINT_LOCAL "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/flint-e04444e/install")

include_directories(
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/src
  ${FLINT_LOCAL}/include
  ${MSYS2_LOCAL}/include
  ${MSYS_UCRT}/include
)
link_directories(${FLINT_LOCAL}/lib ${MSYS2_LOCAL}/lib ${MSYS_UCRT}/lib)

set(CORE_SOURCES
  src/parser.cpp
  src/image.cpp
  src/eval.cpp
  src/render.cpp
  src/api.cpp
)

add_library(graphest_core SHARED ${CORE_SOURCES})
target_compile_definitions(graphest_core PRIVATE GRAPHEST_CORE_BUILD)
target_compile_options(graphest_core PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(graphest_core PRIVATE flint openblas gmp mpfr z)
set_target_properties(graphest_core PROPERTIES PREFIX "" OUTPUT_NAME "graphest_core")

add_executable(graphest-core src/main.cpp)
target_compile_options(graphest-core PRIVATE -O2 -Wall -Wextra)
target_link_libraries(graphest-core PRIVATE graphest_core)


# Stage runtime DLLs next to the shared library and CLI so they run without PATH
# tweaks. All files live in third_party/msys2_local/ucrt64/bin so the output
# directory is self-contained and the Python backend can load the DLL directly.
set(RUNTIME_DLLS
  "${FLINT_LOCAL}/bin/libflint-25.dll"
  "${MSYS2_LOCAL}/bin/libopenblas.dll"
  "${MSYS2_LOCAL}/bin/libgfortran-5.dll"
  "${MSYS2_LOCAL}/bin/libquadmath-0.dll"
  "${MSYS2_LOCAL}/bin/libgcc_s_seh-1.dll"
  "${MSYS2_LOCAL}/bin/libstdc++-6.dll"
  "${MSYS2_LOCAL}/bin/zlib1.dll"
  "${MSYS2_LOCAL}/bin/libgmp-10.dll"
  "${MSYS2_LOCAL}/bin/libmpfr-6.dll"
  "${MSYS2_LOCAL}/bin/libgomp-1.dll"
  "${MSYS2_LOCAL}/bin/libwinpthread-1.dll"
)
add_custom_command(TARGET graphest_core POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    ${RUNTIME_DLLS}
    "$<TARGET_FILE_DIR:graphest_core>"
  VERBATIM
)
add_custom_command(TARGET graphest-core POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    ${RUNTIME_DLLS}
    "$<TARGET_FILE_DIR:graphest-core>"
  VERBATIM
)
