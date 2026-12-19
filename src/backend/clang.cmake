# How bober.pkg builds bober's C++, after bober's defaults: by clang, with the sysroot's libc++, on macOS its SDK's, rather
# than clang's own headers, which it finds first, linking by LLD with compiler-rt's builtins and libunwind.
set(CMAKE_C_COMPILER clang)
set(CMAKE_CXX_COMPILER clang++)
# Map the checkout in __FILE__ here too. This toolchain is part of each library's build stamp, so cached objects
# built against the previous sysroot's C++ headers are rebuilt with the new runtimes.
get_filename_component(bober_root "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(CMAKE_C_FLAGS_INIT "-ffile-prefix-map=\"${bober_root}\"=/bober")
set(CMAKE_CXX_FLAGS_INIT "${CMAKE_C_FLAGS_INIT} -nostdinc++ -isystem ${CMAKE_SYSROOT}${CMAKE_OSX_SYSROOT}/usr/include/c++/v1")
string(APPEND CMAKE_EXE_LINKER_FLAGS_INIT " -fuse-ld=lld -rtlib=compiler-rt -unwindlib=libunwind -stdlib=libc++")
