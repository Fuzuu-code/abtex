cmake_minimum_required(VERSION 3.18)
project(abtex)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(LSPLT lsplt_src/lsplt/src/main/jni)

add_library(abtex SHARED
  main.cpp
  ${LSPLT}/lsplt.cc
  ${LSPLT}/elf_util.cc)

target_include_directories(abtex PRIVATE
  ${CMAKE_SOURCE_DIR}
  ${LSPLT}
  ${LSPLT}/include)

target_link_libraries(abtex log GLESv3 EGL)
target_link_options(abtex PRIVATE -Wl,--strip-all)
