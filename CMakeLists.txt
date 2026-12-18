cmake_minimum_required(VERSION 3.24.2)

project(usertcp CXX)

if(${CMAKE_GENERATOR} STREQUAL "Unix Makefiles")
  set(_make_parallel "${PROJECT_SOURCE_DIR}/scripts/make-parallel.sh")
  # 从 Windows/压缩包解出后可能丢失可执行位；此时回退到默认 make，
  # 避免构建时报 "permission denied"
  execute_process(COMMAND "${_make_parallel}" -v
                  RESULT_VARIABLE _make_parallel_rc
                  OUTPUT_QUIET ERROR_QUIET)
  if(_make_parallel_rc EQUAL 0)
    set(CMAKE_MAKE_PROGRAM "${_make_parallel}" CACHE STRING "" FORCE)
  else()
    message(STATUS "scripts/make-parallel.sh 不可执行，改用默认 make（可用 cmake --build <dir> -j 并行）")
  endif()
endif()

if(${PROJECT_SOURCE_DIR} STREQUAL ${CMAKE_BINARY_DIR})
  message(FATAL_ERROR "Project must be built outside its source directory, e.g. `cmake -B build`.")
endif()

include(etc/build_type.cmake)
include(etc/cflags.cmake)
include(etc/scanners.cmake)

include_directories("${PROJECT_SOURCE_DIR}/util")
include_directories("${PROJECT_SOURCE_DIR}/src")
include(CTest)

add_subdirectory("${PROJECT_SOURCE_DIR}/util")
add_subdirectory("${PROJECT_SOURCE_DIR}/src")
add_subdirectory("${PROJECT_SOURCE_DIR}/apps")
if(BUILD_TESTING)
  add_subdirectory("${PROJECT_SOURCE_DIR}/tests")
endif()

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
