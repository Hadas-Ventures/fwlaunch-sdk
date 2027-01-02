# For Zephyr 4.5. See example/ for how to add the SDK to a project.
if(NOT CONFIG_FWLAUNCH)
  message(FATAL_ERROR "The zephyr port only builds inside a Zephyr project with CONFIG_FWLAUNCH=y")
endif()
string(LENGTH "${CONFIG_FWLAUNCH_HARDWARE}" _hardware_size)
if(NOT CONFIG_FWLAUNCH_HARDWARE MATCHES "^[a-z0-9][a-z0-9_.-]*$" OR _hardware_size GREATER 40)
  message(FATAL_ERROR "CONFIG_FWLAUNCH_HARDWARE is \"${CONFIG_FWLAUNCH_HARDWARE}\". Use 1 to 40 "
    "lower case letters, digits, dots, dashes and underscores, starting with a letter or digit")
endif()
add_library(fwlaunch.port STATIC connection.cc factory.cc port.cc storage.cc)
if(CONFIG_FWLAUNCH_OPENTHREAD)
  target_sources(fwlaunch.port PRIVATE thread.cc)
endif()
if(CONFIG_FWLAUNCH_ESP32_ENHANCED_ACK)
  # Zephyr links all of a library made this way, so it always replaces the driver's empty one.
  zephyr_library_named(fwlaunch_esp32_enhanced_ack)
  zephyr_library_sources(esp32_enhanced_ack.cc)
endif()
target_include_directories(fwlaunch.port PUBLIC public)
target_compile_options(fwlaunch.port PRIVATE ${FWLAUNCH_WARNINGS})
target_link_libraries(fwlaunch.port PUBLIC fwlaunch PRIVATE pw_tokenizer MCUBOOT_BOOTUTIL kernel)
add_dependencies(fwlaunch.port zephyr_generated_headers)
# Keeps the text of log tokens in the ELF file, outside the firmware.
if(NOT CONFIG_PIGWEED_TOKENIZER)  # With it, Pigweed does this.
  zephyr_linker_sources(SECTIONS "$ENV{PW_ROOT}/pw_tokenizer/pw_tokenizer_zephyr.ld")
endif()

# Zephyr makes the firmware's target itself, so this makes the files for `fwlaunch pack` too.
if(CONFIG_FWLAUNCH_REVISIONS)
  # What devices will read from the image. Comes from the VERSION file by default.
  string(REGEX MATCH "^[0-9]+\\.[0-9]+\\.[0-9]+" _version "${CONFIG_MCUBOOT_IMGTOOL_SIGN_VERSION}")
  if(_version STREQUAL "" OR _version STREQUAL "0.0.0")
    message(FATAL_ERROR "Add a VERSION file next to your firmware's CMakeLists.txt")
  endif()
  separate_arguments(_revisions UNIX_COMMAND "${CONFIG_FWLAUNCH_REVISIONS}")
  dt_nodelabel(_slot NODELABEL slot1_partition REQUIRED)
  dt_reg_size(_slot_bytes PATH "${_slot}")
  math(EXPR _slot_bytes "${_slot_bytes} - ${CONFIG_FWLAUNCH_BOOTLOADER_BYTES}")
  set(_name "${CONFIG_KERNEL_BIN_NAME}")
  fwlaunch_firmware_files("${_name}"
    ELF "${ZEPHYR_BINARY_DIR}/${_name}.elf" OUT "${ZEPHYR_BINARY_DIR}"
    VERSION "${_version}" HARDWARE "${CONFIG_FWLAUNCH_HARDWARE}" REVISIONS ${_revisions}
    SLOT_BYTES "${_slot_bytes}" IMAGE "${ZEPHYR_BINARY_DIR}/${_name}.signed.bin"
    COMMANDS _commands)
  set_property(GLOBAL APPEND PROPERTY extra_post_build_commands ${_commands})
endif()
