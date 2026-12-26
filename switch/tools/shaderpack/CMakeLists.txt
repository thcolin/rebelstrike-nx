# shaderpack: Aurora's pipeline rows to the DKSH the console would compile for them, on this machine.
# Run by switch/builder/make-shaderpack.py; see its header for the inputs.
#   cmake -S switch/tools/shaderpack -B build-switch-shaderpack -G Ninja && ninja -C build-switch-shaderpack shaderpack
# Aurora's shader generator, Tint and uam are built from the very trees the NRO is: the staged Aurora
# (build-switch/aurora-deko, switch/build.sh), ref/dawn with prepare-deko.py's edits, and switch/uam.
cmake_minimum_required(VERSION 3.25)
get_filename_component(_repo "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
include("${_repo}/switch/cmake/DawnOptionsDeko.cmake")
project(shaderpack C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

set(AURORA "${_repo}/build-switch/aurora-deko" CACHE PATH "Staged Aurora")
set(DEPS "${_repo}/build-switch/_deps" CACHE PATH "The Switch build's fetched dependencies")
set(DAWN "${_repo}/ref/dawn" CACHE PATH "Patched Dawn source")
foreach(_dir "${AURORA}/lib/gx" "${DEPS}/fmt-src" "${DEPS}/xxhash-src" "${DEPS}/tracy-src" "${DAWN}/src/tint")
  if(NOT EXISTS "${_dir}")
    message(FATAL_ERROR "${_dir} is missing: run switch/build.sh once in this worktree (RL_NX_DEKO=1)")
  endif()
endforeach()

add_subdirectory("${DAWN}" dawn EXCLUDE_FROM_ALL)
add_subdirectory("${_repo}/switch/uam" uam EXCLUDE_FROM_ALL)
find_package(ZLIB REQUIRED)

set(_dk "${_repo}/switch/deko")
add_executable(shaderpack shaderpack.cpp
  "${_dk}/shader_translate.cpp" "${_dk}/dksh_file.cpp"
  "${AURORA}/lib/gx/pipeline.cpp" "${AURORA}/lib/gx/gx.cpp" "${AURORA}/lib/gx/shader.cpp"
  "${AURORA}/lib/gx/shader_info.cpp" "${AURORA}/lib/gx/uber.cpp" "${AURORA}/lib/gx/attr_fmt.cpp"
  "${AURORA}/lib/gfx/clear.cpp"
  "${DEPS}/fmt-src/src/format.cc" "${DEPS}/xxhash-src/xxhash.c")
target_include_directories(shaderpack PRIVATE "${_dk}" "${AURORA}/lib" "${AURORA}/include" "${DAWN}"
  "${DEPS}/fmt-src/include" "${DEPS}/xxhash-src" "${DEPS}/tracy-src/public" "${_repo}/ref/SDL-dusklight/include")
target_compile_definitions(shaderpack PRIVATE AURORA AURORA_ENABLE_GX TARGET_PC=1 WEBGPU_DAWN NDEBUG)
target_compile_options(shaderpack PRIVATE -O2 -w -ffunction-sections -fdata-sections)
target_link_libraries(shaderpack PRIVATE tint_lang_glsl_writer tint_lang_wgsl_reader tint_lang_wgsl_inspector
  tint_api dawn_proc absl_flat_hash_map absl_flat_hash_set uamlib ZLIB::ZLIB)
# Only the shader generation of those Aurora files is reachable from main(); the rest of them (GX state,
# recording) refers to parts of Aurora that are not linked, and goes away with its section.
if(APPLE)
  target_link_options(shaderpack PRIVATE -Wl,-dead_strip)
else()
  target_link_options(shaderpack PRIVATE -Wl,--gc-sections)
endif()
