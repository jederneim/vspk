# SPDX-License-Identifier: BSL-1.0
add_library(mysofa STATIC
  src/hdf/btree.c
  src/hdf/dataobject.c
  src/hdf/fractalhead.c
  src/hdf/gcol.c
  src/hdf/gunzip.c
  src/hdf/superblock.c
  src/hrtf/check.c
  src/hrtf/reader.c
  src/hrtf/tools.c)
target_include_directories(mysofa SYSTEM PUBLIC src/hrtf config)
target_compile_options(mysofa PRIVATE -w)
target_link_libraries(mysofa PUBLIC z)
