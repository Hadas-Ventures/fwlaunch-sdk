# Generated from your service description. Do not edit.
fwlaunch_proto_library(test_board_proto
  SOURCES test_board.proto
  INPUTS test_board.options
  DEPS fwlaunch.options_proto)

add_library(test_board_sdk STATIC test_board.fwlaunch.cc)
target_include_directories(test_board_sdk PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(test_board_sdk PUBLIC fwlaunch test_board_proto.nanopb_rpc)
# The core reads the flag table defined here.
target_link_libraries(fwlaunch INTERFACE test_board_sdk)
