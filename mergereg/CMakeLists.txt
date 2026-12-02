cmake_minimum_required(VERSION 3.20)
project(MergeReg LANGUAGES C CXX)

find_package(LLVM 23.1.6 REQUIRED CONFIG)
if(NOT LLVM_VERSION_MAJOR EQUAL 23)
  message(FATAL_ERROR "MergeReg requires LLVM 23.1.6 or a newer LLVM 23 release")
endif()

add_executable(mergereg MergeReg.cpp)
target_compile_features(mergereg PRIVATE cxx_std_17)
target_include_directories(mergereg SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
add_definitions(${LLVM_DEFINITIONS})
if(TARGET LLVM)
  target_link_libraries(mergereg PRIVATE LLVM)
else()
  llvm_map_components_to_libnames(llvm_libs Core IRReader Passes TransformUtils
    Object AllTargetsCodeGens AllTargetsAsmParsers AllTargetsDescs AllTargetsInfos)
  target_link_libraries(mergereg PRIVATE ${llvm_libs})
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND TARGET LLVM)
  option(MERGEREG_ENABLE_REFERENCE_SEARCH "Build the HyFM and HyBF search ablation" OFF)
  add_library(MergeRegLTO MODULE MergeReg.cpp)
  set_target_properties(MergeRegLTO PROPERTIES PREFIX "")
  target_compile_definitions(MergeRegLTO PRIVATE MERGEREG_LTO_PLUGIN)
  target_compile_features(MergeRegLTO PRIVATE cxx_std_17)
  target_include_directories(MergeRegLTO SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
  target_link_libraries(MergeRegLTO PRIVATE LLVM)
  add_subdirectory(experiments/lto/comparators EXCLUDE_FROM_ALL)
endif()

enable_testing()
find_program(LLVM_OPT opt HINTS "${LLVM_TOOLS_BINARY_DIR}" NO_DEFAULT_PATH)
find_program(LLVM_LLI lli HINTS "${LLVM_TOOLS_BINARY_DIR}" NO_DEFAULT_PATH)
find_program(LLVM_FILECHECK FileCheck HINTS "${LLVM_TOOLS_BINARY_DIR}" NO_DEFAULT_PATH)
if(LLVM_OPT AND LLVM_LLI AND LLVM_FILECHECK)
  if("AArch64" IN_LIST LLVM_TARGETS_TO_BUILD)
    set(size_test_target arm64-apple-macosx)
  endif()
  add_test(NAME region-merging
    COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/run.sh"
      "$<TARGET_FILE:mergereg>" "${LLVM_OPT}" "${LLVM_LLI}" "${LLVM_FILECHECK}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests" "${CMAKE_CURRENT_BINARY_DIR}"
      "${size_test_target}")
endif()

if(TARGET MergeRegLTO)
  find_program(LLVM_CLANG clang HINTS "${LLVM_TOOLS_BINARY_DIR}" NO_DEFAULT_PATH)
  find_program(LLVM_LLD ld.lld HINTS "${LLVM_TOOLS_BINARY_DIR}" NO_DEFAULT_PATH)
  find_program(LLVM_SIZE llvm-size HINTS "${LLVM_TOOLS_BINARY_DIR}" NO_DEFAULT_PATH)
  if(LLVM_CLANG AND LLVM_LLD AND LLVM_SIZE)
    add_test(NAME full-lto-merge
      COMMAND sh "${CMAKE_CURRENT_SOURCE_DIR}/tests/lto.sh"
        "${LLVM_CLANG}" "${LLVM_LLD}" "$<TARGET_FILE:MergeRegLTO>" "${LLVM_SIZE}"
        "$<BOOL:${MERGEREG_ENABLE_REFERENCE_SEARCH}>")
  endif()
endif()
