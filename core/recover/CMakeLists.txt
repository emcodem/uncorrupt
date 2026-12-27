# From a broken file to a new one: joins core/analysis and core/media. Public interface: recover.h
add_library(uncorrupt_recover STATIC recover.cpp camera.cpp clip.cpp folder.cpp given.cpp hevc.cpp jpeg.cpp known.cpp matroska.cpp mend.cpp mpeg4.cpp pcm.cpp play.cpp probe.cpp prores.cpp report.cpp search.cpp sound.cpp streams.cpp tracks.cpp visual.cpp work.cpp)
target_include_directories(uncorrupt_recover PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(uncorrupt_recover PUBLIC uncorrupt_analysis uncorrupt_media Threads::Threads)
target_compile_features(uncorrupt_recover PUBLIC cxx_std_20)
if(MSVC)
  target_compile_definitions(uncorrupt_recover PRIVATE _CRT_SECURE_NO_WARNINGS)      # for getenv
endif()

# Used by tests/full/cli.py
add_executable(recover_api_test api_test.cpp)
target_link_libraries(recover_api_test PRIVATE uncorrupt_recover)
if(UNCORRUPT_FFMPEG_DIR)      # next to the program: tests/full/cli.py looks there, and it has the libraries
  set_target_properties(recover_api_test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/core/cli")
endif()
