# Settings for a project that has Pigweed only because of this SDK: every PW_LOG line goes to the
# platform, and a failed PW_CHECK is logged and becomes a crash report.
#
# Pigweed reads these when it is added to a build, so a Zephyr app includes this file before
# find_package(Zephyr). A project with its own Pigweed settings keeps those instead: see README.md.
include_guard(GLOBAL)
set(pw_log_BACKEND pw_log_tokenized CACHE STRING "" FORCE)
set(pw_log_tokenized.handler_BACKEND fwlaunch.log_handler CACHE STRING "" FORCE)
set(pw_log_tokenized_CONFIG fwlaunch.log_config CACHE STRING "" FORCE)
set(pw_assert.check_BACKEND pw_assert_log.check_backend CACHE STRING "" FORCE)
set(pw_assert.assert_BACKEND pw_assert.assert_compatibility_backend CACHE STRING "" FORCE)
set(pw_rpc_CONFIG fwlaunch.pigweed_config CACHE STRING "" FORCE)

# Generate code with Python tools of the SDK's own, since Pigweed's setup has not installed any.
set(FWLAUNCH_OWN_TOOLS ON CACHE BOOL "Generate code with the SDK's own Python tools")
set(pw_protobuf_compiler_PYTHON_OUT_DIR "${CMAKE_BINARY_DIR}/generated/pw_python" CACHE PATH "" FORCE)

# For Zephyr, which reads this in find_package(Zephyr). Other builds ignore it.
list(APPEND EXTRA_CONF_FILE "${CMAKE_CURRENT_LIST_DIR}/pigweed_defaults.conf")
