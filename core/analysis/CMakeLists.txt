add_library(uncorrupt_analysis STATIC source.cpp h264.cpp headers.cpp nal.cpp infer.cpp hevc.cpp hevc_search.cpp ../hevc_parse.cpp)
target_include_directories(uncorrupt_analysis PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_compile_definitions(uncorrupt_analysis PUBLIC VR_STATIC)      # the C interface stays inside
target_compile_features(uncorrupt_analysis PUBLIC cxx_std_20)
if(NOT MSVC)
  # Fused operations round differently, and rounding decides between equally good guesses.
  target_compile_options(uncorrupt_analysis PRIVATE -ffp-contract=off)
endif()
add_executable(analysis_dump dump.cpp)
target_link_libraries(analysis_dump PRIVATE uncorrupt_analysis)
