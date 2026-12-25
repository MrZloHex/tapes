# Install rules and CPack packages (included from the top CMakeLists.txt).
#
#   Linux    tapes-<version>-Linux-<arch>.tar.gz
#              bin/tapes, bin/tapes-cli
#              share/tapes/<speech detector>, share/tapes/models/
#              share/applications/tapes.desktop, share/icons/hicolor/<n>x<n>/apps/tapes.png
#              README.md, LICENSE, user-guide.html, THIRD-PARTY-NOTICES.txt
#   Windows  tapes-<version>-Windows-<arch>.zip
#              tapes.exe, tapes-cli.exe, <speech detector>, models/, README.md, LICENSE, user-guide.html, THIRD-PARTY-NOTICES.txt
#   macOS    tapes-<version>-macOS-<arch>.dmg
#              Tapes.app (Contents/MacOS/Tapes and tapes-cli, Contents/Resources/<speech
#              detector>, models/, tapes.icns), README.md, LICENSE, user-guide.html, THIRD-PARTY-NOTICES.txt
#
# The program finds its files from its own directory in each layout (tc_resource
# in src/core/tcfile.c). TAPES_BUNDLE_MODEL=<ggml file>[;<ggml file>...] adds speech models to models/.

set(_c COMPONENT tapes)
set(_docs README.md LICENSE docs/user-guide.html THIRD-PARTY-NOTICES.txt)

if(APPLE)
  set(_res Tapes.app/Contents/Resources)
  install(TARGETS tapes BUNDLE DESTINATION . ${_c})
  install(TARGETS tapes-cli RUNTIME DESTINATION Tapes.app/Contents/MacOS ${_c})
  install(FILES ${_docs} DESTINATION . ${_c})
elseif(WIN32)
  set(_res .)
  install(TARGETS tapes tapes-cli RUNTIME DESTINATION . ${_c})
  install(FILES ${CMAKE_CURRENT_BINARY_DIR}/${VAD_FILE} DESTINATION . ${_c})
  install(FILES ${_docs} DESTINATION . ${_c})
else()
  set(_res share/tapes)
  install(TARGETS tapes tapes-cli RUNTIME DESTINATION bin ${_c})
  install(FILES ${CMAKE_CURRENT_BINARY_DIR}/${VAD_FILE} DESTINATION share/tapes ${_c})
  install(FILES packaging/tapes.desktop DESTINATION share/applications ${_c})
  foreach(n 16 24 32 48 64 128 256 512)
    install(FILES assets/icon/tapes-${n}.png DESTINATION share/icons/hicolor/${n}x${n}/apps
            RENAME tapes.png ${_c})
  endforeach()
  install(FILES ${_docs} DESTINATION . ${_c})
endif()

# models/: a note on where models come from, and the bundled model if any
if(_res STREQUAL ".")
  set(_models models)
else()
  set(_models ${_res}/models)
endif()
install(FILES packaging/models-README.txt DESTINATION ${_models} RENAME README.txt ${_c})
foreach(_model IN LISTS TAPES_BUNDLE_MODEL)
  if(NOT EXISTS "${_model}")
    message(FATAL_ERROR "TAPES_BUNDLE_MODEL: ${_model} does not exist")
  endif()
  get_filename_component(_model_name "${_model}" NAME)
  if(NOT _model_name MATCHES "^ggml-.*\\.bin$")
    message(FATAL_ERROR "TAPES_BUNDLE_MODEL: the file must be named ggml-<name>.bin (got ${_model_name})")
  endif()
  install(FILES "${_model}" DESTINATION ${_models} ${_c})
  message(STATUS "Packages include the speech model ${_model_name}")
endforeach()

if(APPLE)
  # Apple silicon runs only signed code, and a bundle changed after linking
  # (tapes-cli, models) counts as damaged: sign the whole bundle ad hoc. This is
  # not a developer signature; see the README on opening the app.
  install(CODE "
    execute_process(COMMAND codesign --force --deep --sign - \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/Tapes.app\"
                    RESULT_VARIABLE _rc)
    if(NOT _rc EQUAL 0)
      message(FATAL_ERROR \"codesign failed\")
    endif()" ${_c})
endif()

if(CMAKE_STRIP AND NOT MSVC)
  set(CPACK_STRIP_FILES ON)                    # no debug symbols in the packages
endif()

set(CPACK_PACKAGE_NAME "tapes")
set(CPACK_PACKAGE_VENDOR "Tapes")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Digitize, clean up, split and transcribe microcassettes")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
if(APPLE)
  set(_os macOS)
elseif(WIN32)
  set(_os Windows)
else()
  set(_os Linux)
endif()
set(_arch "${CMAKE_SYSTEM_PROCESSOR}")
if(APPLE AND CMAKE_OSX_ARCHITECTURES)
  string(REPLACE ";" "-" _arch "${CMAKE_OSX_ARCHITECTURES}")
endif()
string(TOLOWER "${_arch}" _arch)
if(_arch STREQUAL "amd64")
  set(_arch x86_64)
endif()
set(CPACK_PACKAGE_FILE_NAME "tapes-${PROJECT_VERSION}-${_os}-${_arch}")
# only our component: whisper.cpp's and ggml's install rules stay out
set(CPACK_INSTALL_CMAKE_PROJECTS "${CMAKE_BINARY_DIR};${PROJECT_NAME};tapes;/")
if(APPLE)
  set(CPACK_GENERATOR DragNDrop)
  set(CPACK_DMG_VOLUME_NAME "Tapes ${PROJECT_VERSION}")
  set(CPACK_DMG_FORMAT UDZO)
elseif(WIN32)
  set(CPACK_GENERATOR ZIP)
else()
  set(CPACK_GENERATOR TGZ)
endif()
include(CPack)
