# H.264 judge, sound without headers and the file writer, on FFmpeg's libraries (avcodec, avformat, avutil 9.x: majors 63/63/61).
#
# UNCORRUPT_FFMPEG_DIR: folder with include/, lib/ and, if the libraries are DLLs, bin/. native/ffmpeg.sh builds a trimmed one,
# static, in build_native/ffmpeg-windows or ffmpeg-linux. Without the variable pkg-config is asked.
#
# A trimmed FFmpeg needs only this for the code here (native/components.sh, for the browser too):
#   decoders   h264 hevc mpeg4 h263 prores mjpeg vp8 vp9 aac alac amrnb amrwb qcelp mp3 opus and the PCM kinds in sound.cpp
#   encoders   flac pcm_s16le
#   muxers     matroska mp4 mov        protocols file
#   demuxers   mov matroska (reference files), mpegts mpegps mpegvideo mp3 aac ac3 flac ogg (streams that are only copied)
#   parsers    h264 hevc mpeg4video h263 mpegvideo vp8 vp9 av1 aac ac3 mpegaudio opus vorbis flac
#   filters    extract_extradata; the muxers pull in the others
# Beyond the three libraries opus needs libswresample. AV1 is copied without decoding it.
# The h264 decoder must keep its messages (no --disable-logging, no --enable-small): the judge counts them.
set(UNCORRUPT_FFMPEG_DIR "" CACHE PATH "FFmpeg development files (include, lib, bin)")
add_library(uncorrupt_ffmpeg INTERFACE)
if(UNCORRUPT_FFMPEG_DIR)
  target_include_directories(uncorrupt_ffmpeg SYSTEM INTERFACE "${UNCORRUPT_FFMPEG_DIR}/include")
  foreach(lib avformat avcodec swresample avutil)
    unset(UNCORRUPT_${lib} CACHE)      # the folder may be another one than last time
    find_library(UNCORRUPT_${lib} NAMES ${lib} PATHS "${UNCORRUPT_FFMPEG_DIR}/lib" NO_DEFAULT_PATH REQUIRED)
    target_link_libraries(uncorrupt_ffmpeg INTERFACE "${UNCORRUPT_${lib}}")
  endforeach()
  if(WIN32)
    target_link_libraries(uncorrupt_ffmpeg INTERFACE bcrypt ole32 user32)      # static libraries do not name what they need
  elseif(NOT EMSCRIPTEN)
    target_link_libraries(uncorrupt_ffmpeg INTERFACE Threads::Threads m)
  endif()
else()
  find_package(PkgConfig)
  if(NOT PkgConfig_FOUND)
    message(FATAL_ERROR "Set UNCORRUPT_FFMPEG_DIR to the FFmpeg development files, or install pkg-config")
  endif()
  pkg_check_modules(UNCORRUPT_FFMPEG REQUIRED IMPORTED_TARGET libavformat>=63 libavcodec>=63 libavutil>=61)
  target_link_libraries(uncorrupt_ffmpeg INTERFACE PkgConfig::UNCORRUPT_FFMPEG)
endif()

add_library(uncorrupt_media STATIC ffmpeg.cpp judge.cpp aac.cpp copy.cpp recording.cpp sound.cpp trial.cpp writer.cpp)
target_include_directories(uncorrupt_media PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(uncorrupt_media PRIVATE uncorrupt_ffmpeg)

# Used by tests/full/media_parity.py
add_executable(media_parity parity.cpp)
target_link_libraries(media_parity PRIVATE uncorrupt_media Threads::Threads)
if(WIN32 AND UNCORRUPT_FFMPEG_DIR)
  file(GLOB dlls "${UNCORRUPT_FFMPEG_DIR}/bin/avformat-*.dll" "${UNCORRUPT_FFMPEG_DIR}/bin/avcodec-*.dll" "${UNCORRUPT_FFMPEG_DIR}/bin/avutil-*.dll" "${UNCORRUPT_FFMPEG_DIR}/bin/swresample-*.dll")
  if(dlls)      # none with static libraries
    add_custom_command(TARGET media_parity POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different ${dlls} "$<TARGET_FILE_DIR:media_parity>")
  endif()
endif()
