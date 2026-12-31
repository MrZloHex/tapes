foreach(name wav flac lossy dsp split peaks library analysis spectro textout libcare sha256 md5 tapehdr)
  add_executable(test_${name} test_${name}.c)
  target_link_libraries(test_${name} PRIVATE tapecore)
  target_compile_definitions(test_${name} PRIVATE _POSIX_C_SOURCE=200809L)
  project_warnings(test_${name})
  add_test(NAME ${name} COMMAND test_${name})
endforeach()
target_link_libraries(test_lossy PRIVATE mp3lame)   # it makes a stereo MP3 with LAME itself

# The dock by its names: its sound device as each system names it, the names that are not it, its
# serial port by path, the USB device with the test ID in a sysfs tree of its own (no device).
add_executable(test_dockname test_dockname.c)
target_link_libraries(test_dockname PRIVATE tapedock)
if(NOT WIN32)
  target_compile_definitions(test_dockname PRIVATE _POSIX_C_SOURCE=200809L)
endif()
project_warnings(test_dockname)
add_test(NAME dockname COMMAND test_dockname)

# The readings kept as they go: level history, pauses, the dock's log and its readings by time.
add_executable(test_meters test_meters.c)
target_link_libraries(test_meters PRIVATE tapecore tapedock)
project_warnings(test_meters)
add_test(NAME meters COMMAND test_meters)

# The shared panel layout (no SDL): weights, minimums, dragging, saving as text.
add_executable(test_layout test_layout.c ${CMAKE_SOURCE_DIR}/src/ui/layout.c)
target_include_directories(test_layout PRIVATE ${CMAKE_SOURCE_DIR}/src/ui)
if(NOT WIN32)
  target_link_libraries(test_layout PRIVATE m)
endif()
project_warnings(test_layout)
add_test(NAME layout COMMAND test_layout)

# Text wrapping and measuring (a software renderer, no window): the same breaks as measuring
# each line again from its start, in every style; the kerning cache.
add_executable(test_wrap test_wrap.c)
target_link_libraries(test_wrap PRIVATE tapesapp)
project_warnings(test_wrap)
add_test(NAME wrap COMMAND test_wrap)

# The dock's firmware updater: the firmware files it takes and those it refuses (everywhere), and
# the flash against a pseudo-terminal that plays the ESP32-S3's ROM loader (POSIX; skipped
# elsewhere). The firmware build's own image is copied in and looked at when it is there.
file(GLOB _dock_fw "${CMAKE_SOURCE_DIR}/../firmware/build/tapes-dock-*.bin")
list(SORT _dock_fw)
set(_dock_fw_one "")
if(_dock_fw)
  list(GET _dock_fw -1 _dock_fw_one)
endif()
add_executable(test_espflash test_espflash.c)
target_link_libraries(test_espflash PRIVATE tapedock SDL3::SDL3)
target_compile_definitions(test_espflash PRIVATE TAPES_TEST_DOCK_FW="${_dock_fw_one}")
if(NOT WIN32)
  target_compile_definitions(test_espflash PRIVATE _POSIX_C_SOURCE=200809L)  # testdir.h: getpid, chdir
endif()
project_warnings(test_espflash)
add_test(NAME espflash COMMAND test_espflash)
set_tests_properties(espflash PROPERTIES TIMEOUT 300)

# Library driven headless through synthetic SDL events (dummy video and audio).
add_executable(test_ui test_ui.c)
target_link_libraries(test_ui PRIVATE tapesapp)
target_compile_definitions(test_ui PRIVATE _POSIX_C_SOURCE=200809L)  # testdir.h: getpid, chdir
project_warnings(test_ui)
add_test(NAME ui COMMAND test_ui)
set_tests_properties(ui PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy" TIMEOUT 600)

# The dock's sound with lists of recording devices of its own (none opened): Record takes it by
# itself, a choice by hand stays, back to the input before when it goes, never while recording; old
# settings files; the Dock view's Sound row.
add_executable(test_dock_sound test_dock_sound.c)
target_link_libraries(test_dock_sound PRIVATE tapesapp)
target_compile_definitions(test_dock_sound PRIVATE _POSIX_C_SOURCE=200809L)  # testdir.h: getpid, chdir
project_warnings(test_dock_sound)
add_test(NAME dock_sound COMMAND test_dock_sound)
set_tests_properties(dock_sound PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy" TIMEOUT 300)

# The recorder fed with synthetic audio (and SDL's dummy capture device).
add_executable(test_recorder test_recorder.c)
target_link_libraries(test_recorder PRIVATE tapesapp)
project_warnings(test_recorder)
add_test(NAME recorder COMMAND test_recorder)
set_tests_properties(recorder PROPERTIES ENVIRONMENT "SDL_AUDIODRIVER=dummy" TIMEOUT 120)

# Preferences, Help, tooltips, drop-downs, knobs and the settings beside their
# controls (starting values, options, live text), kept over a restart.
add_executable(test_settings test_settings.c)
target_link_libraries(test_settings PRIVATE tapesapp)
target_compile_definitions(test_settings PRIVATE _POSIX_C_SOURCE=200809L)  # testdir.h: getpid, chdir
project_warnings(test_settings)
add_test(NAME settings COMMAND test_settings)
set_tests_properties(settings PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy" TIMEOUT 600)

# Dragging the borders between panels (Library, Review): saved, restored, reset.
add_executable(test_layout_ui test_layout_ui.c)
target_link_libraries(test_layout_ui PRIVATE tapesapp)
target_compile_definitions(test_layout_ui PRIVATE _POSIX_C_SOURCE=200809L)  # testdir.h: getpid, chdir
project_warnings(test_layout_ui)
add_test(NAME layout_ui COMMAND test_layout_ui)
set_tests_properties(layout_ui PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy" TIMEOUT 600)

# Quitting while whisper is stuck in a step ends the process after at most 2 s.
add_executable(test_quit test_quit.c)
target_link_libraries(test_quit PRIVATE tapesapp)
target_compile_definitions(test_quit PRIVATE _POSIX_C_SOURCE=200809L)  # testdir.h: getpid, chdir
project_warnings(test_quit)
add_test(NAME quit COMMAND test_quit)
set_tests_properties(quit PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy"
                     SKIP_RETURN_CODE 77 TIMEOUT 60)

# Record and Review driven through the UI: recording, auto-stop, quitting while
# recording, restart with a waiting side, discard, import, split, edits, save.
add_executable(test_review test_review.c)
target_link_libraries(test_review PRIVATE tapesapp)
target_compile_definitions(test_review PRIVATE _POSIX_C_SOURCE=200809L)  # testdir.h: getpid, chdir
project_warnings(test_review)
add_test(NAME review COMMAND test_review)
set_tests_properties(review PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy" TIMEOUT 600)

# Speech without a model: the 16 kHz converter, the non-speech filter, model
# choice and the transcription queue.
add_executable(test_speech test_speech.c)
target_link_libraries(test_speech PRIVATE tapesapp)
project_warnings(test_speech)
add_test(NAME speech COMMAND test_speech)
set_tests_properties(speech PROPERTIES TIMEOUT 120)

# Tests with a real whisper model: TAPES_TEST_MODEL from the cache or the
# environment; without one they report SKIPPED (exit code 77), never a pass.
set(TAPES_TEST_MODEL "" CACHE FILEPATH "whisper model (ggml-*.bin) for the tests that need one")
set(model_env "")
if(TAPES_TEST_MODEL)
  set(model_env "TAPES_TEST_MODEL=${TAPES_TEST_MODEL}")
endif()

# Live text: the piece cutter and the queue; with TAPES_TEST_MODEL also a real
# draft of jfk.wav and its real-time factor (that part is skipped without one).
add_executable(test_live test_live.c)
target_link_libraries(test_live PRIVATE tapesapp)
target_compile_definitions(test_live PRIVATE
  TAPES_TEST_JFK="${whisper_SOURCE_DIR}/samples/jfk.wav"
  TAPES_TEST_VAD="${CMAKE_BINARY_DIR}/${VAD_FILE}")
project_warnings(test_live)
add_test(NAME live COMMAND test_live)
set_tests_properties(live PROPERTIES TIMEOUT 300 ENVIRONMENT "${model_env}")

add_executable(test_speech_model test_speech_model.c)
target_link_libraries(test_speech_model PRIVATE tapesapp)
target_compile_definitions(test_speech_model PRIVATE
  TAPES_TEST_JFK="${whisper_SOURCE_DIR}/samples/jfk.wav"
  TAPES_TEST_VAD="${CMAKE_BINARY_DIR}/${VAD_FILE}")
project_warnings(test_speech_model)
add_test(NAME speech_model COMMAND test_speech_model)
set_tests_properties(speech_model PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600 ENVIRONMENT "${model_env}")

add_executable(test_ui_model test_ui_model.c)
target_link_libraries(test_ui_model PRIVATE tapesapp)
target_compile_definitions(test_ui_model PRIVATE TAPES_TEST_JFK="${whisper_SOURCE_DIR}/samples/jfk.wav")
target_compile_definitions(test_ui_model PRIVATE _POSIX_C_SOURCE=200809L)  # testdir.h: getpid, chdir
project_warnings(test_ui_model)
add_test(NAME ui_model COMMAND test_ui_model)
set_tests_properties(ui_model PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600
  ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy;${model_env}")

# The dock: protocol, finding the port, the copy-a-tape steps, REC asking twice,
# against a pseudo-terminal that plays the dock (no SDL, no hardware). POSIX only:
# the fake dock is a pty.
if(NOT WIN32)
  # The dock: protocol, finding the port, the copy-a-tape steps, REC asking twice,
  # against a pseudo-terminal that plays the dock (no SDL, no hardware).
  add_executable(test_dock test_dock.c)
  target_link_libraries(test_dock PRIVATE tapedock)
  project_warnings(test_dock)
  add_test(NAME dock COMMAND test_dock)
  set_tests_properties(dock PROPERTIES TIMEOUT 120)

  # The dock's panel on Record, driven through the UI with a fake dock: hidden
  # without a dock, the checklist per tape, REC asking twice, Copy whole tape.
  add_executable(test_dock_ui test_dock_ui.c)
  target_link_libraries(test_dock_ui PRIVATE tapesapp)
  target_compile_definitions(test_dock_ui PRIVATE _POSIX_C_SOURCE=200809L)  # testdir.h: getpid, chdir
project_warnings(test_dock_ui)
  add_test(NAME dock_ui COMMAND test_dock_ui)
  set_tests_properties(dock_ui PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy" TIMEOUT 180)

  # Firmware update from the Dock view, with no dock: the dialog, the port (a link to a fake ROM
  # loader's pseudo-terminal in a folder of its own, never /dev), the file, Flash twice, done.
  add_executable(test_flash_ui test_flash_ui.c)
  target_link_libraries(test_flash_ui PRIVATE tapesapp)
  target_compile_definitions(test_flash_ui PRIVATE _POSIX_C_SOURCE=200809L TAPES_TEST_DOCK_FW="${_dock_fw_one}")
  project_warnings(test_flash_ui)
  add_test(NAME flash_ui COMMAND test_flash_ui)
  set_tests_properties(flash_ui PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy" TIMEOUT 180)

  # After an unexpected stop: the app killed (SIGKILL) while recording, copying with the fake dock,
  # editing in Review, saving, editing the library, transcribing, importing, exporting; then started
  # again on the same library and checked. POSIX: fork and kill.
  add_executable(test_recovery test_recovery.c)
  target_link_libraries(test_recovery PRIVATE tapesapp)
  target_compile_definitions(test_recovery PRIVATE _POSIX_C_SOURCE=200809L)
  project_warnings(test_recovery)
  add_test(NAME recovery COMMAND test_recovery)
  set_tests_properties(recovery PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy" TIMEOUT 900)
endif()

# The spectrogram in Review and the Library's Note panel: drawn once its tiles are made, the
# WAVE / SPECTRUM / BOTH switch kept in the settings, zoom, the cleaned copy.
add_executable(test_spectro_ui test_spectro_ui.c)
target_link_libraries(test_spectro_ui PRIVATE tapesapp)
target_compile_definitions(test_spectro_ui PRIVATE _POSIX_C_SOURCE=200809L)  # testdir.h: getpid, chdir
project_warnings(test_spectro_ui)
add_test(NAME spectro_ui COMMAND test_spectro_ui)
set_tests_properties(spectro_ui PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy" TIMEOUT 180)

# The library folder kept in the settings is missing: asked about, never made again without a word.
add_executable(test_missing_lib test_missing_lib.c)
target_link_libraries(test_missing_lib PRIVATE tapesapp)
target_compile_definitions(test_missing_lib PRIVATE _POSIX_C_SOURCE=200809L)  # testdir.h: getpid, chdir
project_warnings(test_missing_lib)
add_test(NAME missing_lib COMMAND test_missing_lib)
set_tests_properties(missing_lib PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy" TIMEOUT 120)

# The whisper model files, never online: the catalog, adding a file, downloading with a fake curl
# (TAPES_CURL, a shell script: POSIX only), and Preferences' model list driven headless.
add_executable(test_models test_models.c)
target_link_libraries(test_models PRIVATE tapesapp)
target_compile_definitions(test_models PRIVATE _POSIX_C_SOURCE=200809L)  # testdir.h: getpid, chdir
project_warnings(test_models)
add_test(NAME models COMMAND test_models)
set_tests_properties(models PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy" TIMEOUT 300)

# Update, never online (file:// addresses): real packages of this system's kind made and put in place
# of a copy in a folder of the test's own.
add_executable(test_update test_update.c)
target_link_libraries(test_update PRIVATE tapesapp)
target_compile_definitions(test_update PRIVATE _POSIX_C_SOURCE=200809L)  # testdir.h: getpid, chdir
project_warnings(test_update)
add_test(NAME update COMMAND test_update)
set_tests_properties(update PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy" TIMEOUT 300)

# Speech to text on the graphics card: Auto on the GPU found (or the CPU), Off; as without a
# graphics driver (TAPES_NO_GPU); Off from the start (the Vulkan loader never opened); the GPU
# throwing or failing in a run or a load (caught, the CPU). The words need TAPES_TEST_MODEL;
# without one that part is skipped.
add_executable(test_gpu test_gpu.c)
target_link_libraries(test_gpu PRIVATE tapesapp)
target_compile_definitions(test_gpu PRIVATE
  TAPES_TEST_JFK="${whisper_SOURCE_DIR}/samples/jfk.wav"
  TAPES_TEST_VAD="${CMAKE_BINARY_DIR}/${VAD_FILE}")
project_warnings(test_gpu)
add_test(NAME gpu COMMAND test_gpu)
add_test(NAME gpu_none COMMAND test_gpu)
add_test(NAME gpu_off_first COMMAND test_gpu off-first)
foreach(way run-throws run-fails load-throws load-fails)
  string(REPLACE "-" "_" _name ${way})
  add_test(NAME gpu_${_name} COMMAND test_gpu ${way})
  set_tests_properties(gpu_${_name} PROPERTIES TIMEOUT 600 ENVIRONMENT "${model_env}")
endforeach()
set_tests_properties(gpu gpu_off_first PROPERTIES TIMEOUT 600 ENVIRONMENT "${model_env}")
set_tests_properties(gpu_none PROPERTIES TIMEOUT 600 ENVIRONMENT "TAPES_NO_GPU=1;${model_env}")

# The Library's proposed titles (greyed until taken) and Export as one document, headless.
add_executable(test_doc_ui test_doc_ui.c)
target_link_libraries(test_doc_ui PRIVATE tapesapp)
target_compile_definitions(test_doc_ui PRIVATE _POSIX_C_SOURCE=200809L)  # testdir.h: getpid, chdir
project_warnings(test_doc_ui)
add_test(NAME doc_ui COMMAND test_doc_ui)
set_tests_properties(doc_ui PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy" TIMEOUT 300)

# The notice of a model's first run on the graphics card (no GPU, no model: the running note is shown as on one).
add_executable(test_gpu_notice test_gpu_notice.c)
target_link_libraries(test_gpu_notice PRIVATE tapesapp)
target_compile_definitions(test_gpu_notice PRIVATE _POSIX_C_SOURCE=200809L)  # testdir.h: getpid, chdir
project_warnings(test_gpu_notice)
add_test(NAME gpu_notice COMMAND test_gpu_notice)
set_tests_properties(gpu_notice PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy" TIMEOUT 300)

# A computer whose processor speech to text cannot run on (TAPES_NO_AVX2): nothing calls whisper,
# every place that would says why, and no model is fetched.
add_executable(test_no_avx2 test_no_avx2.c)
target_link_libraries(test_no_avx2 PRIVATE tapesapp)
target_compile_definitions(test_no_avx2 PRIVATE _POSIX_C_SOURCE=200809L)  # testdir.h: getpid, chdir
project_warnings(test_no_avx2)
add_test(NAME no_avx2 COMMAND test_no_avx2)
set_tests_properties(no_avx2 PROPERTIES TIMEOUT 300
  ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy;TAPES_NO_AVX2=1")

# Copy to tape without hardware: the state machine on a clock of the test's own, the program it
# plays, and the output on SDL's dummy audio driver (never a real device).
add_executable(test_to_tape test_to_tape.c)
target_link_libraries(test_to_tape PRIVATE tapesapp)
if(NOT WIN32)
  target_compile_definitions(test_to_tape PRIVATE _POSIX_C_SOURCE=200809L)  # testdir.h: getpid, chdir
endif()
project_warnings(test_to_tape)
add_test(NAME to_tape COMMAND test_to_tape)
set_tests_properties(to_tape PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy" TIMEOUT 120)

# A saved side opened in Review again: its notes come back, Close changes nothing, Save changes it in place.
add_executable(test_reopen_ui test_reopen_ui.c)
target_link_libraries(test_reopen_ui PRIVATE tapesapp)
if(NOT WIN32)
  target_compile_definitions(test_reopen_ui PRIVATE _POSIX_C_SOURCE=200809L)  # testdir.h: getpid, chdir
endif()
project_warnings(test_reopen_ui)
add_test(NAME reopen_ui COMMAND test_reopen_ui)
set_tests_properties(reopen_ui PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy" TIMEOUT 300)

# Save by itself and the system's notifications, with the fake dock.
if(NOT WIN32)
  add_executable(test_autosave_ui test_autosave_ui.c)
  target_link_libraries(test_autosave_ui PRIVATE tapesapp)
  target_compile_definitions(test_autosave_ui PRIVATE _POSIX_C_SOURCE=200809L)  # testdir.h: getpid, chdir
  project_warnings(test_autosave_ui)
  add_test(NAME autosave_ui COMMAND test_autosave_ui)
  set_tests_properties(autosave_ui PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy" TIMEOUT 300)
endif()

# Copy to tape through the app with the fake dock (a pseudo-terminal: POSIX) and a list of playback
# devices of its own, played on SDL's dummy driver only: asked twice, what is sent, the endings; a side
# with a header read back in Review (found, the speed, the first note after it); the Library's action.
if(NOT WIN32)
  add_executable(test_totape_ui test_totape_ui.c)
  target_link_libraries(test_totape_ui PRIVATE tapesapp)
  target_compile_definitions(test_totape_ui PRIVATE _POSIX_C_SOURCE=200809L)  # testdir.h: getpid, chdir
  project_warnings(test_totape_ui)
  add_test(NAME totape_ui COMMAND test_totape_ui)
  set_tests_properties(totape_ui PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy;SDL_AUDIODRIVER=dummy"
                       SKIP_RETURN_CODE 77 TIMEOUT 300)
endif()
