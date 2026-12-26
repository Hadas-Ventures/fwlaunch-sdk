# Lists the functions in a firmware, with sizes, readable names and source files.
execute_process(COMMAND "${NM}" -S -C -l --defined-only "${ELF}"
                OUTPUT_FILE "${OUT}" ERROR_QUIET COMMAND_ERROR_IS_FATAL ANY)
