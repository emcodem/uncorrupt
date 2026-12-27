# The two libraries as WebAssembly, with their test programs. Use build.sh; needs UNCORRUPT_FFMPEG_DIR.
# Natively it builds only judge_bench, for comparison.
cmake_minimum_required(VERSION 3.20)
project(uncorrupt_web CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
get_filename_component(web "${CMAKE_CURRENT_SOURCE_DIR}/../../core/web" ABSOLUTE)
get_filename_component(core "${web}/.." ABSOLUTE)
if(UNCORRUPT_CORE)      # another copy of core/, for example a frozen one; core/web always comes from here
  set(core "${UNCORRUPT_CORE}")
endif()
if(MSVC)
  add_compile_options(/EHsc)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
endif()
if(NOT TARGET Threads::Threads)
  add_library(Threads::Threads INTERFACE IMPORTED)      # there are none, and only the test program asks
endif()

if(EMSCRIPTEN)
  set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY BOTH)            # the toolchain file would look for FFmpeg only inside its own folders
  add_compile_options(-Wall -Wextra -msimd128 -fwasm-exceptions)
  add_link_options(-fwasm-exceptions -sSTACK_SIZE=1MB -sALLOW_MEMORY_GROWTH -sMAXIMUM_MEMORY=4GB)
endif()

add_subdirectory("${core}/media" media)
add_executable(judge_bench "${web}/bench.cpp")
target_link_libraries(judge_bench PRIVATE uncorrupt_media)
if(NOT EMSCRIPTEN)
  return()
endif()

add_subdirectory("${core}/analysis" analysis)

# Input and output of the browser. The engine links this and gets both options.
add_library(uncorrupt_web STATIC "${web}/browser_file.cpp")
target_include_directories(uncorrupt_web PUBLIC "${web}")
target_link_libraries(uncorrupt_web PUBLIC uncorrupt_analysis)
target_link_options(uncorrupt_web INTERFACE "SHELL:--js-library ${web}/files.js" -sFORCE_FILESYSTEM -sEXPORTED_RUNTIME_METHODS=browserFiles,ccall)

# The test programs run under node with the real file system. serial_threads.h: media_parity starts threads.
foreach(t media_parity analysis_dump judge_bench)
  target_link_options(${t} PRIVATE -sNODERAWFS -sENVIRONMENT=node -sEXIT_RUNTIME)
endforeach()
target_compile_options(media_parity PRIVATE "SHELL:-include ${CMAKE_CURRENT_SOURCE_DIR}/test/serial_threads.h")

add_executable(probe "${web}/probe.cpp")
target_link_libraries(probe PRIVATE uncorrupt_web uncorrupt_media)
target_link_options(probe PRIVATE --no-entry -sENVIRONMENT=worker -sMODULARIZE -sEXPORT_ES6 -sEXPORT_NAME=createProbe)
set_target_properties(probe PROPERTIES SUFFIX ".mjs" LINK_DEPENDS "${web}/files.js")

# The engine of the page. EXCLUDE_FROM_ALL: of core/recover only the library is needed.
add_subdirectory("${core}/recover" recover EXCLUDE_FROM_ALL)
add_executable(engine "${web}/engine.cpp")
target_link_libraries(engine PRIVATE uncorrupt_web uncorrupt_recover)
# DYNAMIC_EXECUTION: the page's Content-Security-Policy forbids code made at run time
target_link_options(engine PRIVATE --no-entry -lembind -sDYNAMIC_EXECUTION=0 -sENVIRONMENT=worker -sMODULARIZE -sEXPORT_ES6 -sEXPORT_NAME=createEngine)
set_target_properties(engine PROPERTIES LINK_DEPENDS "${web}/files.js")
