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
