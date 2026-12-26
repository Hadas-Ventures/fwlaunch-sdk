# Writes the files `fwlaunch pack` needs next to a built firmware:
#
#   <target>.tokens.csv    the text behind the firmware's log tokens
#   <target>.symbols.txt   its function names and addresses, for crash reports
#   <target>.fwlaunch.json    what the firmware is and where its files are
#
# Paths in the last one are relative, so the build folder can move to another computer.
#
#   fwlaunch_firmware(firmware VERSION 2.1.0 HARDWARE esp32c6 REVISIONS B C
#                  SLOT_BYTES 1966080 IMAGE firmware.bin)
#
# IMAGE is the file devices download, if it is not the ELF itself.
function(fwlaunch_firmware TARGET)
  cmake_parse_arguments(PARSE_ARGV 1 arg "" "VERSION;HARDWARE;SLOT_BYTES;IMAGE" "REVISIONS")
  set(_elf "$<TARGET_FILE:${TARGET}>")
  if(NOT arg_IMAGE)
    set(arg_IMAGE "${_elf}")
  endif()
  string(REGEX REPLACE "\\.elf$" "" _name "${TARGET}")
  fwlaunch_firmware_files("${_name}" ELF "${_elf}" OUT "${CMAKE_CURRENT_BINARY_DIR}"
    VERSION "${arg_VERSION}" HARDWARE "${arg_HARDWARE}" REVISIONS ${arg_REVISIONS}
    SLOT_BYTES "${arg_SLOT_BYTES}" IMAGE "${arg_IMAGE}" COMMANDS _commands)
  add_custom_command(TARGET ${TARGET} POST_BUILD ${_commands} VERBATIM)
endfunction()

# The same for a build system that does not give us its target. Sets COMMANDS to what
# must run after each build.
function(fwlaunch_firmware_files NAME)
  cmake_parse_arguments(PARSE_ARGV 1 arg ""
    "ELF;OUT;VERSION;HARDWARE;SLOT_BYTES;IMAGE;COMMANDS" "REVISIONS")
  foreach(_name VERSION HARDWARE REVISIONS SLOT_BYTES)
    if(NOT arg_${_name})
      message(FATAL_ERROR "fwlaunch_firmware needs ${_name}")
    endif()
  endforeach()
  set(_out "${arg_OUT}")
  set(_tokens "${_out}/${NAME}.tokens.csv")
  set(_image "$<PATH:RELATIVE_PATH,$<PATH:ABSOLUTE_PATH,${arg_IMAGE},${_out}>,${_out}>")
  list(JOIN arg_REVISIONS "\", \"" _revisions)
  file(GENERATE OUTPUT "${_out}/${NAME}.fwlaunch.json" CONTENT
"{
  \"version\": \"${arg_VERSION}\",
  \"hardware\": \"${arg_HARDWARE}\",
  \"revisions\": [\"${_revisions}\"],
  \"slotBytes\": ${arg_SLOT_BYTES},
  \"image\": \"${_image}\",
  \"symbols\": \"${NAME}.symbols.txt\",
  \"tokens\": \"${NAME}.tokens.csv\"
}
")
  set(${arg_COMMANDS}
    COMMAND "${CMAKE_COMMAND}" -E env "PYTHONPATH=$ENV{PW_ROOT}/pw_tokenizer/py"
            "${FWLAUNCH_TOOLS_DIR}/bin/python3" -W ignore -m pw_tokenizer.database
            create --force --database "${_tokens}" "${arg_ELF}"
    COMMAND "${CMAKE_COMMAND}" "-DTOKENS=${_tokens}" "-DELF=${arg_ELF}"
            -P "${FWLAUNCH_ROOT_DIR}/cmake/check_tokens.cmake"
    COMMAND "${CMAKE_COMMAND}" "-DNM=${CMAKE_NM}" "-DELF=${arg_ELF}"
            "-DOUT=${_out}/${NAME}.symbols.txt"
            -P "${FWLAUNCH_ROOT_DIR}/cmake/write_symbols.cmake"
    PARENT_SCOPE)
endfunction()

# Adds a product's generated code, the `generated` folder of its SDK download, to the build:
#   fwlaunch_generated(generated)
# In a Zephyr app, call it after find_package(Zephyr). Elsewhere, after adding the SDK.
function(fwlaunch_generated DIR)
  get_filename_component(_dir "${DIR}" ABSOLUTE)
  if(ZEPHYR_BASE)
    # Zephyr gives its compiler options only to libraries that ask.
    link_libraries(zephyr_interface)
  endif()
  # The code generators and their Python modules, as the SDK set them up for its own folder.
  get_directory_property(_launch DIRECTORY "${FWLAUNCH_ROOT_DIR}" RULE_LAUNCH_CUSTOM)
  set_property(DIRECTORY PROPERTY RULE_LAUNCH_CUSTOM "${_launch}")
  get_directory_property(pw_protobuf_compiler_PYTHON_OUT_DIR
    DIRECTORY "${FWLAUNCH_ROOT_DIR}" DEFINITION pw_protobuf_compiler_PYTHON_OUT_DIR)
  add_subdirectory("${_dir}" "${CMAKE_CURRENT_BINARY_DIR}/fwlaunch_generated")
endfunction()
