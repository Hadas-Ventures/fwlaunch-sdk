# For ESP-IDF 5.5. See example/ for how to add the SDK to a project.
if(NOT ESP_PLATFORM)
  message(FATAL_ERROR "The esp_idf port only builds inside an ESP-IDF project")
endif()
add_library(fwlaunch.port STATIC connection.cc port.cc storage.cc)
target_include_directories(fwlaunch.port PUBLIC public)
target_compile_options(fwlaunch.port PRIVATE ${FWLAUNCH_WARNINGS})
target_link_libraries(fwlaunch.port
  PUBLIC fwlaunch
  PRIVATE pw_tokenizer idf::app_update idf::esp-tls idf::esp_app_format idf::esp_hw_support
          idf::esp_netif idf::esp_partition idf::esp_system idf::esp_timer idf::freertos idf::log idf::lwip
          idf::mbedtls idf::nvs_flash idf::spi_flash)
# Lets us keep the reason for a crash. The normal handler still runs afterwards.
target_link_options(fwlaunch.port INTERFACE "-Wl,--wrap=esp_panic_handler")
# Keeps the text of log tokens in the ELF file, outside the firmware. Pigweed adds
# this by itself only on Linux.
target_link_options(fwlaunch.port INTERFACE
  "-T$ENV{PW_ROOT}/pw_tokenizer/pw_tokenizer_linker_sections.ld")
