cmake_minimum_required(VERSION 3.24)

project(PipeTune LANGUAGES C CXX)

include(CTest)
include(GNUInstallDirs)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT DEFINED PIPETUNE_BUILD_VERSION)
  find_program(PIPETUNE_NPX_EXECUTABLE npx REQUIRED)
  execute_process(
    COMMAND
      "${PIPETUNE_NPX_EXECUTABLE}" screw-up format -e "{version}" -f
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/.."
    RESULT_VARIABLE PIPETUNE_VERSION_RESULT
    OUTPUT_VARIABLE PIPETUNE_BUILD_VERSION
    ERROR_VARIABLE PIPETUNE_VERSION_ERROR
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_STRIP_TRAILING_WHITESPACE)
  if(NOT PIPETUNE_VERSION_RESULT EQUAL 0)
    message(
      FATAL_ERROR
      "screw-up could not resolve the PipeTune version: "
      "${PIPETUNE_VERSION_ERROR}")
  endif()
endif()
if(NOT PIPETUNE_BUILD_VERSION MATCHES "^[0-9][-0-9A-Za-z.+:~]*$")
  message(FATAL_ERROR "PIPETUNE_BUILD_VERSION is not a valid package version")
endif()

get_filename_component(
  PIPETUNE_DEFAULT_DEPS_DIR
  "${CMAKE_CURRENT_SOURCE_DIR}/../deps"
  ABSOLUTE)
set(
  PIPETUNE_DEPS_DIR
  "${PIPETUNE_DEFAULT_DEPS_DIR}"
  CACHE PATH
  "Directory containing the EffeTune and yyjson dependencies")
set(PIPETUNE_EFFETUNE_DIR "${PIPETUNE_DEPS_DIR}/effetune")
set(PIPETUNE_YYJSON_DIR "${PIPETUNE_DEPS_DIR}/yyjson")
if(NOT EXISTS "${PIPETUNE_EFFETUNE_DIR}/dsp/CMakeLists.txt")
  message(
    FATAL_ERROR
    "EffeTune is unavailable under ${PIPETUNE_EFFETUNE_DIR}; "
    "initialize the workspace submodules")
endif()
set(
  PIPETUNE_EFFETUNE_PACKAGE_JSON
  "${PIPETUNE_EFFETUNE_DIR}/package.json")
if(NOT EXISTS "${PIPETUNE_EFFETUNE_PACKAGE_JSON}")
  message(
    FATAL_ERROR
    "EffeTune package metadata is unavailable: "
    "${PIPETUNE_EFFETUNE_PACKAGE_JSON}")
endif()
file(
  READ "${PIPETUNE_EFFETUNE_PACKAGE_JSON}"
  PIPETUNE_EFFETUNE_PACKAGE_CONTENT)
string(
  JSON PIPETUNE_EFFETUNE_VERSION
  ERROR_VARIABLE PIPETUNE_EFFETUNE_VERSION_ERROR
  GET "${PIPETUNE_EFFETUNE_PACKAGE_CONTENT}" version)
if(NOT PIPETUNE_EFFETUNE_VERSION_ERROR STREQUAL "NOTFOUND")
  message(
    FATAL_ERROR
    "EffeTune package version could not be resolved: "
    "${PIPETUNE_EFFETUNE_VERSION_ERROR}")
endif()
if(NOT PIPETUNE_EFFETUNE_VERSION MATCHES
   "^[0-9]+\\.[0-9]+\\.[0-9]+(-[0-9A-Za-z.-]+)?([+][0-9A-Za-z.-]+)?$")
  message(
    FATAL_ERROR
    "EffeTune package version is not a semantic version: "
    "${PIPETUNE_EFFETUNE_VERSION}")
endif()
set_property(
  DIRECTORY APPEND PROPERTY
  CMAKE_CONFIGURE_DEPENDS "${PIPETUNE_EFFETUNE_PACKAGE_JSON}")
if(NOT EXISTS "${PIPETUNE_YYJSON_DIR}/src/yyjson.c")
  message(
    FATAL_ERROR
    "yyjson is unavailable under ${PIPETUNE_YYJSON_DIR}; "
    "initialize the workspace submodules")
endif()

find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
pkg_check_modules(PIPEWIRE REQUIRED IMPORTED_TARGET "libpipewire-0.3>=1.0.5")
pkg_get_variable(PIPETUNE_PIPEWIRE_MODULE_DIR libpipewire-0.3 moduledir)
pkg_check_modules(SOUP REQUIRED IMPORTED_TARGET "libsoup-3.0>=3.0")
pkg_check_modules(SAMPLERATE REQUIRED IMPORTED_TARGET samplerate)
pkg_check_modules(ASSET_GIO REQUIRED IMPORTED_TARGET "gio-2.0>=2.44")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/PipeTuneFFmpeg.cmake")
if(NOT EXISTS "${PIPETUNE_DEPS_DIR}/cardio/include/cardio.h")
  message(FATAL_ERROR "cardio is unavailable; initialize the workspace submodules")
endif()
add_subdirectory(asset-preparation)

add_library(pipetune_presentation MODULE src/pipewire_presentation.c)
target_link_libraries(pipetune_presentation PRIVATE PkgConfig::PIPEWIRE)
set_target_properties(pipetune_presentation PROPERTIES
  OUTPUT_NAME "pipewire-module-pipetune-presentation")
target_compile_options(pipetune_presentation PRIVATE -Wall -Wextra -Werror)
if(BUILD_TESTING)
  add_executable(pipetune_device_presentation_fixture test/device_presentation_fixture.c)
  target_link_libraries(pipetune_device_presentation_fixture PRIVATE PkgConfig::PIPEWIRE)
  target_compile_options(pipetune_device_presentation_fixture PRIVATE -Wall -Wextra -Werror)
  add_executable(pipetune_device_route_probe test/device_route_probe.c)
  target_link_libraries(pipetune_device_route_probe PRIVATE PkgConfig::PIPEWIRE)
  target_compile_options(pipetune_device_route_probe PRIVATE -Wall -Wextra -Werror)
endif()

find_program(PIPETUNE_NODE_EXECUTABLE node REQUIRED)
find_program(PIPETUNE_SYSTEMCTL_EXECUTABLE systemctl REQUIRED)
file(
  GLOB_RECURSE PIPETUNE_DSP_PARAM_SPECS
  CONFIGURE_DEPENDS
  "${PIPETUNE_EFFETUNE_DIR}/dsp/plugins/*/params.json")
set(PIPETUNE_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
configure_file(
  src/version.cpp.in
  "${PIPETUNE_GENERATED_DIR}/version.cpp"
  @ONLY)
set(
  PIPETUNE_INSTALLED_GTK_EXECUTABLE
  "${CMAKE_INSTALL_FULL_BINDIR}/pipetune-gtk")
configure_file(
  src/installed_tools.h.in
  "${PIPETUNE_GENERATED_DIR}/installed_tools.h"
  @ONLY)
file(
  RELATIVE_PATH
  PIPETUNE_INSTALLED_DSP_BACKEND_RELATIVE_PATH
  "${CMAKE_INSTALL_FULL_BINDIR}"
  "${CMAKE_INSTALL_FULL_LIBDIR}/pipetune")
configure_file(
  src/dsp_backend_paths.h.in
  "${PIPETUNE_GENERATED_DIR}/dsp_backend_paths.h"
  @ONLY)
set(PIPETUNE_GENERATED_DSP_CATALOG
    "${PIPETUNE_GENERATED_DIR}/dsp_catalog.generated.cpp")
add_custom_command(
  OUTPUT "${PIPETUNE_GENERATED_DSP_CATALOG}"
  COMMAND
    "${PIPETUNE_NODE_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate-dsp-catalog.mjs"
    "${PIPETUNE_GENERATED_DSP_CATALOG}"
  DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/generate-dsp-catalog.mjs"
    "${PIPETUNE_EFFETUNE_DIR}/scripts/gen-dsp-params.mjs"
    "${PIPETUNE_EFFETUNE_DIR}/scripts/gen-sfz-schema.mjs"
    "${PIPETUNE_EFFETUNE_DIR}/scripts/gen-sfz-effects-schema.mjs"
    "${PIPETUNE_EFFETUNE_DIR}/js/sfz/modulation-schema.js"
    "${PIPETUNE_EFFETUNE_DIR}/js/sfz/effects.js"
    "${PIPETUNE_EFFETUNE_DIR}/dsp/bindings/common/effects-v1.overlay.json"
    "${PIPETUNE_EFFETUNE_DIR}/plugins/plugins.txt"
    "${PIPETUNE_EFFETUNE_DIR}/dsp/registry.inc"
    ${PIPETUNE_DSP_PARAM_SPECS}
  VERBATIM)

set(ET_SIMD OFF CACHE BOOL "Match EffeTune's native scalar DSP configuration" FORCE)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/EffeTuneNativeBackends.cmake")
pipetune_resolve_native_processor(
  PIPETUNE_NATIVE_PROCESSOR
  "${CMAKE_SYSTEM_PROCESSOR}"
  "${CMAKE_SIZEOF_VOID_P}")
set(CMAKE_PROJECT_effetune_dsp_INCLUDE
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/EffeTuneTreeModels.cmake")
add_subdirectory(
  "${PIPETUNE_EFFETUNE_DIR}/dsp"
  "${CMAKE_CURRENT_BINARY_DIR}/effetune-dsp")
unset(CMAKE_PROJECT_effetune_dsp_INCLUDE)
pipetune_configure_effetune_native_layout(
  effetune_dsp_core PUBLIC "${PIPETUNE_NATIVE_PROCESSOR}")
pipetune_configure_effetune_mxcsr_source(
  "${PIPETUNE_EFFETUNE_DIR}/dsp/core/engine.cpp"
  "${PIPETUNE_NATIVE_PROCESSOR}"
  TARGET_DIRECTORY effetune_dsp_core)
pipetune_configure_effetune_tube_source(
  "${PIPETUNE_EFFETUNE_DIR}/dsp/plugins/saturation/tube_simulator/kernel.cpp"
  "${PIPETUNE_NATIVE_PROCESSOR}"
  TARGET_DIRECTORY effetune_dsp_core)
if(TARGET effetune_dsp_tube_simulator_tests)
  pipetune_configure_effetune_tube_test_source(
    "${PIPETUNE_EFFETUNE_DIR}/dsp/plugins/saturation/tube_simulator/native_test.cpp"
    "${PIPETUNE_NATIVE_PROCESSOR}"
    TARGET_DIRECTORY effetune_dsp_tube_simulator_tests)
endif()
pipetune_add_effetune_native_backends(
  "${PIPETUNE_EFFETUNE_DIR}/dsp"
  "${CMAKE_BINARY_DIR}"
  PIPETUNE_DSP_BACKEND_TARGETS)

add_library(yyjson STATIC "${PIPETUNE_YYJSON_DIR}/src/yyjson.c")
target_include_directories(yyjson PUBLIC "${PIPETUNE_YYJSON_DIR}/src")
set_target_properties(yyjson PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(
  pipetune_core STATIC
  "${PIPETUNE_GENERATED_DIR}/version.cpp"
  src/audio_bridge.cpp
  src/asset_audio_decoder.cpp
  src/asset_cache.cpp
  src/asset_preparation_resources.cpp
  src/asset_file.cpp
  src/bass_management_config.cpp
  src/dsp_backend.cpp
  src/dsp_catalog.cpp
  src/dsp_pipeline.cpp
  src/generated_fir_asset.cpp
  src/ir_asset_loader.cpp
  src/sfz_asset_loader.cpp
  src/room_asset_loader.cpp
  src/speaker_correction_asset.cpp
  src/speaker_virtualizer.cpp
  src/measurement_store.cpp
  src/output_configuration.cpp
  src/output_configuration_json.cpp
  src/crosstalk_fir.cpp
  src/sample_rate.cpp
  src/startup_config.cpp
  src/startup_pipeline.cpp
  "${PIPETUNE_GENERATED_DSP_CATALOG}")
target_include_directories(
  pipetune_core
  PUBLIC include
  PRIVATE
    src
    "${PIPETUNE_GENERATED_DIR}"
    "${PIPETUNE_EFFETUNE_DIR}/dsp/include")
target_link_libraries(
  pipetune_core
  PUBLIC yyjson PkgConfig::ASSET_GIO
  PRIVATE "${CMAKE_DL_LIBS}" pipetune_asset_ir pipetune_asset_sfz pipetune_asset_room pipetune_ffmpeg PkgConfig::SAMPLERATE)
target_include_directories(pipetune_core SYSTEM PUBLIC "${PIPETUNE_DEPS_DIR}/cardio/include")
target_compile_definitions(pipetune_core PUBLIC CARDIO_WITH_GLIB=1 CARDIO_WITH_GIO=1)

if(MSVC)
  target_compile_options(pipetune_core PRIVATE /W4 /WX)
else()
  target_compile_options(pipetune_core PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_library(
  pipetune_control STATIC
  ../pipetune-gtk/src/preset-catalog.cpp
  src/control_protocol.cpp
  src/control_socket.cpp)
target_include_directories(pipetune_control PUBLIC include)
target_link_libraries(
  pipetune_control PUBLIC pipetune_core yyjson PRIVATE Threads::Threads)
if(MSVC)
  target_compile_options(pipetune_control PRIVATE /W4 /WX)
else()
  target_compile_options(
    pipetune_control PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_library(
  pipetune_pipewire STATIC
  src/remote_editor.cpp
  src/remote_server.cpp
  src/active_preset_file_monitor.cpp
  src/autostart_override.cpp
  src/bypass_command.cpp
  src/command_line.cpp
  src/config_reset_command.cpp
  src/dsp_backend_command.cpp
  src/dsp_backend_runtime.cpp
  src/dsp_pipeline_slot.cpp
  src/filter_graph_properties.cpp
  src/input_telemetry.cpp
  src/output_peak_telemetry.cpp
  src/output_inventory.cpp
  src/output_command.cpp
  src/output_distribution.cpp
  src/pipewire_buffer_io.cpp
  src/pipewire_direct_output.cpp
  src/pipewire_distribution_stream.cpp
  src/pipewire_graph_clock.cpp
  src/pipewire_latency.cpp
  src/pipewire_output_inventory.cpp
  src/pipewire_output_paths.cpp
  src/pipewire_output_volume.cpp
  src/pipewire_pipeline.cpp
  src/process_runner.cpp
  src/rate_command.cpp
  src/sample_rate_converter.cpp
  src/user_setup.cpp
  src/wireplumber_04_compat.cpp
  src/wireplumber_visibility.cpp)
set(PIPETUNE_REMOTE_ASSETS "${CMAKE_CURRENT_BINARY_DIR}/remote-editor")
add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/remote-assets.stamp"
  COMMAND "${PIPETUNE_NODE_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/copy-remote-editor.mjs"
    "${PIPETUNE_EFFETUNE_DIR}" "${PIPETUNE_REMOTE_ASSETS}"
  COMMAND "${CMAKE_COMMAND}" -E touch "${CMAKE_CURRENT_BINARY_DIR}/remote-assets.stamp"
  DEPENDS tools/copy-remote-editor.mjs
    "${PIPETUNE_EFFETUNE_DIR}/js/speaker-virtualizer/hrir-data.generated.js"
    "${PIPETUNE_EFFETUNE_DIR}/js/speaker-virtualizer/SADIE-II.NOTICE.txt" "${PIPETUNE_EFFETUNE_DIR}/sw-precache.js"
    "${PIPETUNE_EFFETUNE_DIR}/electron/remote-static-server.cjs" VERBATIM)
add_custom_target(pipetune_remote_assets DEPENDS "${CMAKE_CURRENT_BINARY_DIR}/remote-assets.stamp")
add_dependencies(pipetune_core pipetune_remote_assets)
install(DIRECTORY "${PIPETUNE_REMOTE_ASSETS}/" DESTINATION "${CMAKE_INSTALL_DATADIR}/pipetune/remote-editor")
file(RELATIVE_PATH PIPETUNE_INSTALLED_EDITOR "${CMAKE_INSTALL_FULL_BINDIR}" "${CMAKE_INSTALL_FULL_DATADIR}/pipetune/remote-editor")
target_compile_definitions(pipetune_core PRIVATE
  PIPETUNE_BUILD_BIN="${CMAKE_BINARY_DIR}" PIPETUNE_BUILD_EDITOR="${PIPETUNE_REMOTE_ASSETS}"
  PIPETUNE_INSTALLED_EDITOR="${PIPETUNE_INSTALLED_EDITOR}")
target_include_directories(pipetune_pipewire PUBLIC include PRIVATE src ../pipetune-gtk/src)
target_link_libraries(
  pipetune_pipewire
  PUBLIC pipetune_core pipetune_control
  PRIVATE PkgConfig::SOUP PkgConfig::PIPEWIRE PkgConfig::SAMPLERATE Threads::Threads ${CMAKE_DL_LIBS})
# The system combine module creates its streams through this public boundary.
# Keep the lifecycle policy available to dlopen() callers in audio executables.
target_link_options(pipetune_pipewire INTERFACE -Wl,--export-dynamic-symbol=pw_stream_new)
if(MSVC)
  target_compile_options(pipetune_pipewire PRIVATE /W4 /WX)
else()
  target_compile_options(
    pipetune_pipewire PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_executable(pipetune src/main.cpp)
pipetune_configure_ffmpeg_runtime(pipetune)
set_target_properties(
  pipetune PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_include_directories(pipetune PRIVATE src "${PIPETUNE_GENERATED_DIR}")
target_link_libraries(pipetune PRIVATE pipetune_pipewire)
if(MSVC)
  target_compile_options(pipetune PRIVATE /W4 /WX)
else()
  target_compile_options(pipetune PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_executable(
  pipetune-dsp-benchmark
  tools/dsp-backend-benchmark.cpp)
set_target_properties(
  pipetune-dsp-benchmark
  PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_link_libraries(pipetune-dsp-benchmark PRIVATE pipetune_core)
add_dependencies(
  pipetune-dsp-benchmark
  ${PIPETUNE_DSP_BACKEND_TARGETS})
if(MSVC)
  target_compile_options(pipetune-dsp-benchmark PRIVATE /W4 /WX)
else()
  target_compile_options(
    pipetune-dsp-benchmark PRIVATE
    -Wall -Wextra -Wpedantic -Werror)
endif()

set(
  PIPETUNE_SYSTEMD_USER_UNIT_DIR
  "lib/systemd/user"
  CACHE PATH
  "Installation directory for systemd user units")
set(
  PIPETUNE_INSTALLED_EXECUTABLE
  "${CMAKE_INSTALL_FULL_BINDIR}/pipetune")
configure_file(
  packaging/systemd/pipetune.service.in
  "${CMAKE_CURRENT_BINARY_DIR}/pipetune.service"
  @ONLY)
if(BUILD_TESTING)
  set(
    PIPETUNE_INSTALLED_EXECUTABLE
    "${CMAKE_BINARY_DIR}/pipetune")
  configure_file(
    packaging/systemd/pipetune.service.in
    "${CMAKE_CURRENT_BINARY_DIR}/pipetune.test.service"
    @ONLY)
endif()
set(
  PIPETUNE_DOCUMENTATION_DIR
  "${CMAKE_INSTALL_DATADIR}/doc/pipetune")

install(TARGETS pipetune RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
# PipeWire 1.0 discovers server modules in its configured module directory,
# independently of the executable prefix. No existing module is replaced.
install(TARGETS pipetune_presentation LIBRARY DESTINATION "${PIPETUNE_PIPEWIRE_MODULE_DIR}")
install(
  TARGETS ${PIPETUNE_DSP_BACKEND_TARGETS}
  LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}/pipetune")
install(
  FILES "${CMAKE_CURRENT_BINARY_DIR}/pipetune.service"
  DESTINATION "${PIPETUNE_SYSTEMD_USER_UNIT_DIR}")
install(
  FILES packaging/pipetune.environment.example
  DESTINATION "${PIPETUNE_DOCUMENTATION_DIR}"
  RENAME environment.example)
install(FILES packaging/player/mpd.conf packaging/player/upmpdcli.conf
  DESTINATION "${PIPETUNE_DOCUMENTATION_DIR}/player")
install(
  FILES docs/dsp-backends.md
  DESTINATION "${PIPETUNE_DOCUMENTATION_DIR}")
install(
  FILES "${CMAKE_CURRENT_SOURCE_DIR}/../packaging/copyright"
  DESTINATION "${PIPETUNE_DOCUMENTATION_DIR}")

if(BUILD_TESTING)
  add_executable(pipetune_measurement_store_tests test/measurement_store_test.cpp)
  target_include_directories(pipetune_measurement_store_tests PRIVATE src)
  target_link_libraries(pipetune_measurement_store_tests PRIVATE pipetune_core)
  add_test(NAME pipetune_measurement_store_tests COMMAND pipetune_measurement_store_tests)
  add_executable(pipetune_crosstalk_parity_runner test/crosstalk_parity_runner.cpp)
  target_link_libraries(pipetune_crosstalk_parity_runner PRIVATE pipetune_core)
  add_test(NAME pipetune_crosstalk_parity
    COMMAND ${PIPETUNE_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/test/crosstalk-parity.mjs
      $<TARGET_FILE:pipetune_crosstalk_parity_runner>
      ${PIPETUNE_EFFETUNE_DIR})
  set(PIPETUNE_DSP_BACKEND_COPY_COMMANDS)
  foreach(PIPETUNE_DSP_BACKEND_TARGET IN LISTS PIPETUNE_DSP_BACKEND_TARGETS)
    list(
      APPEND
      PIPETUNE_DSP_BACKEND_COPY_COMMANDS
      COMMAND
        "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_FILE:${PIPETUNE_DSP_BACKEND_TARGET}>"
        "${CMAKE_CURRENT_BINARY_DIR}/$<TARGET_FILE_NAME:${PIPETUNE_DSP_BACKEND_TARGET}>"
      COMMAND
        "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_FILE:${PIPETUNE_DSP_BACKEND_TARGET}>"
        "${CMAKE_BINARY_DIR}/pipetune-gtk-build/$<TARGET_FILE_NAME:${PIPETUNE_DSP_BACKEND_TARGET}>")
  endforeach()
  add_custom_target(
    pipetune_test_dsp_backend_copies ALL
    COMMAND
      "${CMAKE_COMMAND}" -E make_directory
      "${CMAKE_CURRENT_BINARY_DIR}"
      "${CMAKE_BINARY_DIR}/pipetune-gtk-build"
    ${PIPETUNE_DSP_BACKEND_COPY_COMMANDS}
    DEPENDS
      ${PIPETUNE_DSP_BACKEND_TARGETS}
    VERBATIM)
  add_dependencies(
    pipetune-dsp-benchmark
    pipetune_test_dsp_backend_copies)

  add_library(
    pipetune_dsp_backend_wrong_abi_fixture SHARED
    test/dsp_backend_fixture.c)
  target_include_directories(
    pipetune_dsp_backend_wrong_abi_fixture
    PRIVATE
      src
      "${PIPETUNE_EFFETUNE_DIR}/dsp/include")
  target_compile_definitions(
    pipetune_dsp_backend_wrong_abi_fixture
    PRIVATE PIPETUNE_FIXTURE_WRONG_ABI=1)

  add_library(
    pipetune_dsp_backend_missing_symbol_fixture SHARED
    test/dsp_backend_fixture.c)
  target_include_directories(
    pipetune_dsp_backend_missing_symbol_fixture
    PRIVATE
      src
      "${PIPETUNE_EFFETUNE_DIR}/dsp/include")

  add_executable(
    pipetune_dsp_backend_tests
    test/dsp_backend_test.cpp)
  target_include_directories(
    pipetune_dsp_backend_tests
    PRIVATE
      src
      "${PIPETUNE_EFFETUNE_DIR}/dsp/include")
  target_link_libraries(
    pipetune_dsp_backend_tests PRIVATE pipetune_core)
  add_dependencies(
    pipetune_dsp_backend_tests
    pipetune_test_dsp_backend_copies
    pipetune_dsp_backend_wrong_abi_fixture
    pipetune_dsp_backend_missing_symbol_fixture)
  if(MSVC)
    target_compile_options(pipetune_dsp_backend_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(
      pipetune_dsp_backend_tests
      PRIVATE -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(
    NAME pipetune_dsp_backend_tests
    COMMAND
      pipetune_dsp_backend_tests
      "$<TARGET_FILE:pipetune_effetune_dsp_scalar_shared>"
      "$<TARGET_FILE:pipetune_effetune_dsp_simd_shared>"
      "$<TARGET_FILE:pipetune_dsp_backend_wrong_abi_fixture>"
      "$<TARGET_FILE:pipetune_dsp_backend_missing_symbol_fixture>")

  add_test(
    NAME pipetune_native_dsp_architecture_tests
    COMMAND
      "${CMAKE_COMMAND}"
      -P
      "${CMAKE_CURRENT_SOURCE_DIR}/test/native_dsp_architecture_test.cmake")

  find_program(PIPETUNE_NM_EXECUTABLE nm REQUIRED)
  find_program(PIPETUNE_READELF_EXECUTABLE readelf REQUIRED)
  add_test(
    NAME pipetune_dsp_linkage
    COMMAND
      "${PIPETUNE_NODE_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/test/dsp-linkage.mjs"
      "$<TARGET_FILE:pipetune>"
      "${PIPETUNE_NM_EXECUTABLE}"
      "${PIPETUNE_READELF_EXECUTABLE}")

  add_executable(
    pipetune_effetune_backend_artifact_tests
    test/effetune_backend_artifact_test.cpp)
  target_include_directories(
    pipetune_effetune_backend_artifact_tests
    PRIVATE
      src
      "${PIPETUNE_EFFETUNE_DIR}/dsp/include")
  target_link_libraries(
    pipetune_effetune_backend_artifact_tests PRIVATE pipetune_core pipetune_asset_sfz "${CMAKE_DL_LIBS}")
  add_dependencies(
    pipetune_effetune_backend_artifact_tests
    ${PIPETUNE_DSP_BACKEND_TARGETS})
  if(MSVC)
    target_compile_options(
      pipetune_effetune_backend_artifact_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(
      pipetune_effetune_backend_artifact_tests
      PRIVATE -Wall -Wextra -Wpedantic -Werror)
  endif()
  set(PIPETUNE_DSP_BACKEND_ARTIFACT_TEST_ARGS)
  foreach(PIPETUNE_DSP_BACKEND_TARGET IN LISTS PIPETUNE_DSP_BACKEND_TARGETS)
    list(
      APPEND
      PIPETUNE_DSP_BACKEND_ARTIFACT_TEST_ARGS
      "$<TARGET_FILE:${PIPETUNE_DSP_BACKEND_TARGET}>")
  endforeach()
  add_test(
    NAME pipetune_effetune_backend_artifact_tests
    COMMAND
      pipetune_effetune_backend_artifact_tests
      ${PIPETUNE_EFFETUNE_DIR}/dsp/plugins/dynamics/auto_leveler/golden/case-008.f32
      ${PIPETUNE_EFFETUNE_DIR}/dsp/plugins/lofi/bluetooth_sbc_simulator/golden/case-001.f32
      ${PIPETUNE_EFFETUNE_DIR}/dsp/plugins/lofi/cassette_artifacts/golden/case-001.f32
      ${PIPETUNE_EFFETUNE_DIR}/dsp/plugins/lofi/tape_artifacts/golden/case-001.f32
      ${PIPETUNE_EFFETUNE_DIR}/dsp/plugins/lofi/vinyl_artifacts/golden/case-003.f32
      ${PIPETUNE_EFFETUNE_DIR}/dsp/plugins/restoration/click_remover/golden/case-006.f32
      ${PIPETUNE_EFFETUNE_DIR}/dsp/plugins/restoration/clip_restorer/golden/case-001.f32
      ${PIPETUNE_EFFETUNE_DIR}/dsp/plugins/restoration/noise_reduction/golden/case-003.f32
      ${PIPETUNE_DSP_BACKEND_ARTIFACT_TEST_ARGS})

  add_test(NAME pipetune_cli_help COMMAND pipetune --help)
  set_tests_properties(
    pipetune_cli_help PROPERTIES
    PASS_REGULAR_EXPRESSION "\\.effetune_preset")

  add_executable(pipetune_bootstrap_tests test/bootstrap_test.cpp)
  target_link_libraries(
    pipetune_bootstrap_tests
    PRIVATE pipetune_core pipetune_effetune_pffft_scalar)
  if(MSVC)
    target_compile_options(pipetune_bootstrap_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(
      pipetune_bootstrap_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(NAME pipetune_bootstrap_tests COMMAND pipetune_bootstrap_tests)

  add_executable(
    pipetune_startup_config_tests
    test/startup_config_test.cpp)
  target_link_libraries(pipetune_startup_config_tests PRIVATE pipetune_core)
  if(MSVC)
    target_compile_options(pipetune_startup_config_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(
      pipetune_startup_config_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(
    NAME pipetune_startup_config_tests
    COMMAND pipetune_startup_config_tests)

  add_executable(
    pipetune_sample_rate_tests
    test/sample_rate_test.cpp)
  target_link_libraries(pipetune_sample_rate_tests PRIVATE pipetune_core)
  if(MSVC)
    target_compile_options(pipetune_sample_rate_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(
      pipetune_sample_rate_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(
    NAME pipetune_sample_rate_tests
    COMMAND pipetune_sample_rate_tests)

  add_executable(
    pipetune_startup_pipeline_tests
    test/startup_pipeline_test.cpp)
  target_include_directories(pipetune_startup_pipeline_tests PRIVATE src)
  target_link_libraries(pipetune_startup_pipeline_tests PRIVATE pipetune_core)
  if(MSVC)
    target_compile_options(pipetune_startup_pipeline_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(
      pipetune_startup_pipeline_tests PRIVATE
      -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(
    NAME pipetune_startup_pipeline_tests
    COMMAND pipetune_startup_pipeline_tests)

  add_executable(
    pipetune_preset_pipeline_tests
    test/preset_pipeline_test.cpp)
  target_link_libraries(pipetune_preset_pipeline_tests PRIVATE pipetune_core)
  if(MSVC)
    target_compile_options(pipetune_preset_pipeline_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(
      pipetune_preset_pipeline_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(
    NAME pipetune_preset_pipeline_tests
    COMMAND pipetune_preset_pipeline_tests)

  add_executable(pipetune_attack_bass_tests test/attack_bass_test.cpp)
  target_link_libraries(pipetune_attack_bass_tests PRIVATE pipetune_core)
  target_compile_options(pipetune_attack_bass_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_test(NAME pipetune_attack_bass_tests COMMAND pipetune_attack_bass_tests)

  add_executable(pipetune_tonal_balance_tests test/tonal_balance_test.cpp)
  target_link_libraries(pipetune_tonal_balance_tests PRIVATE pipetune_core)
  target_compile_options(pipetune_tonal_balance_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_test(NAME pipetune_tonal_balance_tests COMMAND pipetune_tonal_balance_tests)

  add_executable(pipetune_asset_pipeline_driver test/asset_pipeline_driver.cpp)
  add_executable(pipetune_asset_lifecycle_tests test/asset_lifecycle_test.cpp)
  add_executable(pipetune_asset_cache_tests test/asset_cache_test.cpp)
  target_include_directories(pipetune_asset_cache_tests PRIVATE src asset-preparation "${PIPETUNE_EFFETUNE_DIR}/dsp/include")
  target_include_directories(pipetune_asset_cache_tests SYSTEM PRIVATE "${PIPETUNE_DEPS_DIR}/cardio/include")
  target_compile_definitions(pipetune_asset_cache_tests PRIVATE CARDIO_WITH_GLIB=1 CARDIO_WITH_GIO=1)
  target_link_libraries(pipetune_asset_cache_tests PRIVATE pipetune_core PkgConfig::ASSET_GIO pipetune_asset_ir)
  target_compile_options(pipetune_asset_cache_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_test(NAME pipetune_asset_cache_tests COMMAND pipetune_asset_cache_tests)
  add_executable(pipetune_asset_source_tests test/asset_source_test.cpp)
  target_link_libraries(pipetune_asset_source_tests PRIVATE pipetune_core)
  target_link_options(pipetune_asset_source_tests PRIVATE -Wl,--wrap=g_input_stream_read_async)
  target_include_directories(pipetune_asset_source_tests PRIVATE src "${PIPETUNE_EFFETUNE_DIR}/dsp/include")
  target_compile_options(pipetune_asset_source_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_test(NAME pipetune_asset_source_tests COMMAND pipetune_asset_source_tests)
  set_tests_properties(pipetune_asset_source_tests PROPERTIES ENVIRONMENT "G_DEBUG=fatal-criticals")
  set_tests_properties(pipetune_asset_cache_tests PROPERTIES ENVIRONMENT "G_DEBUG=fatal-criticals")
  target_link_libraries(pipetune_asset_lifecycle_tests PRIVATE pipetune_pipewire pipetune_core pipetune_control)
  target_include_directories(pipetune_asset_lifecycle_tests PRIVATE src "${PIPETUNE_EFFETUNE_DIR}/dsp/include")
  target_compile_options(pipetune_asset_lifecycle_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_dependencies(pipetune_asset_lifecycle_tests ${PIPETUNE_DSP_BACKEND_TARGETS})
  add_test(NAME pipetune_asset_lifecycle_tests COMMAND pipetune_asset_lifecycle_tests)
  set_tests_properties(pipetune_asset_lifecycle_tests PROPERTIES ENVIRONMENT "G_DEBUG=fatal-criticals")
  add_executable(pipetune_asset_audio_driver test/asset_audio_driver.cpp)
  add_executable(pipetune_ir_cache_driver test/ir_cache_driver.cpp)
  add_executable(pipetune_sfz_playback_driver test/sfz_playback_driver.cpp)
  target_include_directories(pipetune_sfz_playback_driver PRIVATE src "${PIPETUNE_EFFETUNE_DIR}/dsp/include")
  target_link_libraries(pipetune_sfz_playback_driver PRIVATE pipetune_core pipetune_asset_sfz)
  target_compile_options(pipetune_sfz_playback_driver PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_dependencies(pipetune_sfz_playback_driver ${PIPETUNE_DSP_BACKEND_TARGETS})

  add_executable(pipetune_sfz_runtime_tests test/sfz_runtime_test.cpp)
  target_include_directories(pipetune_sfz_runtime_tests PRIVATE src "${PIPETUNE_EFFETUNE_DIR}/dsp/include")
  target_link_libraries(pipetune_sfz_runtime_tests PRIVATE pipetune_pipewire)
  target_compile_options(pipetune_sfz_runtime_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_dependencies(pipetune_sfz_runtime_tests ${PIPETUNE_DSP_BACKEND_TARGETS})
  add_test(NAME pipetune_sfz_runtime_tests COMMAND pipetune_sfz_runtime_tests)
  target_include_directories(pipetune_ir_cache_driver PRIVATE src "${PIPETUNE_EFFETUNE_DIR}/dsp/include")
  target_link_libraries(pipetune_ir_cache_driver PRIVATE pipetune_core)
  target_compile_options(pipetune_ir_cache_driver PRIVATE -Wall -Wextra -Wpedantic -Werror)
  target_include_directories(pipetune_asset_audio_driver PRIVATE src asset-preparation)
  target_link_libraries(pipetune_asset_audio_driver PRIVATE pipetune_core)
  target_compile_options(pipetune_asset_audio_driver PRIVATE -Wall -Wextra -Wpedantic -Werror)
  target_link_libraries(pipetune_asset_pipeline_driver PRIVATE pipetune_core)
  target_compile_options(pipetune_asset_pipeline_driver PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_dependencies(pipetune_asset_pipeline_driver ${PIPETUNE_DSP_BACKEND_TARGETS})
  find_program(PIPETUNE_ASSET_NPM npm REQUIRED)
  find_program(PIPETUNE_ASSET_FFMPEG_EXECUTABLE ffmpeg REQUIRED)
  set(PIPETUNE_ASSET_TEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/asset-preparation/test")
  set(PIPETUNE_ASSET_INSTALL_STAMP "${PIPETUNE_ASSET_TEST_DIR}/node_modules/.pipetune-ci-stamp")
  add_custom_command(OUTPUT "${PIPETUNE_ASSET_INSTALL_STAMP}"
    COMMAND "${PIPETUNE_ASSET_NPM}" ci
    COMMAND "${CMAKE_COMMAND}" -E touch "${PIPETUNE_ASSET_INSTALL_STAMP}"
    WORKING_DIRECTORY "${PIPETUNE_ASSET_TEST_DIR}"
    DEPENDS "${PIPETUNE_ASSET_TEST_DIR}/package.json" "${PIPETUNE_ASSET_TEST_DIR}/package-lock.json"
    VERBATIM)
  add_custom_target(pipetune_asset_test_dependencies ALL DEPENDS "${PIPETUNE_ASSET_INSTALL_STAMP}")
  add_dependencies(pipetune_asset_pipeline_driver pipetune_asset_test_dependencies)
  add_test(NAME pipetune_asset_preparation_contracts
    COMMAND "${CMAKE_COMMAND}" -E env
      "PIPETUNE_ASSET_DRIVER=$<TARGET_FILE:pipetune_asset_pipeline_driver>"
      "PIPETUNE_IR_DRIVER=$<TARGET_FILE:pipetune_ir_preparation_driver>"
      "PIPETUNE_ROOM_DRIVER=$<TARGET_FILE:pipetune_room_preparation_driver>"
      "PIPETUNE_SFZ_DRIVER=$<TARGET_FILE:pipetune_sfz_preparation_driver>"
      "PIPETUNE_SFZ_PLAYBACK_DRIVER=$<TARGET_FILE:pipetune_sfz_playback_driver>"
      "PIPETUNE_IR_CACHE_DRIVER=$<TARGET_FILE:pipetune_ir_cache_driver>"
      "PIPETUNE_AUDIO_DRIVER=$<TARGET_FILE:pipetune_asset_audio_driver>"
      "PIPETUNE_FFMPEG_EXECUTABLE=${PIPETUNE_ASSET_FFMPEG_EXECUTABLE}"
      "PIPETUNE_EFFETUNE_SOURCE=${PIPETUNE_EFFETUNE_DIR}"
      "${PIPETUNE_ASSET_NPM}" test)
  set_tests_properties(pipetune_asset_preparation_contracts PROPERTIES
    WORKING_DIRECTORY "${PIPETUNE_ASSET_TEST_DIR}" TIMEOUT 300)

  add_executable(pipetune_effetune_integration_tests test/effetune_integration_test.cpp)
  target_include_directories(pipetune_effetune_integration_tests PRIVATE src "${PIPETUNE_EFFETUNE_DIR}/dsp/include")
  target_link_libraries(pipetune_effetune_integration_tests PRIVATE pipetune_core)
  target_compile_options(pipetune_effetune_integration_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_dependencies(pipetune_effetune_integration_tests pipetune_test_dsp_backend_copies)
  add_test(NAME pipetune_effetune_integration_tests COMMAND pipetune_effetune_integration_tests
    ${CMAKE_CURRENT_SOURCE_DIR}/test/presets/effetune-2.13/adaptive-original.effetune_preset)

  add_executable(pipetune_adaptive_prediction_tests test/adaptive_prediction_test.cpp)
  target_include_directories(pipetune_adaptive_prediction_tests PRIVATE src)
  target_link_libraries(pipetune_adaptive_prediction_tests PRIVATE pipetune_pipewire)
  target_compile_options(pipetune_adaptive_prediction_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_dependencies(pipetune_adaptive_prediction_tests ${PIPETUNE_DSP_BACKEND_TARGETS})
  add_test(NAME pipetune_adaptive_prediction_tests COMMAND pipetune_adaptive_prediction_tests
    ${CMAKE_CURRENT_SOURCE_DIR}/test/presets/effetune-2.13)

  add_executable(pipetune_cassette_artifacts_tests test/cassette_artifacts_test.cpp)
  target_link_libraries(pipetune_cassette_artifacts_tests PRIVATE pipetune_core)
  target_compile_options(pipetune_cassette_artifacts_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_dependencies(pipetune_cassette_artifacts_tests ${PIPETUNE_DSP_BACKEND_TARGETS})
  add_test(NAME pipetune_cassette_artifacts_tests COMMAND pipetune_cassette_artifacts_tests
    ${CMAKE_CURRENT_SOURCE_DIR}/test/presets/effetune-2.13)

  add_executable(pipetune_rhythm_analyzer_tests test/rhythm_analyzer_test.cpp)
  target_link_libraries(pipetune_rhythm_analyzer_tests PRIVATE pipetune_core)
  target_compile_options(pipetune_rhythm_analyzer_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_test(NAME pipetune_rhythm_analyzer_tests COMMAND pipetune_rhythm_analyzer_tests)

  add_executable(pipetune_effetune_211_regression_tests test/effetune_211_regression_test.cpp)
  target_link_libraries(pipetune_effetune_211_regression_tests PRIVATE pipetune_core)
  target_compile_options(pipetune_effetune_211_regression_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_test(NAME pipetune_effetune_211_regression_tests COMMAND pipetune_effetune_211_regression_tests)

  add_executable(pipetune_input_latency_alignment_tests test/input_latency_alignment_test.cpp)
  target_link_libraries(pipetune_input_latency_alignment_tests PRIVATE pipetune_core)
  target_compile_options(pipetune_input_latency_alignment_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_test(NAME pipetune_input_latency_alignment_tests COMMAND pipetune_input_latency_alignment_tests)

  add_executable(pipetune_bass_management_parity_runner test/bass_management_parity_runner.cpp)
  target_include_directories(pipetune_bass_management_parity_runner PRIVATE src "${PIPETUNE_EFFETUNE_DIR}/dsp/include")
  target_link_libraries(pipetune_bass_management_parity_runner PRIVATE pipetune_core)
  target_compile_options(pipetune_bass_management_parity_runner PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_test(NAME pipetune_bass_management_parity
    COMMAND ${PIPETUNE_NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test/bass-management-parity.mjs
      $<TARGET_FILE:pipetune_bass_management_parity_runner> ${PIPETUNE_EFFETUNE_DIR})

  add_executable(pipetune_bass_management_tests test/bass_management_test.cpp)
  target_link_libraries(pipetune_bass_management_tests PRIVATE pipetune_core)
  target_compile_options(pipetune_bass_management_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_test(NAME pipetune_bass_management_tests COMMAND pipetune_bass_management_tests)

  add_executable(
    pipetune_audio_bridge_tests
    test/audio_bridge_test.cpp)
  target_include_directories(pipetune_audio_bridge_tests PRIVATE src)
  target_link_libraries(pipetune_audio_bridge_tests PRIVATE pipetune_core)
  if(MSVC)
    target_compile_options(pipetune_audio_bridge_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(
      pipetune_audio_bridge_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(
    NAME pipetune_audio_bridge_tests
    COMMAND pipetune_audio_bridge_tests)

  add_executable(
    pipetune_filter_graph_properties_tests
    test/filter_graph_properties_test.cpp)
  target_include_directories(
    pipetune_filter_graph_properties_tests PRIVATE src)
  target_link_libraries(
    pipetune_filter_graph_properties_tests PRIVATE pipetune_pipewire)
  if(MSVC)
    target_compile_options(
      pipetune_filter_graph_properties_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(
      pipetune_filter_graph_properties_tests
      PRIVATE -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(
    NAME pipetune_filter_graph_properties_tests
    COMMAND pipetune_filter_graph_properties_tests)

  add_executable(
    pipetune_input_telemetry_tests
    test/input_telemetry_test.cpp)
  target_include_directories(pipetune_input_telemetry_tests PRIVATE src)
  target_link_libraries(
    pipetune_input_telemetry_tests PRIVATE pipetune_pipewire)
  if(MSVC)
    target_compile_options(pipetune_input_telemetry_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(
      pipetune_input_telemetry_tests PRIVATE
      -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(
    NAME pipetune_input_telemetry_tests
    COMMAND pipetune_input_telemetry_tests)

  add_executable(
    pipetune_active_preset_file_monitor_tests
    test/active_preset_file_monitor_test.cpp)
  target_include_directories(
    pipetune_active_preset_file_monitor_tests PRIVATE src)
  target_link_libraries(
    pipetune_active_preset_file_monitor_tests PRIVATE pipetune_pipewire)
  if(MSVC)
    target_compile_options(
      pipetune_active_preset_file_monitor_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(
      pipetune_active_preset_file_monitor_tests
      PRIVATE -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(
    NAME pipetune_active_preset_file_monitor_tests
    COMMAND pipetune_active_preset_file_monitor_tests)

  add_executable(
    pipetune_pipewire_pipeline_tests
    test/pipewire_pipeline_test.cpp)
  target_include_directories(pipetune_pipewire_pipeline_tests PRIVATE src)
  target_link_libraries(
    pipetune_pipewire_pipeline_tests PRIVATE pipetune_pipewire)
  if(MSVC)
    target_compile_options(pipetune_pipewire_pipeline_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(
      pipetune_pipewire_pipeline_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
  endif()
  find_program(PIPETUNE_PIPEWIRE_EXECUTABLE pipewire REQUIRED)
  find_program(PIPETUNE_WIREPLUMBER_EXECUTABLE wireplumber REQUIRED)
  add_test(NAME pipetune_remote_control
    COMMAND ${PIPETUNE_NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test/pipewire-pipeline.mjs
      ${PIPETUNE_PIPEWIRE_EXECUTABLE} ${PIPETUNE_WIREPLUMBER_EXECUTABLE} ${PIPETUNE_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/test/remote-control.mjs $<TARGET_FILE:pipetune>
      $<TARGET_FILE:pipetune_asset_pipeline_driver>)
  find_program(PIPETUNE_PW_CAT_EXECUTABLE pw-cat REQUIRED)
  add_test(
    NAME pipetune_pipewire_pipeline_tests
    COMMAND ${PIPETUNE_NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test/pipewire-pipeline.mjs
      ${PIPETUNE_PIPEWIRE_EXECUTABLE} ${PIPETUNE_WIREPLUMBER_EXECUTABLE} $<TARGET_FILE:pipetune_pipewire_pipeline_tests>)
  set_tests_properties(
    pipetune_pipewire_pipeline_tests PROPERTIES TIMEOUT 30)

  add_executable(
    pipetune_command_line_tests
    test/command_line_test.cpp)
  target_include_directories(pipetune_command_line_tests PRIVATE src)
  target_link_libraries(
    pipetune_command_line_tests PRIVATE pipetune_pipewire)
  if(MSVC)
    target_compile_options(pipetune_command_line_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(
      pipetune_command_line_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(
    NAME pipetune_command_line_tests
    COMMAND pipetune_command_line_tests)

  add_executable(
    pipetune_config_reset_command_tests
    test/config_reset_command_test.cpp)
  target_include_directories(
    pipetune_config_reset_command_tests PRIVATE src)
  target_link_libraries(
    pipetune_config_reset_command_tests PRIVATE pipetune_pipewire)
  if(MSVC)
    target_compile_options(
      pipetune_config_reset_command_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(
      pipetune_config_reset_command_tests PRIVATE
      -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(
    NAME pipetune_config_reset_command_tests
    COMMAND pipetune_config_reset_command_tests)

  add_executable(
    pipetune_bypass_command_tests
    test/bypass_command_test.cpp)
  target_include_directories(pipetune_bypass_command_tests PRIVATE src)
  target_link_libraries(
    pipetune_bypass_command_tests
    PRIVATE pipetune_pipewire Threads::Threads)
  if(MSVC)
    target_compile_options(pipetune_bypass_command_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(
      pipetune_bypass_command_tests PRIVATE
      -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(
    NAME pipetune_bypass_command_tests
    COMMAND pipetune_bypass_command_tests)

  add_executable(
    pipetune_process_runner_tests
    test/process_runner_test.cpp)
  target_include_directories(pipetune_process_runner_tests PRIVATE src)
  target_link_libraries(pipetune_process_runner_tests PRIVATE pipetune_pipewire)
  if(MSVC)
    target_compile_options(pipetune_process_runner_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(
      pipetune_process_runner_tests PRIVATE
      -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(
    NAME pipetune_process_runner_tests
    COMMAND pipetune_process_runner_tests)

  add_executable(
    pipetune_autostart_override_tests
    test/autostart_override_test.cpp)
  target_include_directories(pipetune_autostart_override_tests PRIVATE src)
  target_link_libraries(
    pipetune_autostart_override_tests PRIVATE pipetune_pipewire)
  if(MSVC)
    target_compile_options(pipetune_autostart_override_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(
      pipetune_autostart_override_tests PRIVATE
      -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(
    NAME pipetune_autostart_override_tests
    COMMAND pipetune_autostart_override_tests)

  add_executable(
    pipetune_user_setup_tests
    test/user_setup_test.cpp)
  target_include_directories(pipetune_user_setup_tests PRIVATE src)
  target_link_libraries(
    pipetune_user_setup_tests PRIVATE pipetune_pipewire)
  if(MSVC)
    target_compile_options(pipetune_user_setup_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(
      pipetune_user_setup_tests PRIVATE
      -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(
    NAME pipetune_user_setup_tests
    COMMAND pipetune_user_setup_tests)

  add_executable(pipetune_output_inventory_observer_tests test/output_inventory_observer_test.cpp)
  target_include_directories(pipetune_output_inventory_observer_tests PRIVATE src)
  target_link_libraries(pipetune_output_inventory_observer_tests PRIVATE pipetune_pipewire PkgConfig::PIPEWIRE)
  target_compile_options(pipetune_output_inventory_observer_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_test(NAME pipetune_output_inventory
    COMMAND ${PIPETUNE_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/test/output-inventory.mjs
      ${PIPETUNE_PIPEWIRE_EXECUTABLE} $<TARGET_FILE:pipetune>
      $<TARGET_FILE:pipetune_output_inventory_observer_tests>)
  set_tests_properties(pipetune_output_inventory PROPERTIES TIMEOUT 30)
  add_executable(pipetune_output_profile_inventory_tests test/output_profile_inventory_test.cpp)
  add_executable(pipetune_output_inventory_generation_tests test/output_inventory_generation_test.cpp)
  target_include_directories(pipetune_output_inventory_generation_tests PRIVATE src)
  target_link_libraries(pipetune_output_inventory_generation_tests PRIVATE pipetune_pipewire PkgConfig::PIPEWIRE)
  target_compile_options(pipetune_output_inventory_generation_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_test(NAME pipetune_output_inventory_generation COMMAND pipetune_output_inventory_generation_tests)
  target_include_directories(pipetune_output_profile_inventory_tests PRIVATE src)
  target_link_libraries(pipetune_output_profile_inventory_tests PRIVATE pipetune_pipewire PkgConfig::PIPEWIRE)
  target_compile_options(pipetune_output_profile_inventory_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_test(NAME pipetune_output_profile_inventory
    COMMAND ${PIPETUNE_NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test/output-profile-inventory.mjs
      ${PIPETUNE_PIPEWIRE_EXECUTABLE} $<TARGET_FILE:pipetune_device_presentation_fixture>
      $<TARGET_FILE:pipetune_output_profile_inventory_tests>)
  set_tests_properties(pipetune_output_profile_inventory PROPERTIES TIMEOUT 35)
  add_test(NAME pipetune_output_profile_inventory_policy_routes
    COMMAND ${PIPETUNE_NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test/output-profile-inventory.mjs
      ${PIPETUNE_PIPEWIRE_EXECUTABLE} $<TARGET_FILE:pipetune_device_presentation_fixture>
      $<TARGET_FILE:pipetune_output_profile_inventory_tests> policy)
  set_tests_properties(pipetune_output_profile_inventory_policy_routes PROPERTIES TIMEOUT 35)
  add_executable(pipetune_output_configuration_tests test/output_configuration_test.cpp)
  target_link_libraries(pipetune_output_configuration_tests PRIVATE pipetune_core)
  target_compile_options(pipetune_output_configuration_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_test(NAME pipetune_output_configuration_tests COMMAND pipetune_output_configuration_tests)
  add_executable(pipetune_output_timing_tests test/output_timing_test.cpp)
  target_include_directories(pipetune_output_timing_tests PRIVATE src)
  target_link_libraries(pipetune_output_timing_tests PRIVATE pipetune_pipewire)
  target_compile_options(pipetune_output_timing_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_test(NAME pipetune_output_timing_tests COMMAND pipetune_output_timing_tests)
  find_program(PIPETUNE_PW_CLI_EXECUTABLE pw-cli REQUIRED)
  find_program(PIPETUNE_PW_DUMP_EXECUTABLE pw-dump REQUIRED)
  find_program(PIPETUNE_PW_LINK_EXECUTABLE pw-link REQUIRED)
  add_test(NAME pipetune_device_presentation
    COMMAND ${PIPETUNE_NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test/device-presentation.mjs
      ${PIPETUNE_PIPEWIRE_EXECUTABLE} ${PIPETUNE_WIREPLUMBER_EXECUTABLE}
      $<TARGET_FILE:pipetune_device_presentation_fixture>
      $<TARGET_FILE_DIR:pipetune_presentation>
      ${PIPETUNE_PIPEWIRE_MODULE_DIR} ${PIPETUNE_PW_DUMP_EXECUTABLE} ${PIPETUNE_PW_CLI_EXECUTABLE}
      $<TARGET_FILE:pipetune_device_route_probe>)
  set_tests_properties(pipetune_device_presentation PROPERTIES TIMEOUT 45)
  add_test(NAME pipetune_device_presentation_pcm
    COMMAND ${PIPETUNE_NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test/device-presentation.mjs
      ${PIPETUNE_PIPEWIRE_EXECUTABLE} ${PIPETUNE_WIREPLUMBER_EXECUTABLE}
      $<TARGET_FILE:pipetune_device_presentation_fixture>
      $<TARGET_FILE_DIR:pipetune_presentation>
      ${PIPETUNE_PIPEWIRE_MODULE_DIR} ${PIPETUNE_PW_DUMP_EXECUTABLE} ${PIPETUNE_PW_CLI_EXECUTABLE}
      $<TARGET_FILE:pipetune_device_route_probe> ${PIPETUNE_PW_CAT_EXECUTABLE} ${PIPETUNE_PW_LINK_EXECUTABLE} --pcm)
  set_tests_properties(pipetune_device_presentation_pcm PROPERTIES TIMEOUT 60)
  find_program(PIPETUNE_PW_DUMP_EXECUTABLE pw-dump REQUIRED)
  find_program(PIPETUNE_PULSE_EXECUTABLE pipewire-pulse REQUIRED)
  pkg_check_modules(PULSE REQUIRED IMPORTED_TARGET libpulse)
  add_executable(pipetune_pulse_volume_control test/pulse_volume_control.cpp)
  target_link_libraries(pipetune_pulse_volume_control PRIVATE PkgConfig::PULSE)
  target_compile_options(pipetune_pulse_volume_control PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_test(NAME pipetune_product-direct-device-volume-pulse
    COMMAND ${PIPETUNE_NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test/multi-device-output.mjs
      ${PIPETUNE_PIPEWIRE_EXECUTABLE} ${PIPETUNE_WIREPLUMBER_EXECUTABLE}
      $<TARGET_FILE:pipetune_product_output_tests> product-direct-device-volume-pulse
      $<TARGET_FILE:pipetune_wireplumber_policy_fixture> "" "" ""
      $<TARGET_FILE_DIR:pipetune_presentation> ${PIPETUNE_PIPEWIRE_MODULE_DIR}
      ${PIPETUNE_PULSE_EXECUTABLE} $<TARGET_FILE:pipetune_pulse_volume_control>)
  set_tests_properties(pipetune_product-direct-device-volume-pulse PROPERTIES TIMEOUT 45)
  add_executable(pipetune_desktop_output_probe test/desktop_output_probe.c)
  target_link_libraries(pipetune_desktop_output_probe PRIVATE PkgConfig::PULSE)
  target_compile_options(pipetune_desktop_output_probe PRIVATE -Wall -Wextra -Werror)
  add_test(NAME pipetune_desktop_output_visibility COMMAND
    ${PIPETUNE_NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test/device-presentation.mjs
    ${PIPETUNE_PIPEWIRE_EXECUTABLE} ${PIPETUNE_WIREPLUMBER_EXECUTABLE}
    $<TARGET_FILE:pipetune_device_presentation_fixture> $<TARGET_FILE_DIR:pipetune_presentation>
    ${PIPETUNE_PIPEWIRE_MODULE_DIR} ${PIPETUNE_PW_DUMP_EXECUTABLE} ${PIPETUNE_PW_CLI_EXECUTABLE}
    $<TARGET_FILE:pipetune_device_route_probe> ${PIPETUNE_PW_CAT_EXECUTABLE} ${PIPETUNE_PW_LINK_EXECUTABLE}
    $<TARGET_FILE:pipetune_wireplumber_policy_fixture> ${PIPETUNE_PULSE_EXECUTABLE}
    $<TARGET_FILE:pipetune_desktop_output_probe> --desktop)
  set_tests_properties(pipetune_desktop_output_visibility PROPERTIES TIMEOUT 60)
  add_executable(pipetune_pulse_output_probe tools/pulse-output-probe.cpp)
  target_link_libraries(pipetune_pulse_output_probe PRIVATE PkgConfig::PULSE)
  target_compile_options(pipetune_pulse_output_probe PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_executable(
    pipetune_multi_device_output_probe
    tools/multi-device-output-probe.cpp)
  target_link_libraries(
    pipetune_multi_device_output_probe PRIVATE pipetune_pipewire PkgConfig::PIPEWIRE)
  target_include_directories(pipetune_multi_device_output_probe PRIVATE src)
  target_compile_options(
    pipetune_multi_device_output_probe PRIVATE
    -Wall -Wextra -Wpedantic -Werror)
  add_executable(pipetune_product_output_tests test/product_output_test.cpp test/product_pcm_trace.cpp)
  target_link_libraries(pipetune_product_output_tests PRIVATE pipetune_pipewire PkgConfig::PIPEWIRE ${CMAKE_DL_LIBS})
  target_include_directories(pipetune_product_output_tests PRIVATE src)
  target_link_options(pipetune_product_output_tests PRIVATE -Wl,--wrap=pw_stream_connect -Wl,--export-dynamic)
  target_compile_options(pipetune_product_output_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_test(NAME pipetune_product-pcm-trace COMMAND pipetune_product_output_tests trace verify)
  add_test(NAME pipetune_product-latency-observer COMMAND pipetune_product_output_tests latency-observer verify)
  foreach(scenario product-mode-volume product-output-change-route-policy product-output-profile-restore-failure-route-policy product-output-profile-settle-input-route-policy product-output-profile-unavailable-route-policy product-matrix-realtime product-matrix-freewheel-one-output product-sfz-classic-realtime product-sfz-event-realtime product-matrix-freewheel-delayed-observer product-matrix-freewheel-fail-pcm product-matrix-freewheel-fail-disconnect product-matrix-freewheel-fail-timeout product-matrix-freewheel-fail-cancel product-matrix-freewheel-fail-runtime-exit product-matrix-freewheel-fail-before-source product-matrix-freewheel product-direct product-direct-device-volume product-direct-device-volume-single product-direct-device-volume-reject product-direct-device-volume-restore-reject product-direct-device-volume-reconnect product-direct-device-volume-restart product-direct-device-volume-crash product-direct-device-volume-offline-crash product-bypass product-matrix product-slots product-sixteen product-volume product-disconnected product-reconnect product-profile product-restart product-restart-mute product-latency product-latency-units product-latency-reconnect product-time-alignment product-sfz-classic product-sfz-event product-controls product-output-clock product-output-clock-alt product-output-clock-recovery product-output-clock-unavailable product-output-change product-output-profile-unknown product-output-profile-shutdown product-output-profile-restore-failure product-output-profile-unavailable product-output-profile-settle-input product-output-timeout product-output-status product-output-status-single product-output-recovery product-preset-meters product-source-resume product-source-resume-single product-source-resume-room product-source-resume-queued product-output-change-delayed-input product-audio-cancel)
    add_test(NAME pipetune_${scenario}
      COMMAND ${PIPETUNE_NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test/multi-device-output.mjs
        ${PIPETUNE_PIPEWIRE_EXECUTABLE} ${PIPETUNE_WIREPLUMBER_EXECUTABLE}
        $<TARGET_FILE:pipetune_product_output_tests> ${scenario}
        $<TARGET_FILE:pipetune_wireplumber_policy_fixture> $<TARGET_FILE:pipetune_device_presentation_fixture> "" ""
        $<TARGET_FILE_DIR:pipetune_presentation> ${PIPETUNE_PIPEWIRE_MODULE_DIR})
    set_tests_properties(pipetune_${scenario} PROPERTIES TIMEOUT 45)
  endforeach()
  foreach(scenario product-virtual-one-output product-virtual-reconnect product-virtual-sole-reconnect
                   product-virtual-crash product-virtual-cli product-direct-virtual)
    add_test(NAME pipetune_${scenario}
      COMMAND ${PIPETUNE_NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test/multi-device-output.mjs
        ${PIPETUNE_PIPEWIRE_EXECUTABLE} ${PIPETUNE_WIREPLUMBER_EXECUTABLE}
        $<TARGET_FILE:pipetune_product_output_tests> ${scenario}
        "" "" "" $<TARGET_FILE:pipetune>)
    set_tests_properties(pipetune_${scenario} PROPERTIES TIMEOUT 60)
  endforeach()
  # This case includes two reconnect restorations and mapped PCM.
  set_tests_properties(pipetune_product-output-change pipetune_product-output-change-route-policy PROPERTIES TIMEOUT 90)
  foreach(scenario product-daemon product-daemon-volume product-daemon-volume-zero)
    add_test(
      NAME pipetune_${scenario}
      COMMAND ${PIPETUNE_NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test/multi-device-output.mjs
        ${PIPETUNE_PIPEWIRE_EXECUTABLE} ${PIPETUNE_WIREPLUMBER_EXECUTABLE}
        $<TARGET_FILE:pipetune_product_output_tests> ${scenario}
        $<TARGET_FILE:pipetune_wireplumber_policy_fixture> "" "" $<TARGET_FILE:pipetune>
        $<TARGET_FILE_DIR:pipetune_presentation> ${PIPETUNE_PIPEWIRE_MODULE_DIR})
    set_tests_properties(pipetune_${scenario} PROPERTIES TIMEOUT 45)
  endforeach()
  add_test(
    NAME pipetune_multi_device_output
    COMMAND
      ${PIPETUNE_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/test/multi-device-output.mjs
      ${PIPETUNE_PIPEWIRE_EXECUTABLE}
      ${PIPETUNE_WIREPLUMBER_EXECUTABLE}
      $<TARGET_FILE:pipetune_multi_device_output_probe>)
  set_tests_properties(pipetune_multi_device_output PROPERTIES TIMEOUT 60)
  add_test(
    NAME pipetune_multi_device_reconnect
    COMMAND
      ${PIPETUNE_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/test/multi-device-output.mjs
      ${PIPETUNE_PIPEWIRE_EXECUTABLE}
      ${PIPETUNE_WIREPLUMBER_EXECUTABLE}
      $<TARGET_FILE:pipetune_multi_device_output_probe>
      reconnect)
  set_tests_properties(pipetune_multi_device_reconnect PROPERTIES TIMEOUT 60)
  add_test(
    NAME pipetune_multi_device_volume
    COMMAND
      ${PIPETUNE_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/test/multi-device-output.mjs
      ${PIPETUNE_PIPEWIRE_EXECUTABLE}
      ${PIPETUNE_WIREPLUMBER_EXECUTABLE}
      $<TARGET_FILE:pipetune_multi_device_output_probe>
      volume)
  set_tests_properties(pipetune_multi_device_volume PROPERTIES TIMEOUT 60)
  foreach(scenario IN ITEMS latency latency-off latency-change latency-reconnect)
    add_test(
      NAME pipetune_multi_device_${scenario}
      COMMAND
        ${PIPETUNE_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/test/multi-device-output.mjs
        ${PIPETUNE_PIPEWIRE_EXECUTABLE}
        ${PIPETUNE_WIREPLUMBER_EXECUTABLE}
        $<TARGET_FILE:pipetune_multi_device_output_probe>
        ${scenario})
    set_tests_properties(pipetune_multi_device_${scenario} PROPERTIES TIMEOUT 60)
  endforeach()
  foreach(scenario policy-pulse policy-pulse-volume)
    add_test(
      NAME pipetune_multi_device_${scenario}
      COMMAND
        ${PIPETUNE_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/test/multi-device-output.mjs
        ${PIPETUNE_PIPEWIRE_EXECUTABLE}
        ${PIPETUNE_WIREPLUMBER_EXECUTABLE}
        $<TARGET_FILE:pipetune_multi_device_output_probe>
        ${scenario}
        $<TARGET_FILE:pipetune_wireplumber_policy_fixture>
        ${PIPETUNE_PULSE_EXECUTABLE}
        $<TARGET_FILE:pipetune_pulse_output_probe>)
    set_tests_properties(pipetune_multi_device_${scenario} PROPERTIES TIMEOUT 60)
  endforeach()
  add_executable(
    pipetune_wireplumber_policy_fixture
    test/wireplumber_policy_fixture.cpp)
  target_include_directories(
    pipetune_wireplumber_policy_fixture PRIVATE src)
  target_link_libraries(
    pipetune_wireplumber_policy_fixture PRIVATE pipetune_pipewire)
  foreach(scenario policy policy-volume policy-reconnect policy-visibility policy-dual-sink policy-recovery
      policy-defaults policy-defaults-empty policy-defaults-external policy-defaults-equivalent policy-defaults-recovery
      policy-restart policy-restart-volume policy-restart-mute)
    add_test(
      NAME pipetune_multi_device_${scenario}
      COMMAND
        ${PIPETUNE_NODE_EXECUTABLE}
        ${CMAKE_CURRENT_SOURCE_DIR}/test/multi-device-output.mjs
        ${PIPETUNE_PIPEWIRE_EXECUTABLE}
        ${PIPETUNE_WIREPLUMBER_EXECUTABLE}
        $<TARGET_FILE:pipetune_multi_device_output_probe>
        ${scenario}
        $<TARGET_FILE:pipetune_wireplumber_policy_fixture>)
    set_tests_properties(pipetune_multi_device_${scenario} PROPERTIES TIMEOUT 60)
  endforeach()
  if(MSVC)
    target_compile_options(
      pipetune_wireplumber_policy_fixture PRIVATE /W4 /WX)
  else()
    target_compile_options(
      pipetune_wireplumber_policy_fixture PRIVATE
      -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(
    NAME pipetune_wireplumber_endpoint_rescan
    COMMAND
      ${PIPETUNE_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/test/wireplumber-endpoint-rescan.mjs
      ${PIPETUNE_PIPEWIRE_EXECUTABLE}
      ${PIPETUNE_WIREPLUMBER_EXECUTABLE}
      ${PIPETUNE_PW_CAT_EXECUTABLE}
      ${PIPETUNE_PW_DUMP_EXECUTABLE}
      $<TARGET_FILE:pipetune_wireplumber_policy_fixture>)
  set_tests_properties(
    pipetune_wireplumber_endpoint_rescan
    PROPERTIES
      SKIP_RETURN_CODE 77
      TIMEOUT 30)

  add_executable(pipetune_output_command_tests test/output_command_test.cpp)
  target_include_directories(pipetune_output_command_tests PRIVATE src)
  target_link_libraries(pipetune_output_command_tests PRIVATE pipetune_pipewire)
  target_compile_options(pipetune_output_command_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_test(NAME pipetune_output_command_tests COMMAND pipetune_output_command_tests)

  add_executable(
    pipetune_rate_command_tests
    test/rate_command_test.cpp)
  target_include_directories(pipetune_rate_command_tests PRIVATE src)
  target_link_libraries(
    pipetune_rate_command_tests PRIVATE pipetune_pipewire)
  if(MSVC)
    target_compile_options(pipetune_rate_command_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(
      pipetune_rate_command_tests PRIVATE
      -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(
    NAME pipetune_rate_command_tests
    COMMAND pipetune_rate_command_tests)

  add_executable(
    pipetune_dsp_backend_command_tests
    test/dsp_backend_command_test.cpp)
  target_include_directories(
    pipetune_dsp_backend_command_tests PRIVATE src)
  target_link_libraries(
    pipetune_dsp_backend_command_tests PRIVATE pipetune_pipewire)
  add_dependencies(
    pipetune_dsp_backend_command_tests
    pipetune_test_dsp_backend_copies)
  if(MSVC)
    target_compile_options(
      pipetune_dsp_backend_command_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(
      pipetune_dsp_backend_command_tests PRIVATE
      -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(
    NAME pipetune_dsp_backend_command_tests
    COMMAND pipetune_dsp_backend_command_tests)

  add_executable(
    pipetune_pipewire_buffer_io_tests
    test/pipewire_buffer_io_test.cpp)
  target_include_directories(
    pipetune_pipewire_buffer_io_tests PRIVATE src)
  target_link_libraries(
    pipetune_pipewire_buffer_io_tests
    PRIVATE pipetune_pipewire PkgConfig::PIPEWIRE)
  if(MSVC)
    target_compile_options(
      pipetune_pipewire_buffer_io_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(
      pipetune_pipewire_buffer_io_tests PRIVATE
      -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(
    NAME pipetune_pipewire_buffer_io_tests
    COMMAND pipetune_pipewire_buffer_io_tests
      ${CMAKE_CURRENT_SOURCE_DIR}/test/presets/stereo-to-four.effetune_preset)

  add_executable(
    pipetune_pipewire_latency_tests
    test/pipewire_latency_test.cpp)
  target_include_directories(pipetune_pipewire_latency_tests PRIVATE src)
  target_link_libraries(
    pipetune_pipewire_latency_tests
    PRIVATE pipetune_pipewire PkgConfig::PIPEWIRE)
  if(MSVC)
    target_compile_options(pipetune_pipewire_latency_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(
      pipetune_pipewire_latency_tests PRIVATE
      -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(
    NAME pipetune_pipewire_latency_tests
    COMMAND pipetune_pipewire_latency_tests)

  add_executable(
    pipetune_pipewire_stream_flags_tests
    test/pipewire_stream_flags_test.cpp)
  target_include_directories(
    pipetune_pipewire_stream_flags_tests PRIVATE src)
  target_link_libraries(
    pipetune_pipewire_stream_flags_tests PRIVATE PkgConfig::PIPEWIRE)
  if(MSVC)
    target_compile_options(
      pipetune_pipewire_stream_flags_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(
      pipetune_pipewire_stream_flags_tests PRIVATE
      -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(
    NAME pipetune_pipewire_stream_flags_tests
    COMMAND pipetune_pipewire_stream_flags_tests)

  add_executable(
    pipetune_sample_rate_converter_tests
    test/sample_rate_converter_test.cpp)
  target_include_directories(
    pipetune_sample_rate_converter_tests PRIVATE src)
  target_link_libraries(
    pipetune_sample_rate_converter_tests PRIVATE pipetune_pipewire)
  if(MSVC)
    target_compile_options(
      pipetune_sample_rate_converter_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(
      pipetune_sample_rate_converter_tests PRIVATE
      -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(
    NAME pipetune_sample_rate_converter_tests
    COMMAND pipetune_sample_rate_converter_tests)

  add_executable(
    pipetune_dsp_pipeline_slot_tests
    test/dsp_pipeline_slot_test.cpp)
  target_include_directories(pipetune_dsp_pipeline_slot_tests PRIVATE src)
  target_link_libraries(
    pipetune_dsp_pipeline_slot_tests PRIVATE pipetune_pipewire Threads::Threads)
  if(MSVC)
    target_compile_options(pipetune_dsp_pipeline_slot_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(
      pipetune_dsp_pipeline_slot_tests PRIVATE
      -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(
    NAME pipetune_dsp_pipeline_slot_tests
    COMMAND pipetune_dsp_pipeline_slot_tests)

  add_executable(
    pipetune_dsp_backend_runtime_tests
    test/dsp_backend_runtime_test.cpp)
  target_include_directories(
    pipetune_dsp_backend_runtime_tests PRIVATE src)
  target_link_libraries(
    pipetune_dsp_backend_runtime_tests PRIVATE pipetune_pipewire)
  add_dependencies(
    pipetune_dsp_backend_runtime_tests
    pipetune_test_dsp_backend_copies)
  if(MSVC)
    target_compile_options(
      pipetune_dsp_backend_runtime_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(
      pipetune_dsp_backend_runtime_tests PRIVATE
      -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(
    NAME pipetune_dsp_backend_runtime_tests
    COMMAND pipetune_dsp_backend_runtime_tests)

  add_executable(
    pipetune_control_protocol_tests
    test/control_protocol_test.cpp)
  target_link_libraries(
    pipetune_control_protocol_tests PRIVATE pipetune_control)
  if(MSVC)
    target_compile_options(pipetune_control_protocol_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(
      pipetune_control_protocol_tests PRIVATE
      -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(
    NAME pipetune_control_protocol_tests
    COMMAND pipetune_control_protocol_tests)

  add_executable(
    pipetune_control_socket_tests
    test/control_socket_test.cpp)
  target_link_libraries(
    pipetune_control_socket_tests PRIVATE pipetune_control Threads::Threads)
  if(MSVC)
    target_compile_options(pipetune_control_socket_tests PRIVATE /W4 /WX)
  else()
    target_compile_options(
      pipetune_control_socket_tests PRIVATE
      -Wall -Wextra -Wpedantic -Werror)
  endif()
  add_test(
    NAME pipetune_control_socket_tests
    COMMAND pipetune_control_socket_tests)

  add_executable(
    pipetune_param_packer_runner
    test/param_packer_runner.cpp)
  target_include_directories(pipetune_param_packer_runner PRIVATE src)
  target_link_libraries(pipetune_param_packer_runner PRIVATE pipetune_core)
  if(MSVC)
    target_compile_options(pipetune_param_packer_runner PRIVATE /W4 /WX)
  else()
    target_compile_options(
      pipetune_param_packer_runner PRIVATE -Wall -Wextra -Wpedantic -Werror)
  endif()

  add_test(
    NAME pipetune_parameter_packer_parity
    COMMAND
      ${PIPETUNE_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/test/parameter-packer-parity.mjs
      $<TARGET_FILE:pipetune_param_packer_runner>
      ${PIPETUNE_EFFETUNE_DIR})

  add_test(
    NAME pipetune_effetune_native_parity
    COMMAND
      ${PIPETUNE_NODE_EXECUTABLE}
      ${PIPETUNE_EFFETUNE_DIR}/tools/dsp-parity/run.mjs
      --native
      --root ${PIPETUNE_EFFETUNE_DIR}
      --native-runner
      ${CMAKE_CURRENT_BINARY_DIR}/effetune-dsp/effetune-dsp-parity-runner)

  add_test(
    NAME pipetune_dsp_backend_benchmark
    COMMAND
      ${PIPETUNE_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/test/dsp-backend-benchmark.mjs
      $<TARGET_FILE:pipetune-dsp-benchmark>
      ${PIPETUNE_EFFETUNE_DIR}/presets/processor/bbe.effetune_preset)

  find_program(PIPETUNE_SYSTEMD_ANALYZE_EXECUTABLE systemd-analyze REQUIRED)
  add_test(
    NAME pipetune_install_layout
    COMMAND
      ${PIPETUNE_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/test/install-layout.mjs
      ${CMAKE_COMMAND}
      ${CMAKE_BINARY_DIR}
      ${PIPETUNE_SYSTEMD_ANALYZE_EXECUTABLE}
      ${CMAKE_INSTALL_PREFIX}
      ${CMAKE_INSTALL_BINDIR}
      ${PIPETUNE_SYSTEMD_USER_UNIT_DIR}
      ${CMAKE_INSTALL_LIBDIR}
      ${PIPETUNE_DOCUMENTATION_DIR}
      ${CMAKE_CURRENT_BINARY_DIR}/pipetune.test.service
      ${PIPETUNE_PIPEWIRE_MODULE_DIR})

  add_test(
    NAME pipetune_component_build
    COMMAND
      ${PIPETUNE_NODE_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/test/component-build.mjs
      ${CMAKE_COMMAND}
      ${CMAKE_CURRENT_SOURCE_DIR}
      $<TARGET_FILE:pipetune>
      $<TARGET_FILE:pipetune_effetune_backend_artifact_tests>)
  set_tests_properties(
    pipetune_component_build PROPERTIES TIMEOUT 1800)
endif()
