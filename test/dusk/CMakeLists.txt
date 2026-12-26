add_executable(dusk_device main.cc)
target_compile_options(dusk_device PRIVATE ${FWLAUNCH_WARNINGS})
target_link_libraries(dusk_device PRIVATE dusk_sdk pw_log pw_assert.check pw_status)
fwlaunch_firmware(dusk_device
  VERSION 2.1.0 HARDWARE esp32c6 REVISIONS B SLOT_BYTES 16777216)
