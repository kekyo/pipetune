include_guard(GLOBAL)

# GNU as uses @ for ARM comments, so adapt only the generated ELF directives.
# Keep the upstream generator and its binary-model validation authoritative.
function(pipetune_configure_effetune_tree_models NATIVE_PROCESSOR)
  if(NOT NATIVE_PROCESSOR MATCHES "^(arm|armv[5-8].*)$")
    return()
  endif()
  find_program(PIPETUNE_TREE_MODEL_NPX_EXECUTABLE npx REQUIRED)
  set(template "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../tools/arm-tree-model.fc")
  get_target_property(model_sources effetune_tree_models SOURCES)
  set(adapted_sources)
  set(previous_adapted)
  foreach(source IN LISTS model_sources)
    if(source MATCHES "\\.S$")
      set(adapted "${source}.arm.S")
      add_custom_command(
        OUTPUT "${adapted}"
        COMMAND "${PIPETUNE_TREE_MODEL_NPX_EXECUTABLE}"
                --yes --package=funcity-cli@1.5.0 --package=funcity@1.5.0
                --package=commander@12.1.0
                funcity --no-rc -D "input=${source}" -D "output=${adapted}"
                run -i "${template}"
        # First-use npx installs share a cache. Serialize these conversions so
        # parallel builds cannot unpack the same tool packages concurrently.
        DEPENDS "${source}" "${template}" ${previous_adapted}
        COMMENT "Adapting analyzer model assembly for ARM"
        VERBATIM)
      list(APPEND adapted_sources "${adapted}")
      set(previous_adapted "${adapted}")
    else()
      list(APPEND adapted_sources "${source}")
    endif()
  endforeach()
  set_property(TARGET effetune_tree_models PROPERTY SOURCES "${adapted_sources}")
endfunction()

# Resolves the target processor while accounting for a compiler ABI that is
# narrower than the host kernel reported by CMAKE_SYSTEM_PROCESSOR.
function(
  pipetune_resolve_native_processor
  OUTPUT_VARIABLE
  SYSTEM_PROCESSOR
  POINTER_SIZE)
  string(TOLOWER "${SYSTEM_PROCESSOR}" resolved_processor)

  if("${POINTER_SIZE}" STREQUAL "4")
    if(resolved_processor MATCHES "^(x86_64|amd64)$")
      set(resolved_processor "i686")
    elseif(resolved_processor MATCHES "^(aarch64|arm64)$")
      set(resolved_processor "armv7l")
    endif()
  endif()

  set(${OUTPUT_VARIABLE} "${resolved_processor}" PARENT_SCOPE)
endfunction()

# SFZ's cache schema requires eight-byte alignment for 64-bit members. i686
# GCC defaults to four bytes. Keep the entire native C++ implementation and its
# linked native tests consistent, including PrepareInfo shared by kernels.
# PipeTune's exported boundary uses opaque handles, scalars, byte arrays and
# uint32-only structs; no affected C++ or transport struct crosses that boundary.
# https://gcc.gnu.org/onlinedocs/gcc/x86-Options.html#index-malign-double
function(pipetune_configure_effetune_native_layout TARGET_NAME SCOPE NATIVE_PROCESSOR)
  if(NATIVE_PROCESSOR MATCHES "^(i[3-6]86|x86)$")
    target_compile_options(${TARGET_NAME} ${SCOPE}
      "$<$<COMPILE_LANG_AND_ID:CXX,GNU>:-malign-double>")
  endif()
endfunction()

# EffeTune's Tube Simulator keeps its GNU f64x2 helpers within one translation
# unit. On 32-bit x86 GCC reports their file-local calling convention as a
# psABI warning even though no vector type crosses a library ABI boundary.
function(
  pipetune_configure_effetune_tube_source
  SOURCE_PATH
  NATIVE_PROCESSOR)
  if(NATIVE_PROCESSOR MATCHES "^(i[3-6]86|x86)$")
    set_property(
      SOURCE "${SOURCE_PATH}"
      ${ARGN}
      APPEND
      PROPERTY COMPILE_OPTIONS
               "$<$<COMPILE_LANG_AND_ID:CXX,GNU>:-Wno-psabi>")
  endif()
endfunction()

# The native Tube test exercises f64x2 arithmetic directly. Its i686 test
# translation unit needs SSE2 for that path and matching scalar arithmetic.
function(
  pipetune_configure_effetune_tube_test_source
  SOURCE_PATH
  NATIVE_PROCESSOR)
  if(NATIVE_PROCESSOR MATCHES "^(i[3-6]86|x86)$")
    set_property(
      SOURCE "${SOURCE_PATH}"
      ${ARGN}
      APPEND
      PROPERTY COMPILE_OPTIONS
               "$<$<COMPILE_LANG_AND_ID:CXX,GNU>:-msse2>"
               "$<$<COMPILE_LANG_AND_ID:CXX,GNU>:-mfpmath=sse>")
  endif()
endfunction()

# EffeTune accesses MXCSR directly on native x86. GCC's i686 baseline does not
# enable those SSE instructions, so scope the required option to engine.cpp and
# leave the scalar backend's floating-point and vectorization policy unchanged.
function(
  pipetune_configure_effetune_mxcsr_source
  SOURCE_PATH
  NATIVE_PROCESSOR)
  if(NATIVE_PROCESSOR MATCHES "^(i[3-6]86|x86)$")
    set_property(
      SOURCE "${SOURCE_PATH}"
      ${ARGN}
      APPEND
      PROPERTY COMPILE_OPTIONS
               "$<$<COMPILE_LANG_AND_ID:CXX,GNU>:-msse>")
  endif()
endfunction()

function(
  pipetune_configure_native_variant_target
  TARGET_NAME
  VARIANT_NAME
  NATIVE_PROCESSOR)
  target_compile_options(
    ${TARGET_NAME}
    PRIVATE
      $<$<AND:$<CONFIG:Release>,$<COMPILE_LANG_AND_ID:C,GNU>>:-ftree-vectorize>
      $<$<AND:$<CONFIG:Release>,$<COMPILE_LANG_AND_ID:CXX,GNU>>:-ftree-vectorize>)

  if(NATIVE_PROCESSOR MATCHES "^(x86_64|amd64)$")
    # The x86-64 architectural baseline already includes SSE2.
  elseif(NATIVE_PROCESSOR MATCHES "^(i[3-6]86|x86)$")
    target_compile_options(${TARGET_NAME} PRIVATE -msse2 -mfpmath=sse)
  elseif(NATIVE_PROCESSOR MATCHES "^(aarch64|arm64)$")
    target_compile_definitions(${TARGET_NAME} PRIVATE PFFFT_ENABLE_NEON=1)
  elseif(NATIVE_PROCESSOR MATCHES "^(arm|armv[5-8].*)$")
    target_compile_definitions(${TARGET_NAME} PRIVATE PFFFT_ENABLE_NEON=1)
    target_compile_options(${TARGET_NAME} PRIVATE -mfpu=neon)
  elseif(NATIVE_PROCESSOR MATCHES "^riscv64")
    target_compile_options(
      ${TARGET_NAME} PRIVATE -march=rv64gcv -mabi=lp64d)
  else()
    message(
      FATAL_ERROR
      "Unsupported native SIMD backend architecture: ${NATIVE_PROCESSOR}")
  endif()

  if(VARIANT_NAME STREQUAL "X86_64_V3")
    if(NOT NATIVE_PROCESSOR MATCHES "^(x86_64|amd64|i[3-6]86|x86)$")
      message(FATAL_ERROR "x86-64-v3 backend requested for a non-x86 target")
    endif()
    target_compile_options(${TARGET_NAME} PRIVATE -march=x86-64-v3)
  elseif(VARIANT_NAME STREQUAL "X86_64_V4")
    if(NOT NATIVE_PROCESSOR MATCHES "^(x86_64|amd64)$")
      message(FATAL_ERROR "x86-64-v4 backend requested for a non-amd64 target")
    endif()
    target_compile_options(${TARGET_NAME} PRIVATE -march=x86-64-v4)
  elseif(VARIANT_NAME STREQUAL "ARM64_SVE")
    if(NOT NATIVE_PROCESSOR MATCHES "^(aarch64|arm64)$")
      message(FATAL_ERROR "Arm64 SVE backend requested for a non-arm64 target")
    endif()
    target_compile_options(
      ${TARGET_NAME} PRIVATE -march=armv8-a+sve -msve-vector-bits=scalable)
  elseif(NOT VARIANT_NAME STREQUAL "SIMD_BASELINE")
    message(FATAL_ERROR "Unknown native SIMD backend variant: ${VARIANT_NAME}")
  endif()
endfunction()

function(
  pipetune_add_native_pffft
  TARGET_NAME
  VARIANT_NAME
  NATIVE_PROCESSOR
  EFFETUNE_DSP_DIR)
  add_library(
    ${TARGET_NAME} STATIC
    "${EFFETUNE_DSP_DIR}/vendor/pffft/src/pffft.c"
    "${EFFETUNE_DSP_DIR}/vendor/pffft/src/pffft_common.c")
  target_include_directories(
    ${TARGET_NAME}
    PUBLIC "${EFFETUNE_DSP_DIR}/vendor/pffft/include/pffft"
    PRIVATE "${EFFETUNE_DSP_DIR}/vendor/pffft/src")
  target_compile_definitions(${TARGET_NAME} PUBLIC PFFFT_STATIC_DEFINE=1)
  # Keep FFTs usable in live Debug graphs while retaining debug information.
  target_compile_options(${TARGET_NAME} PRIVATE $<$<CONFIG:Debug>:-Og>)
  if(VARIANT_NAME STREQUAL "SCALAR")
    target_compile_definitions(${TARGET_NAME} PRIVATE PFFFT_SIMD_DISABLE=1)
  else()
    pipetune_configure_native_variant_target(
      ${TARGET_NAME} ${VARIANT_NAME} ${NATIVE_PROCESSOR})
  endif()
  set_target_properties(
    ${TARGET_NAME}
    PROPERTIES
      C_STANDARD 11
      C_STANDARD_REQUIRED ON
      C_EXTENSIONS OFF
      C_VISIBILITY_PRESET hidden
      POSITION_INDEPENDENT_CODE ON)
  target_link_libraries(${TARGET_NAME} PUBLIC m)
endfunction()

function(
  pipetune_add_native_shared_backend
  TARGET_NAME
  OUTPUT_NAME
  PFFFT_TARGET
  VARIANT_NAME
  VARIANT_ID
  NATIVE_PROCESSOR
  DSP_SOURCES
  OUTPUT_DIRECTORY)
  set(backend_abi_source
      "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/effetune_backend_abi.c")
  set(backend_asset_bridge_source
      "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/effetune_backend_asset_bridge.cpp")
  set(backend_export_map
      "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/effetune_backend_exports.map")
  add_library(
    ${TARGET_NAME} SHARED
    ${DSP_SOURCES}
    "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/effetune_live.cpp"
    "${backend_abi_source}"
    "${backend_asset_bridge_source}")
  get_target_property(dsp_includes effetune_dsp_core INCLUDE_DIRECTORIES)
  target_include_directories(
    ${TARGET_NAME} PRIVATE ${dsp_includes} "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src")
  target_link_libraries(
    ${TARGET_NAME} PRIVATE ${PFFFT_TARGET} effetune_tree_models)
  pipetune_configure_effetune_native_layout(${TARGET_NAME} PRIVATE "${NATIVE_PROCESSOR}")
  target_compile_definitions(
    ${TARGET_NAME}
    PRIVATE
      PIPETUNE_EFFETUNE_BACKEND_VARIANT=${VARIANT_ID}
      $<$<CONFIG:Debug>:ET_DEBUG_BUILD=1>)
  if(NOT VARIANT_NAME STREQUAL "SCALAR")
    target_compile_definitions(${TARGET_NAME} PRIVATE ET_SIMD=1)
  endif()
  target_compile_options(
    ${TARGET_NAME}
    PRIVATE
      # Unoptimized note analysis can miss a live graph's processing deadline.
      # -Og retains Debug symbols and the ET_DEBUG_BUILD allocation checks.
      $<$<CONFIG:Debug>:-Og>
      -Wall
      -Wextra
      -Wpedantic
      -Werror
      $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>
      $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>)
  if(NOT VARIANT_NAME STREQUAL "SCALAR")
    pipetune_configure_native_variant_target(
      ${TARGET_NAME} ${VARIANT_NAME} ${NATIVE_PROCESSOR})
  endif()
  set_target_properties(
    ${TARGET_NAME}
    PROPERTIES
      C_STANDARD 11
      C_STANDARD_REQUIRED ON
      C_EXTENSIONS OFF
      CXX_STANDARD 20
      CXX_STANDARD_REQUIRED ON
      CXX_EXTENSIONS OFF
      C_VISIBILITY_PRESET hidden
      CXX_VISIBILITY_PRESET hidden
      VISIBILITY_INLINES_HIDDEN YES
      POSITION_INDEPENDENT_CODE ON
      OUTPUT_NAME "${OUTPUT_NAME}"
      LIBRARY_OUTPUT_DIRECTORY "${OUTPUT_DIRECTORY}")
  set_property(
    TARGET ${TARGET_NAME}
    APPEND
    PROPERTY LINK_DEPENDS "${backend_export_map}")
  target_link_options(
    ${TARGET_NAME}
    PRIVATE
      "LINKER:--no-undefined"
      "LINKER:--version-script=${backend_export_map}")
endfunction()

# Builds PipeTune-owned native shared artifacts from an unmodified EffeTune
# source tree and returns the architecture-applicable target list.
function(
  pipetune_add_effetune_native_backends
  EFFETUNE_DSP_DIR
  OUTPUT_DIRECTORY
  OUTPUT_VARIABLE)
  if(EMSCRIPTEN OR MSVC OR NOT UNIX)
    message(
      FATAL_ERROR
      "Native shared DSP backends require a non-Emscripten Unix GCC toolchain")
  endif()

  pipetune_resolve_native_processor(
    native_processor
    "${CMAKE_SYSTEM_PROCESSOR}"
    "${CMAKE_SIZEOF_VOID_P}")

  # Use the native core's production sources for every CPU variant. The upstream
  # static library also includes a test kernel when BUILD_TESTING is enabled.
  get_target_property(core_sources effetune_dsp_core SOURCES)
  set(test_directory "${EFFETUNE_DSP_DIR}/test")
  set(dsp_sources)
  foreach(source IN LISTS core_sources)
    cmake_path(ABSOLUTE_PATH source BASE_DIRECTORY "${EFFETUNE_DSP_DIR}" NORMALIZE)
    cmake_path(IS_PREFIX test_directory "${source}" is_test)
    if(is_test)
      continue()
    endif()
    list(APPEND dsp_sources "${source}")

    # Source properties are directory-scoped. Preserve the native rounding
    # policy, platform workarounds and registry dependency in the shared builds.
    foreach(property IN ITEMS COMPILE_OPTIONS OBJECT_DEPENDS)
      get_source_file_property(value "${source}" TARGET_DIRECTORY effetune_dsp_core ${property})
      if(value)
        set_property(SOURCE "${source}" APPEND PROPERTY ${property} "${value}")
      endif()
    endforeach()
  endforeach()

  if(native_processor MATCHES "^(i[3-6]86|x86)$")
    # SFZ and its shared note analysis require IEEE-width intermediates. The
    # current i386 distribution (Debian trixie) already requires SSE2. Scope the
    # math policy to these new kernels; PFFFT and other Scalar kernels keep their
    # established implementations.
    set_property(
      SOURCE
        "${EFFETUNE_DSP_DIR}/plugins/analyzer/note_spectrogram/kernel.cpp"
        "${EFFETUNE_DSP_DIR}/plugins/others/sfz_note_player/kernel.cpp"
        "${EFFETUNE_DSP_DIR}/plugins/others/soundfont_player/kernel.cpp"
      APPEND PROPERTY COMPILE_OPTIONS
        "$<$<COMPILE_LANG_AND_ID:CXX,GNU>:-msse2;-mfpmath=sse>")
  endif()

  pipetune_add_native_pffft(
    pipetune_effetune_pffft_scalar
    SCALAR
    "${native_processor}"
    "${EFFETUNE_DSP_DIR}")
  pipetune_add_native_pffft(
    pipetune_effetune_pffft_simd
    SIMD_BASELINE
    "${native_processor}"
    "${EFFETUNE_DSP_DIR}")
  pipetune_add_native_shared_backend(
    pipetune_effetune_dsp_scalar_shared
    "effetune-dsp-scalar"
    pipetune_effetune_pffft_scalar
    SCALAR
    PIPETUNE_EFFETUNE_BACKEND_VARIANT_SCALAR
    "${native_processor}"
    "${dsp_sources}"
    "${OUTPUT_DIRECTORY}")
  pipetune_add_native_shared_backend(
    pipetune_effetune_dsp_simd_shared
    "effetune-dsp-simd"
    pipetune_effetune_pffft_simd
    SIMD_BASELINE
    PIPETUNE_EFFETUNE_BACKEND_VARIANT_SIMD_BASELINE
    "${native_processor}"
    "${dsp_sources}"
    "${OUTPUT_DIRECTORY}")

  set(
    backend_targets
    pipetune_effetune_dsp_scalar_shared
    pipetune_effetune_dsp_simd_shared)

  if(native_processor MATCHES "^(x86_64|amd64|i[3-6]86|x86)$")
    pipetune_add_native_pffft(
      pipetune_effetune_pffft_x86_64_v3
      X86_64_V3
      "${native_processor}"
      "${EFFETUNE_DSP_DIR}")
    pipetune_add_native_shared_backend(
      pipetune_effetune_dsp_x86_64_v3_shared
      "effetune-dsp-simd-x86-64-v3"
      pipetune_effetune_pffft_x86_64_v3
      X86_64_V3
      PIPETUNE_EFFETUNE_BACKEND_VARIANT_X86_64_V3
      "${native_processor}"
      "${dsp_sources}"
      "${OUTPUT_DIRECTORY}")
    list(APPEND backend_targets pipetune_effetune_dsp_x86_64_v3_shared)
  endif()

  if(native_processor MATCHES "^(x86_64|amd64)$")
    pipetune_add_native_pffft(
      pipetune_effetune_pffft_x86_64_v4
      X86_64_V4
      "${native_processor}"
      "${EFFETUNE_DSP_DIR}")
    pipetune_add_native_shared_backend(
      pipetune_effetune_dsp_x86_64_v4_shared
      "effetune-dsp-simd-x86-64-v4"
      pipetune_effetune_pffft_x86_64_v4
      X86_64_V4
      PIPETUNE_EFFETUNE_BACKEND_VARIANT_X86_64_V4
      "${native_processor}"
      "${dsp_sources}"
      "${OUTPUT_DIRECTORY}")
    list(APPEND backend_targets pipetune_effetune_dsp_x86_64_v4_shared)
  endif()

  if(native_processor MATCHES "^(aarch64|arm64)$")
    pipetune_add_native_pffft(
      pipetune_effetune_pffft_arm64_sve
      ARM64_SVE
      "${native_processor}"
      "${EFFETUNE_DSP_DIR}")
    pipetune_add_native_shared_backend(
      pipetune_effetune_dsp_arm64_sve_shared
      "effetune-dsp-simd-arm64-sve"
      pipetune_effetune_pffft_arm64_sve
      ARM64_SVE
      PIPETUNE_EFFETUNE_BACKEND_VARIANT_ARM64_SVE
      "${native_processor}"
      "${dsp_sources}"
      "${OUTPUT_DIRECTORY}")
    list(APPEND backend_targets pipetune_effetune_dsp_arm64_sve_shared)
  endif()

  set(${OUTPUT_VARIABLE} ${backend_targets} PARENT_SCOPE)
endfunction()
