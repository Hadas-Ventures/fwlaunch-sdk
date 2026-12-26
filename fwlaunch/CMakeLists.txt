# The portable core. It may not include any chip, OS or TLS header; test.sh checks.

# Our pw_rpc settings: all calls run on the SDK's one thread, so no lock is needed.
add_library(fwlaunch.pigweed_config INTERFACE)
target_compile_definitions(fwlaunch.pigweed_config INTERFACE
  PW_RPC_USE_GLOBAL_MUTEX=0
  PW_RPC_YIELD_MODE=PW_RPC_YIELD_MODE_BUSY_LOOP)

# Log text is only the message. Pigweed would add the module and file to it, but
# the module already travels next to the message.
add_library(fwlaunch.log_config INTERFACE)
target_compile_options(fwlaunch.log_config INTERFACE
  "-DPW_LOG_TOKENIZED_FORMAT_STRING(module, message)=message")

fwlaunch_proto_library(fwlaunch.options_proto
  SOURCES "${FWLAUNCH_ROOT}/proto/fwlaunch/options.proto"
  INPUTS "${FWLAUNCH_ROOT}/proto/fwlaunch/options.options"
  STRIP_PREFIX "${FWLAUNCH_ROOT}/proto")

# Messages between a device and the platform. A copy, so that a downloaded SDK
# is complete. test.sh checks that it matches the platform's.
fwlaunch_proto_library(fwlaunch.device_proto
  SOURCES "${FWLAUNCH_ROOT}/proto/device/v1/device.proto"
  STRIP_PREFIX "${FWLAUNCH_ROOT}/proto")

add_library(fwlaunch STATIC
  src/api.cc
  src/core.cc
  src/download.cc
  src/manifest.cc
  src/record_queue.cc
  src/session.cc
  src/updater.cc)
target_include_directories(fwlaunch PUBLIC public PRIVATE src)
target_compile_features(fwlaunch PUBLIC cxx_std_20)
target_compile_options(fwlaunch PRIVATE ${FWLAUNCH_WARNINGS})
target_link_libraries(fwlaunch
  PUBLIC pw_assert.check pw_bytes pw_log pw_result pw_rpc.server pw_rpc.nanopb.server_api
         pw_span pw_status protobuf-nanopb
  PRIVATE fwlaunch.coremqtt fwlaunch.device_proto.pwpb pw_log_tokenized.handler.facade pw_protobuf
          pw_tokenizer)

# Pigweed sends logs to the library with this name.
add_library(fwlaunch.log_handler STATIC src/log_handler.cc)
target_compile_options(fwlaunch.log_handler PRIVATE ${FWLAUNCH_WARNINGS})
target_include_directories(fwlaunch.log_handler PRIVATE src)
target_link_libraries(fwlaunch.log_handler PUBLIC pw_log_tokenized.handler.facade PRIVATE fwlaunch)
