# Generated from your service description. Do not edit.
fwlaunch_proto_library(dusk_proto
  SOURCES dusk.proto
  INPUTS dusk.options
  DEPS fwlaunch.options_proto)

add_library(dusk_sdk STATIC dusk.fwlaunch.cc)
target_include_directories(dusk_sdk PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(dusk_sdk PUBLIC fwlaunch dusk_proto.nanopb_rpc)
# The core reads the flag table defined here.
target_link_libraries(fwlaunch INTERFACE dusk_sdk)
