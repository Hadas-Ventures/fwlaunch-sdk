include(CTest)
find_package(OpenSSL 3 REQUIRED)

# With the part of the Zephyr port's name lookup over Thread that needs no OpenThread.
add_executable(core_test core_test.cc thread_names_test.cc enhanced_ack_test.cc
  "${pigweed_SOURCE_DIR}/pw_unit_test/simple_printing_event_handler.cc")
# The fake device throws to stop the SDK in the middle of its work.
# Set on the file, so that it comes after Pigweed's -fno-exceptions.
target_compile_options(core_test PRIVATE ${FWLAUNCH_WARNINGS})
set_source_files_properties(core_test.cc PROPERTIES COMPILE_OPTIONS -fexceptions)
target_include_directories(core_test PRIVATE
  "${FWLAUNCH_ROOT}/fwlaunch/src" "${FWLAUNCH_ROOT}/ports/zephyr")
target_link_libraries(core_test PRIVATE
  fwlaunch fwlaunch.device_proto.pwpb OpenSSL::Crypto pw_log pw_tokenizer
  pw_unit_test.light pw_unit_test.googletest_style_event_handler)
add_test(NAME core COMMAND core_test)

add_executable(c_api_test c_api_test.c)
target_link_libraries(c_api_test PRIVATE dusk_sdk)

# Keeps the template compiling.
add_library(template_port_test STATIC ../ports/template/port.cc)
target_compile_options(template_port_test PRIVATE ${FWLAUNCH_WARNINGS})
target_link_libraries(template_port_test PRIVATE fwlaunch)
