# Add this folder to your firmware's build:
#
#   set(FWLAUNCH_PORT esp_idf)               # Or host, or the path of your own port.
#   add_subdirectory(dusk-sdk)
#   target_link_libraries(firmware PRIVATE dusk_sdk)
#
# Then add your product's generated code: fwlaunch_generated(generated)
#
# A Zephyr project adds it as a module instead, usually through its product's repository.
cmake_minimum_required(VERSION 3.25)
if(ZEPHYR_BASE AND NOT CONFIG_FWLAUNCH)
  return()
endif()
project(fwlaunch_sdk LANGUAGES C CXX)

set(FWLAUNCH_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
set(FWLAUNCH_ROOT_DIR "${FWLAUNCH_ROOT}" CACHE INTERNAL "For fwlaunch_firmware(), called from anywhere")
if(ZEPHYR_BASE)
  set(FWLAUNCH_PORT zephyr)
  # Zephyr gives its compiler options only to libraries that ask.
  link_libraries(zephyr_interface)
endif()
set(FWLAUNCH_PORT "host" CACHE STRING "A folder in ports/, or the path of your own port")
# Not PROJECT_IS_TOP_LEVEL, because ESP-IDF replaces project().
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  set(_top_level ON)
else()
  set(_top_level OFF)
endif()
option(FWLAUNCH_EXAMPLES "Build the pretend blind the tests use" ${_top_level})
option(FWLAUNCH_TESTS "Build the SDK's tests" ${_top_level})

if(_top_level)
  set(CMAKE_CXX_STANDARD 20)
  if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
  endif()
  set(FWLAUNCH_WARNINGS -Wall -Wextra -Wshadow -Werror)
endif()
# Log tokens include file names, so leave out where this copy happens to be.
add_compile_options("-fmacro-prefix-map=${FWLAUNCH_ROOT}/=" "-fmacro-prefix-map=${CMAKE_BINARY_DIR}/=")

include(cmake/third_party.cmake)
include(cmake/firmware.cmake)
add_subdirectory(fwlaunch)

if(IS_ABSOLUTE "${FWLAUNCH_PORT}")
  add_subdirectory("${FWLAUNCH_PORT}" "${CMAKE_CURRENT_BINARY_DIR}/port")
else()
  add_subdirectory("ports/${FWLAUNCH_PORT}")
endif()
target_link_libraries(fwlaunch INTERFACE fwlaunch.port)

# A downloaded SDK has its product's code in generated/. Apps add their own with
# fwlaunch_generated(), as a product's repository does.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/generated/CMakeLists.txt")
  fwlaunch_generated(generated)
  return()
endif()
# Built by itself, for this computer: the tests and the blind they run on.
if(FWLAUNCH_EXAMPLES OR FWLAUNCH_TESTS)
  fwlaunch_generated(test/dusk/generated)
endif()
if(FWLAUNCH_EXAMPLES)
  add_subdirectory(test/dusk)
endif()
if(FWLAUNCH_TESTS)
  add_subdirectory(test)
endif()
