cmake_minimum_required(VERSION 3.20)
project(fc_oracle C CXX)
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
include_directories(BEFORE ${CMAKE_CURRENT_SOURCE_DIR}/stubs)

add_library(libco STATIC ${A}/libco/libco.c ${A}/libco/amd64.c)
add_library(sljit STATIC ${A}/thirdparty/sljit/sljit_src/sljitLir.c)
target_include_directories(sljit PUBLIC ${A}/thirdparty)
target_compile_definitions(sljit PUBLIC SLJIT_HAVE_CONFIG_PRE=1 SLJIT_HAVE_CONFIG_POST=1)

set(YM ${A}/thirdparty/ymfm/src)
add_library(ymfm STATIC ${YM}/ymfm_adpcm.cpp ${YM}/ymfm_misc.cpp ${YM}/ymfm_opl.cpp ${YM}/ymfm_opm.cpp ${YM}/ymfm_opn.cpp
  ${YM}/ymfm_opq.cpp ${YM}/ymfm_opz.cpp ${YM}/ymfm_pcm.cpp ${YM}/ymfm_ssg.cpp)
target_include_directories(ymfm PUBLIC ${YM})
target_compile_options(ymfm PRIVATE -w)

set(COMMON_FLAGS -fno-strict-aliasing -fwrapv -fno-char8_t -w)
set(COMMON_DEFS PROFILE_PERFORMANCE BUILD_RELEASE BUILD_LOCAL CORE_FC)

add_library(nallobj OBJECT ${A}/nall/nall/nall.cpp ${A}/nall/nall/sljitAllocator.cpp)
target_include_directories(nallobj PRIVATE ${A} ${A}/nall ${A}/thirdparty)
target_compile_definitions(nallobj PRIVATE ${COMMON_DEFS} SLJIT_HAVE_CONFIG_PRE=1 SLJIT_HAVE_CONFIG_POST=1)
target_compile_options(nallobj PRIVATE ${COMMON_FLAGS})

add_library(aresfc STATIC
  ${CMAKE_CURRENT_SOURCE_DIR}/../ares.gen.cpp ${A}/ares/ares/memory/fixed-allocator.cpp
  ${A}/thirdparty/qon/qon.cpp
  ${C}/processor/mos6502/mos6502.cpp ${C}/audio/ym2149/ym2149.cpp ${C}/audio/ym2413/ym2413.cpp
  ${C}/eeprom/m24c/m24c.cpp ${C}/flash/sst39sf0x0/sst39sf0x0.cpp ${C}/arcade/dip-switches.cpp
  ${A}/ares/fc/fc.cpp)
target_include_directories(aresfc PUBLIC ${A}/ares ${A} ${A}/nall ${A}/thirdparty ${YM})
target_compile_definitions(aresfc PUBLIC ${COMMON_DEFS})
target_compile_options(aresfc PUBLIC ${COMMON_FLAGS})
target_link_libraries(aresfc PUBLIC libco sljit ymfm pthread dl)

add_executable(fc-oracle main.cpp fc.cpp $<TARGET_OBJECTS:nallobj>)
target_link_libraries(fc-oracle PRIVATE aresfc z)
