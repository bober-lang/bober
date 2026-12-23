# What lld.cpp and src/backend/llvm.bob link: LLD, LLVM, whose C API is in many of its libraries, and lldb, whose
# libraries LLVM's package leaves out, and on macOS what lldb needs of the system.
include(CMakeFindDependencyMacro)
find_dependency(LLD CONFIG)
include("${CMAKE_CURRENT_LIST_DIR}/bober-lldTargets.cmake")
file(GLOB lldb "${LLVM_LIBRARY_DIRS}/liblldb*.a")
target_link_libraries(bober-lld INTERFACE lldELF lldMachO ${lldb} ${LLVM_AVAILABLE_LIBS})
if(APPLE)
	target_link_libraries(bober-lld INTERFACE "-framework CoreFoundation" "-framework Foundation"
		"-framework CoreServices" "-framework Security" compression objc)
endif()
