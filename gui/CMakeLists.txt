# The window program for Windows: web/ inside WebView2, with the native engine. Needs UNCORRUPT_MEDIA.
#   uncorrupt-window        what people get
#   uncorrupt-window-test   the same, but gui/test/run.mjs can steer it through environment variables
set(WEBVIEW2 1.0.4443.33)
set(WEBVIEW2_SHA256 a570cb0767db31c525040c4f889aa32cedbd71ff92d5fc2e0e98b85f9530d44b)
set(VERSION 0.1.1)
if(NOT UNCORRUPT_MEDIA OR NOT MSVC)
  message(FATAL_ERROR "UNCORRUPT_GUI needs UNCORRUPT_MEDIA and Visual C++")
endif()

# Microsoft's package from nuget.org, once
set(webview2 "${CMAKE_SOURCE_DIR}/third_party/webview2-${WEBVIEW2}")
if(NOT EXISTS "${webview2}/build/native/include/WebView2.h")
  set(package "${CMAKE_CURRENT_BINARY_DIR}/webview2.zip")
  file(DOWNLOAD "https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/${WEBVIEW2}/microsoft.web.webview2.${WEBVIEW2}.nupkg" "${package}" EXPECTED_HASH SHA256=${WEBVIEW2_SHA256})
  file(ARCHIVE_EXTRACT INPUT "${package}" DESTINATION "${webview2}")
endif()

find_package(Git QUIET)
if(GIT_FOUND)
  execute_process(COMMAND "${GIT_EXECUTABLE}" describe --always --dirty WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}" OUTPUT_VARIABLE commit OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
endif()
if(NOT commit)      # not a git checkout
  set(commit unknown)
endif()
# FFmpeg is either our own build from native/ffmpeg.sh or the downloaded package, with other terms
set(FFMPEG_VERSION "unknown")
if(EXISTS "${UNCORRUPT_FFMPEG_DIR}/build.txt")
  file(READ "${UNCORRUPT_FFMPEG_DIR}/build.txt" out)
  string(REGEX MATCH "version ([^\r\n]+)" found "${out}")
  set(FFMPEG_VERSION "${CMAKE_MATCH_1}")
  string(REGEX MATCH "sha256 ([^\r\n]+)" found "${out}")
  set(FFMPEG_SHA256 "${CMAKE_MATCH_1}")
  string(REGEX MATCH "configuration ([^\r\n]+)" found "${out}")
  set(FFMPEG_FLAGS "${CMAKE_MATCH_1}")
  set(FFMPEG_ABOUT FFMPEG.txt)
  set(FFMPEG_TERMS "")
  set(FFMPEG_LICENSE "<a href=\"licenses/GPL-2.0.txt\">GNU General Public License</a>, version 2 or any later version; see <a href=\"licenses/ffmpeg-LICENSE.md\">its overview</a>")
  set(ffmpeg_texts "licenses/ffmpeg-LICENSE.md|${UNCORRUPT_FFMPEG_DIR}/LICENSE.md")
elseif(EXISTS "${UNCORRUPT_FFMPEG_DIR}/bin/ffmpeg.exe")
  execute_process(COMMAND "${UNCORRUPT_FFMPEG_DIR}/bin/ffmpeg.exe" -version OUTPUT_VARIABLE out ERROR_QUIET)
  string(REGEX MATCH "ffmpeg version ([^ ]+)" found "${out}")
  set(FFMPEG_VERSION "${CMAKE_MATCH_1}")
  string(REGEX MATCH "configuration: ([^\r\n]*)" found "${out}")
  set(FFMPEG_FLAGS "${CMAKE_MATCH_1}")
  set(FFMPEG_ABOUT FFMPEG-package.txt)
  set(FFMPEG_TERMS "Together with the FFmpeg libraries it ships with, version 3 applies.")
  set(FFMPEG_LICENSE "<a href=\"licenses/GPL-3.0.txt\">GNU General Public License, version 3</a>")
  set(ffmpeg_texts "licenses/GPL-3.0.txt|${UNCORRUPT_FFMPEG_DIR}/LICENSE.txt")
else()
  message(FATAL_ERROR "UNCORRUPT_GUI needs UNCORRUPT_FFMPEG_DIR with build.txt (native/ffmpeg.cmd) or bin/ffmpeg.exe, to name version and license")
endif()

# The page is packed into the program: nothing can be missing or be changed, and there is no path to check.
# The worker gets its version here as in web/build/build.sh.
set(web "${CMAKE_SOURCE_DIR}/web")
set(made "${CMAKE_CURRENT_BINARY_DIR}/page")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${web}/worker.js" "${CMAKE_CURRENT_SOURCE_DIR}/page/licenses.html" "${CMAKE_CURRENT_SOURCE_DIR}/${FFMPEG_ABOUT}" "${UNCORRUPT_FFMPEG_DIR}/build.txt")
file(READ "${web}/worker.js" worker)
string(REGEX REPLACE "const VERSION = 'development'[^\n]*" "const VERSION = '${VERSION} (${commit})';" worker "${worker}")
file(WRITE "${made}/worker.js" "${worker}")
configure_file(page/licenses.html "${made}/licenses.html" @ONLY)
configure_file(${FFMPEG_ABOUT} "${made}/FFMPEG.txt" @ONLY)
set(rc "1 ICON \"${CMAKE_CURRENT_SOURCE_DIR}/icon.ico\"\n1 24 \"${CMAKE_CURRENT_SOURCE_DIR}/app.manifest\"\n")
set(packed)
foreach(entry
    "index.html|${web}/index.html" "app.js|${web}/app.js" "texts.js|${web}/texts.js" "style.css|${web}/style.css" "icon.svg|${web}/icon.svg" "worker.js|${made}/worker.js"
    "engine.js|${CMAKE_CURRENT_SOURCE_DIR}/page/engine.js" "window.js|${CMAKE_CURRENT_SOURCE_DIR}/page/window.js" "licenses.html|${made}/licenses.html"
    "licenses/GPL-2.0.txt|${CMAKE_SOURCE_DIR}/LICENSE" "${ffmpeg_texts}" "licenses/FFMPEG.txt|${made}/FFMPEG.txt"
    "licenses/WebView2.txt|${webview2}/LICENSE.txt" "licenses/WebView2-NOTICE.txt|${webview2}/NOTICE.txt")
  string(REPLACE "|" ";" entry "${entry}")
  list(GET entry 0 name)
  list(GET entry 1 file)
  string(APPEND rc "page/${name} RCDATA \"${file}\"\n")
  list(APPEND packed "${file}")
endforeach()
string(REPLACE "." "," numbers "${VERSION}.0")
string(APPEND rc "1 VERSIONINFO FILEVERSION ${numbers} PRODUCTVERSION ${numbers} FILEOS 0x40004 FILETYPE 1
{ BLOCK \"StringFileInfo\" { BLOCK \"040904b0\" {
  VALUE \"FileDescription\", \"uncorrupt: recovers video from broken files\"
  VALUE \"ProductName\", \"uncorrupt\"
  VALUE \"FileVersion\", \"${VERSION}\"
  VALUE \"ProductVersion\", \"${VERSION} (${commit})\"
  VALUE \"LegalCopyright\", \"Free software under the GNU General Public License\"
} } BLOCK \"VarFileInfo\" { VALUE \"Translation\", 0x409, 1200 } }\n")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/uncorrupt.rc" "${rc}")

enable_language(RC)
foreach(target uncorrupt-window uncorrupt-window-test)
  add_executable(${target} WIN32 main.cpp run.cpp "${CMAKE_CURRENT_BINARY_DIR}/uncorrupt.rc")
  target_include_directories(${target} SYSTEM PRIVATE "${webview2}/build/native/include")
  target_compile_definitions(${target} PRIVATE UNICODE _UNICODE)
  target_link_libraries(${target} PRIVATE uncorrupt_recover "${webview2}/build/native/x64/WebView2LoaderStatic.lib" comctl32 dwmapi shlwapi)
  target_link_options(${target} PRIVATE /MANIFEST:NO)
endforeach()
target_compile_definitions(uncorrupt-window-test PRIVATE UNCORRUPT_GUI_TEST)
set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/uncorrupt.rc" PROPERTIES OBJECT_DEPENDS "${packed};${CMAKE_CURRENT_SOURCE_DIR}/icon.ico;${CMAKE_CURRENT_SOURCE_DIR}/app.manifest")
file(GLOB dlls "${UNCORRUPT_FFMPEG_DIR}/bin/avformat-*.dll" "${UNCORRUPT_FFMPEG_DIR}/bin/avcodec-*.dll" "${UNCORRUPT_FFMPEG_DIR}/bin/avutil-*.dll" "${UNCORRUPT_FFMPEG_DIR}/bin/swresample-*.dll")
if(dlls)      # none with static libraries
  add_custom_command(TARGET uncorrupt-window POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different ${dlls} "$<TARGET_FILE_DIR:uncorrupt-window>")
endif()
