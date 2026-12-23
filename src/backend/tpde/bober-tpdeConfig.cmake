# With the libraries of TPDE, which installs no package.
include("${CMAKE_CURRENT_LIST_DIR}/bober-tpdeTargets.cmake")
foreach(name tpde fadec disarm64)
	find_library(TPDE_${name} ${name} REQUIRED)
	target_link_libraries(bober-tpde INTERFACE "${TPDE_${name}}")
endforeach()
