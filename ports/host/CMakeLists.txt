# A computer pretending to be a device: real TLS, with files as flash.
find_package(OpenSSL 3 REQUIRED)
find_package(Threads REQUIRED)
add_library(fwlaunch.port STATIC connection.cc port.cc storage.cc supervisor.cc)
target_include_directories(fwlaunch.port PUBLIC public)
target_compile_options(fwlaunch.port PRIVATE ${FWLAUNCH_WARNINGS})
target_link_libraries(fwlaunch.port PUBLIC fwlaunch PRIVATE OpenSSL::SSL Threads::Threads pw_tokenizer)
