# Copy this folder into your firmware, then: set(FWLAUNCH_PORT /path/to/your/copy)
add_library(fwlaunch.port STATIC port.cc)
target_link_libraries(fwlaunch.port PUBLIC fwlaunch)
