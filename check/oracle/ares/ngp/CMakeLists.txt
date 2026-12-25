cmake_minimum_required(VERSION 3.20)
project(ngp_oracle C CXX)
if(NOT ARES_SOURCE)
  message(FATAL_ERROR "set ARES_SOURCE to the patched ares tree")
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_C_STANDARD 17)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_CXX_FLAGS_RELEASE "-O2")
set(CMAKE_C_FLAGS_RELEASE "-O2")
set(A ${ARES_SOURCE})
set(C ${A}/ares/component)
include_directories(BEFORE ${CMAKE_CURRENT_SOURCE_DIR}/../sega/stubs)

add_library(libco STATIC ${A}/libco/libco.c ${A}/libco/amd64.c ${A}/libco/aarch64.c)
add_library(sljit STATIC ${A}/thirdparty/sljit/sljit_src/sljitLir.c)
target_include_directories(sljit PUBLIC ${A}/thirdparty)
target_compile_definitions(sljit PUBLIC SLJIT_HAVE_CONFIG_PRE=1 SLJIT_HAVE_CONFIG_POST=1)

set(COMMON_FLAGS -fno-strict-aliasing -fwrapv -fno-char8_t -w)
set(COMMON_DEFS PROFILE_PERFORMANCE BUILD_RELEASE BUILD_LOCAL CORE_NGP)

add_library(nallobj OBJECT ${A}/nall/nall/nall.cpp ${A}/nall/nall/sljitAllocator.cpp)
target_include_directories(nallobj PRIVATE ${A} ${A}/nall ${A}/thirdparty)
target_compile_definitions(nallobj PRIVATE ${COMMON_DEFS} SLJIT_HAVE_CONFIG_PRE=1 SLJIT_HAVE_CONFIG_POST=1)
target_compile_options(nallobj PRIVATE ${COMMON_FLAGS})

add_library(aresngp STATIC
  ${CMAKE_CURRENT_SOURCE_DIR}/../ares.gen.cpp ${A}/ares/ares/memory/fixed-allocator.cpp
  ${A}/thirdparty/qon/qon.cpp
  ${C}/processor/tlcs900h/tlcs900h.cpp ${C}/processor/z80/z80.cpp ${C}/audio/t6w28/t6w28.cpp
  ${A}/ares/ngp/ngp.cpp)
target_include_directories(aresngp PUBLIC ${A}/ares ${A} ${A}/nall ${A}/thirdparty)
target_compile_definitions(aresngp PUBLIC ${COMMON_DEFS})
target_compile_options(aresngp PUBLIC ${COMMON_FLAGS})
target_link_libraries(aresngp PUBLIC libco sljit pthread dl)

set(SYSFONT ${CMAKE_CURRENT_SOURCE_DIR}/../../../../runtime/guests/ngp/run)
add_executable(ngp-oracle main.cpp ${SYSFONT}/sysfont.c $<TARGET_OBJECTS:nallobj>)
target_include_directories(ngp-oracle PRIVATE ${SYSFONT})
target_link_libraries(ngp-oracle PRIVATE aresngp z)
