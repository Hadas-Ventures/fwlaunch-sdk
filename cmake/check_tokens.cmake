file(SIZE "${TOKENS}" _size)
if(_size EQUAL 0)
  file(REMOVE "${ELF}")  # So that the next build checks again.
  message(FATAL_ERROR "No log tokens in ${ELF}. Its logs and crashes would be unreadable. "
    "The link needs Pigweed's pw_tokenizer_linker_sections.ld.")
endif()
