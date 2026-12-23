# The CMake package Binaryen does not install: its library, where bober.pkg installed it.
cmake_minimum_required(VERSION 3.20)
project(binaryen NONE)
install(FILES binaryenConfig.cmake DESTINATION lib/cmake/binaryen)
