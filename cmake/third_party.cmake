# Fetches third-party source at fixed versions and checks each download's hash.
include_guard(GLOBAL)
include(FetchContent)

FetchContent_Declare(pigweed
  URL https://codeload.github.com/google/pigweed/tar.gz/0930c2ecbfafb83cd678f449d78f27f4438336ea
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
FetchContent_MakeAvailable(pigweed nanopb coremqtt)

# --- Build tools --------------------------------------------------------------
# Pigweed and nanopb generate code with Python, and expect `protoc` and `python3`
# on the PATH. Give them a private set at fixed versions.
set(FWLAUNCH_TOOLS_DIR "${CMAKE_BINARY_DIR}/fwlaunch_tools" CACHE PATH "Python tools for code generation")
find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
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
# Applies to this directory and everything it adds.
set_property(DIRECTORY PROPERTY RULE_LAUNCH_CUSTOM
  "${CMAKE_COMMAND} -E env PATH=${FWLAUNCH_TOOLS_DIR}/bin:$ENV{PATH}")

# --- Pigweed ------------------------------------------------------------------
set(ENV{PW_ROOT} "${pigweed_SOURCE_DIR}")
set(pw_protobuf_compiler_PYTHON_OUT_DIR "${CMAKE_BINARY_DIR}/generated/pw_python")
set(dir_pw_third_party_nanopb "${nanopb_SOURCE_DIR}" CACHE PATH "" FORCE)
include("${pigweed_SOURCE_DIR}/pw_build/pigweed.cmake")
include("${pigweed_SOURCE_DIR}/pw_protobuf_compiler/proto.cmake")
foreach(_module pw_assert pw_log pw_log_tokenized pw_rpc)
  include("${pigweed_SOURCE_DIR}/${_module}/backend.cmake" OPTIONAL)
endforeach()

pw_set_backend(pw_log_BACKEND pw_log_tokenized)
pw_set_backend(pw_log_tokenized.handler_BACKEND fwlaunch.log_handler)
pw_set_backend(pw_assert.check_BACKEND pw_assert_log.check_backend)
pw_set_backend(pw_assert.assert_BACKEND pw_assert.assert_compatibility_backend)
pw_set_module_config(pw_rpc_CONFIG fwlaunch.pigweed_config)
pw_set_module_config(pw_log_tokenized_CONFIG fwlaunch.log_config)

add_library(protobuf-nanopb STATIC
  "${nanopb_SOURCE_DIR}/pb_common.c"
  "${nanopb_SOURCE_DIR}/pb_decode.c"
  "${nanopb_SOURCE_DIR}/pb_encode.c")
target_include_directories(protobuf-nanopb PUBLIC "${nanopb_SOURCE_DIR}")

add_subdirectory("${pigweed_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/pigweed" EXCLUDE_FROM_ALL SYSTEM)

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
