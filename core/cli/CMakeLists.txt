add_executable(uncorrupt main.cpp)
target_link_libraries(uncorrupt PRIVATE uncorrupt_recover)
if(WIN32 AND UNCORRUPT_FFMPEG_DIR)
  file(GLOB dlls "${UNCORRUPT_FFMPEG_DIR}/bin/avformat-*.dll" "${UNCORRUPT_FFMPEG_DIR}/bin/avcodec-*.dll" "${UNCORRUPT_FFMPEG_DIR}/bin/avutil-*.dll" "${UNCORRUPT_FFMPEG_DIR}/bin/swresample-*.dll")
  if(dlls)      # none with static libraries
    add_custom_command(TARGET uncorrupt POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different ${dlls} "$<TARGET_FILE_DIR:uncorrupt>")
  endif()
endif()
