# Finds Pigweed, which your project must have, and fetches the small parts that it need not.
# Downloads have fixed versions, and each one's hash is checked.
include_guard(GLOBAL)
include(FetchContent)

# The Pigweed that this SDK is tested with. Only the SDK's own tests download it.
set(FWLAUNCH_TESTED_PIGWEED 0930c2ecbfafb83cd678f449d78f27f4438336ea)
FetchContent_Declare(pigweed
  URL https://codeload.github.com/google/pigweed/tar.gz/${FWLAUNCH_TESTED_PIGWEED}
  URL_HASH SHA256=c2b1cc39358da6d79d8663c1fa6fea694d6591b4182716dbb0535954dba54883
  DOWNLOAD_NAME pigweed.tar.gz
  SOURCE_SUBDIR do_not_add_automatically)
FetchContent_Declare(nanopb
  URL https://codeload.github.com/nanopb/nanopb/tar.gz/refs/tags/0.4.9.1
  URL_HASH SHA256=4575944a468718ef25f05eb01d994364650b581563089a9841986bb1e460eac3
  DOWNLOAD_NAME nanopb.tar.gz
  SOURCE_SUBDIR do_not_add_automatically)
FetchContent_Declare(coremqtt
  URL https://codeload.github.com/FreeRTOS/coreMQTT/tar.gz/refs/tags/v2.3.1
  URL_HASH SHA256=b8e95044e6ef8381610949b7fe546c5ddf4e52989ce9938209d5dd5f3371b5d7
  DOWNLOAD_NAME coremqtt.tar.gz
  SOURCE_SUBDIR do_not_add_automatically)
FetchContent_MakeAvailable(coremqtt)

# --- Pigweed ------------------------------------------------------------------
set(FWLAUNCH_PIGWEED_DIR "" CACHE PATH "Pigweed's source, if nothing else adds it to the build")
# True if the project added Pigweed itself, as Zephyr does with a module. Its settings then hold.
if(TARGET pw_rpc.server)
  set(_pigweed_added ON)
  set(_pigweed "$ENV{PW_ROOT}")
else()
  set(_pigweed_added OFF)
  if(FWLAUNCH_PIGWEED_DIR)
    set(_pigweed "${FWLAUNCH_PIGWEED_DIR}")
  elseif(_top_level)
    FetchContent_MakeAvailable(pigweed)
    set(_pigweed "${pigweed_SOURCE_DIR}")
  else()
    set(_pigweed "$ENV{PW_ROOT}")
  endif()
endif()
if(NOT EXISTS "${_pigweed}/pw_build/pigweed.cmake")
  message(FATAL_ERROR "The fwlaunch SDK needs Pigweed, and your project has none. Get it from "
    "https://github.com/google/pigweed (tested with commit ${FWLAUNCH_TESTED_PIGWEED}), and set "
    "FWLAUNCH_PIGWEED_DIR or the environment's PW_ROOT to its folder")
endif()

# --- Build tools --------------------------------------------------------------
# Pigweed and nanopb generate code with Python, and expect `protoc` and `python3` on the PATH,
# with Python packages that suit that protoc. A project that set Pigweed up has them. For those
# that use pigweed_defaults.cmake, make a private set at fixed versions.
if(NOT _pigweed_added)
  include("${CMAKE_CURRENT_LIST_DIR}/pigweed_defaults.cmake")
endif()
find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
if(FWLAUNCH_OWN_TOOLS)
  set(FWLAUNCH_TOOLS_DIR "${CMAKE_BINARY_DIR}/fwlaunch_tools" CACHE PATH "Python tools for code generation")
  file(SHA256 "${CMAKE_CURRENT_LIST_DIR}/requirements.txt" _requirements_hash)
  set(_stamp "${FWLAUNCH_TOOLS_DIR}/${_requirements_hash}.done")
  if(NOT EXISTS "${_stamp}")
    message(STATUS "Setting up code generation tools")
    execute_process(COMMAND "${Python3_EXECUTABLE}" -m venv "${FWLAUNCH_TOOLS_DIR}" COMMAND_ERROR_IS_FATAL ANY)
    execute_process(
      COMMAND "${FWLAUNCH_TOOLS_DIR}/bin/python3" -m pip install --quiet --disable-pip-version-check
              --only-binary :all: -r "${CMAKE_CURRENT_LIST_DIR}/requirements.txt"
      COMMAND_ERROR_IS_FATAL ANY)
    file(WRITE "${FWLAUNCH_TOOLS_DIR}/bin/protoc"
  "#!${FWLAUNCH_TOOLS_DIR}/bin/python3
import sys
from importlib.resources import files
from grpc_tools import protoc
sys.exit(protoc.main([*sys.argv, '-I' + str(files('grpc_tools') / '_proto')]))
")
    file(CHMOD "${FWLAUNCH_TOOLS_DIR}/bin/protoc" PERMISSIONS
      OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
    file(TOUCH "${_stamp}")
  endif()
  set(ENV{PW_PIGWEED_CIPD_INSTALL_DIR} "${FWLAUNCH_TOOLS_DIR}")
  # Applies to these folders and everything they add.
  set(_launch "${CMAKE_COMMAND} -E env PATH=${FWLAUNCH_TOOLS_DIR}/bin:$ENV{PATH}")
  set_property(DIRECTORY PROPERTY RULE_LAUNCH_CUSTOM "${_launch}")
  if(_pigweed_added)
    set_property(DIRECTORY "${_pigweed}" PROPERTY RULE_LAUNCH_CUSTOM "${_launch}")
  endif()
  set(FWLAUNCH_PYTHON "${FWLAUNCH_TOOLS_DIR}/bin/python3" CACHE INTERNAL "")
else()
  set(FWLAUNCH_PYTHON python3 CACHE INTERNAL "")
endif()

# --- Pigweed's libraries ------------------------------------------------------
if(NOT _pigweed_added)
  set(ENV{PW_ROOT} "${_pigweed}")
  FetchContent_MakeAvailable(nanopb)
  set(dir_pw_third_party_nanopb "${nanopb_SOURCE_DIR}" CACHE PATH "" FORCE)
endif()
include("${_pigweed}/pw_build/pigweed.cmake")
include("${_pigweed}/pw_protobuf_compiler/proto.cmake")
if(NOT TARGET protobuf-nanopb)
  if(CONFIG_NANOPB)
    add_library(protobuf-nanopb INTERFACE)  # Zephyr puts nanopb in every image itself.
  else()
    add_library(protobuf-nanopb STATIC
      "${dir_pw_third_party_nanopb}/pb_common.c"
      "${dir_pw_third_party_nanopb}/pb_decode.c"
      "${dir_pw_third_party_nanopb}/pb_encode.c")
    target_include_directories(protobuf-nanopb PUBLIC "${dir_pw_third_party_nanopb}")
  endif()
endif()
if(NOT _pigweed_added)
  add_subdirectory("${_pigweed}" "${CMAKE_BINARY_DIR}/pigweed" EXCLUDE_FROM_ALL SYSTEM)
endif()

# Declares a .proto library. Pigweed's own function does not order the steps that
# build the Python modules its code generators import.
function(fwlaunch_proto_library NAME)
  pw_proto_library("${NAME}" ${ARGN})
  foreach(_kind pwpb nanopb nanopb_rpc)
    add_dependencies("${NAME}._generate.${_kind}"
      pw_protobuf.codegen_protos.python
      pw_protobuf.common_proto.python
      pw_protobuf.status_proto.python
      pw_protobuf.field_options_proto.python)
  endforeach()
endfunction()

# --- coreMQTT -----------------------------------------------------------------
include("${coremqtt_SOURCE_DIR}/mqttFilePaths.cmake")
add_library(fwlaunch.coremqtt STATIC ${MQTT_SOURCES} ${MQTT_SERIALIZER_SOURCES})
target_include_directories(fwlaunch.coremqtt SYSTEM PUBLIC ${MQTT_INCLUDE_PUBLIC_DIRS})
target_compile_definitions(fwlaunch.coremqtt PUBLIC MQTT_DO_NOT_USE_CUSTOM_CONFIG)
