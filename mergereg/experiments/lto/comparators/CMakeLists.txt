add_library(ReferenceMergingSources OBJECT
  src/IPO/FunctionMerging.cpp
  src/Scalar/BranchFusion.cpp
  src/Scalar/HybridBranchFusion.cpp
  src/CFMelder/CFMelder.cpp
  src/CFMelder/CFMelderUtils.cpp
  src/CFMelder/RegionAnalyzer.cpp
  src/CFMelder/RegionMelder.cpp
  src/CFMelder/RegionReplicator.cpp)
set_target_properties(ReferenceMergingSources PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden)
target_compile_features(ReferenceMergingSources PRIVATE cxx_std_17)
target_include_directories(ReferenceMergingSources PRIVATE include)
target_include_directories(ReferenceMergingSources SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
target_link_libraries(ReferenceMergingSources PRIVATE LLVM)
add_library(HybridMergingLTO MODULE HybridMergingLTO.cpp)
set_target_properties(HybridMergingLTO PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET hidden)
target_compile_features(HybridMergingLTO PRIVATE cxx_std_17)
target_include_directories(HybridMergingLTO PRIVATE include)
target_include_directories(HybridMergingLTO SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
target_link_libraries(HybridMergingLTO PRIVATE ReferenceMergingSources LLVM)
if(MERGEREG_ENABLE_REFERENCE_SEARCH)
  target_link_libraries(MergeRegLTO PRIVATE ReferenceMergingSources)
  target_compile_definitions(MergeRegLTO PRIVATE MERGEREG_HAVE_REFERENCE_SEARCH)
endif()
