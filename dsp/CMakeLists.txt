# SPDX-License-Identifier: BSL-1.0

# Binaural rendering (docs/SPEC.md 5.9): what runs in the router's process. No Core Audio, no files.
add_library(vspk-dsp STATIC
  src/convolver.cpp
  src/head.cpp
  src/hrtf.cpp
  src/import_process.cpp
  src/ir_builder.cpp
  src/offline.cpp
  src/render_settings.cpp
  src/room.cpp)
target_compile_options(vspk-dsp PRIVATE ${VSPK_LIBRARY_OPTIONS})
# processor.h and realtime.h are the router's.
target_include_directories(vspk-dsp PUBLIC src "${CMAKE_SOURCE_DIR}/router/src")
target_link_libraries(vspk-dsp PUBLIC vspk-protocol "-framework Accelerate")
if(VSPK_HAS_FUNCTION_EFFECTS)
  target_compile_options(vspk-dsp PUBLIC -Wfunction-effects)
endif()

# Reads SOFA files. For the command import-hrtf only: nothing else may call libmysofa.
add_library(vspk-sofa STATIC src/sofa.cpp)
target_link_libraries(vspk-sofa PUBLIC vspk-dsp PRIVATE mysofa)

# Made the files in data/. Not part of the product.
add_executable(vspk-convert-sadie tools/convert_sadie.cpp)
target_link_libraries(vspk-convert-sadie PRIVATE vspk-dsp)

# Material for listening tests, see listening.sh next to it. Not part of the product.
add_executable(vspk-listening tools/listening.cpp "${CMAKE_SOURCE_DIR}/cli/wav.cpp"
  "${CMAKE_SOURCE_DIR}/cli/wav_reader.cpp")
target_include_directories(vspk-listening PRIVATE "${CMAKE_SOURCE_DIR}/cli")

add_subdirectory(tests)
