cmake_minimum_required(VERSION 3.10)
project(ipctool C)

set(CMAKE_C_STANDARD 99)
# -Werror=return-type in every configuration: a function that falls off its
# end returns whatever is in the register, and the callers of a bool helper
# then branch on it. That is not a warning anyone would notice in a build log
# and the default flags below carry -Wextra but not -Wall, which is where
# -Wreturn-type lives.
set(CMAKE_C_FLAGS "-std=gnu99 -Werror=return-type")

# sensors.c serialises sensor detection with a pthread mutex. On musl and
# glibc >= 2.34 the pthread symbols live in libc, but older glibc and uClibc
# need the explicit link flag, so ask for it rather than rely on the toolchain.
find_package(Threads REQUIRED)

cmake_policy(SET CMP0069 NEW)

if(NOT BUILD_SHARED_LIBS)
  set(CMAKE_FIND_LIBRARY_SUFFIXES .a ${CMAKE_FIND_LIBRARY_SUFFIXES})
  set(CMAKE_C_FLAGS "-static ${CMAKE_C_FLAGS}")
endif()

if(CMAKE_BUILD_TYPE STREQUAL "Release")
  set(CMAKE_C_FLAGS
      "${CMAKE_C_FLAGS} -s -Os -ffunction-sections -Wl,--gc-sections -DNDEBUG -Wextra")
else()
  if(BUILD_SHARED_LIBS)
    set(CMAKE_C_FLAGS
        "${CMAKE_C_FLAGS} -O1 -g -fno-omit-frame-pointer")
  endif()
endif()

if(NOT SKIP_VERSION)
  set(VERSION_SRC ${CMAKE_CURRENT_BINARY_DIR}/version.c)
  # Add a custom command that produces version.c, plus a dummy output that's not
  # actually produced, in order to force version.cmake to always be re-run
  # before the build
  add_custom_command(
    OUTPUT ${VERSION_SRC} ${CMAKE_CURRENT_BINARY_DIR}/_version.c
    COMMAND ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/version.cmake)
else()
  add_definitions(-DSKIP_VERSION)
endif()

include_directories(./src/)

# Vendor HALs are only reachable through the detection table in chipid.c, so a
# consumer that already knows its SoC family can drop the ones it can never run
# on. The HiSilicon HAL stays in unconditionally — chipid.c dispatches to it
# directly rather than through the table. Affects libipchw only; the ipctool
# executable is a diagnostic tool and always carries every vendor.
set(IPCHW_OPTIONAL_VENDORS
    allwinner ambarella anyka axera bcm fh gm goke ingenic novatek realtek rockchip sstar tegra xilinx xm)
set(IPCHW_VENDORS "all" CACHE STRING
    "Vendor HALs to compile into libipchw: 'all', 'none', or a ;-separated \
subset of: ${IPCHW_OPTIONAL_VENDORS}")

if(IPCHW_VENDORS STREQUAL "all")
  set(_ipchw_selected ${IPCHW_OPTIONAL_VENDORS})
elseif(IPCHW_VENDORS STREQUAL "none")
  set(_ipchw_selected "")
else()
  set(_ipchw_selected ${IPCHW_VENDORS})
endif()

# Which SoC families' pad-mux tables go into libipchw. They are 57 KB of
# hand-entered data all told, and regs_by_chip() names every one of them from a
# single switch, so --gc-sections cannot drop any: a consumer has to say what it
# targets or pay for the lot. The ipctool executable always carries every table.
#
# Same shape as IPCHW_VENDORS above, and for the same reason -- set(... CACHE)
# here means a parent project has to FORCE it.
set(IPCHW_PADMUX_FAMILIES v1 v2 v2a v3 v3a v4 v4a v5 3536c 3536d sstar
    ingenic novatek xm fh anyka axera)
set(IPCHW_PADMUX "all" CACHE STRING
    "Pad-mux tables compiled into libipchw: 'all', 'none', or a subset of ${IPCHW_PADMUX_FAMILIES}")

if(IPCHW_PADMUX STREQUAL "all")
  set(_padmux_selected ${IPCHW_PADMUX_FAMILIES})
elseif(IPCHW_PADMUX STREQUAL "none")
  set(_padmux_selected "")
else()
  set(_padmux_selected ${IPCHW_PADMUX})
endif()

foreach(_f IN LISTS IPCHW_PADMUX_FAMILIES)
  string(TOUPPER ${_f} _F)
  list(APPEND IPCHW_PADMUX_ALL_DEFS IPCHW_PADMUX_${_F})
endforeach()

foreach(_f IN LISTS _padmux_selected)
  if(NOT _f IN_LIST IPCHW_PADMUX_FAMILIES)
    message(FATAL_ERROR
            "IPCHW_PADMUX: unknown family '${_f}'; "
            "expected 'all', 'none', or a subset of ${IPCHW_PADMUX_FAMILIES}")
  endif()
  string(TOUPPER ${_f} _F)
  list(APPEND IPCHW_PADMUX_DEFS IPCHW_PADMUX_${_F})
endforeach()

# Xiongmai's backend is reached only through a chip_generation that only the
# Xiongmai HAL sets, so without that HAL it is code nothing can call. Every
# camera's libipchw is built with the default 'all' tables; this keeps the
# Xiongmai one out of all of them but Xiongmai's own.
if("xm" IN_LIST _padmux_selected AND NOT "xm" IN_LIST _ipchw_selected)
  list(REMOVE_ITEM _padmux_selected xm)
  list(REMOVE_ITEM IPCHW_PADMUX_DEFS IPCHW_PADMUX_XM)
endif()
# Fullhan's likewise: only hal/fh.c sets the chip_generation that reaches it.
if("fh" IN_LIST _padmux_selected AND NOT "fh" IN_LIST _ipchw_selected)
  list(REMOVE_ITEM _padmux_selected fh)
  list(REMOVE_ITEM IPCHW_PADMUX_DEFS IPCHW_PADMUX_FH)
endif()
# Anyka's likewise: only hal/anyka.c sets the chip_generation that reaches it.
if("anyka" IN_LIST _padmux_selected AND NOT "anyka" IN_LIST _ipchw_selected)
  list(REMOVE_ITEM _padmux_selected anyka)
  list(REMOVE_ITEM IPCHW_PADMUX_DEFS IPCHW_PADMUX_ANYKA)
endif()
# Axera's likewise: only hal/axera.c sets the chip_generation that reaches it.
if("axera" IN_LIST _padmux_selected AND NOT "axera" IN_LIST _ipchw_selected)
  list(REMOVE_ITEM _padmux_selected axera)
  list(REMOVE_ITEM IPCHW_PADMUX_DEFS IPCHW_PADMUX_AXERA)
endif()
message(STATUS "libipchw pad-mux tables: ${_padmux_selected}")

# The vendors whose pad-mux is its own backend rather than a table in
# reginfo.c. Selecting the family is what compiles the backend in; selecting
# the vendor HAL is what makes chip_generation reach it. They are separate
# questions, which is why they are separate knobs -- a consumer can carry the
# SigmaStar tables in a build that detects nothing else, which is exactly what
# reginfo_test does.
set(IPCHW_PADMUX_BACKENDS "")
foreach(_f sstar ingenic novatek xm fh anyka axera)
  if(_f IN_LIST _padmux_selected)
    list(APPEND IPCHW_PADMUX_BACKENDS src/hal/${_f}_padmux.c)
  endif()
endforeach()
set(IPCHW_PADMUX_BACKENDS_ALL src/hal/sstar_padmux.c src/hal/ingenic_padmux.c
    src/hal/novatek_padmux.c src/hal/xm_padmux.c src/hal/fh_padmux.c
    src/hal/anyka_padmux.c src/hal/axera_padmux.c)

# Which HiSilicon generations libipchw can identify. IPCHW_VENDORS does not
# reach the CODE: chipid.c dispatches to the HiSilicon HAL directly rather
# than through the vendor table, so hal_hisi.c is compiled in whole whenever
# any generation is selected -- the chip-ID table, a sensor-bus back-end per
# generation, and the temperature and die-ID readers for each. A consumer
# built against one vendor SDK runs on one generation of one family.
#
# It does reach the DEFAULT, though, and that is new. See below.
#
# Same shape and vocabulary as IPCHW_PADMUX above, and "none" is meaningful
# here too: a SigmaStar or Ingenic consumer drops the HiSilicon HAL entirely.
# The ipctool executable always carries every generation.
set(IPCHW_HISI_GENERATIONS v1 v2 v2a v3 v3a v4 v4a v5 3536c 3536d 3520d goke7206)

# The default follows IPCHW_VENDORS, because a consumer that has named its
# silicon has already answered this question and should not have to answer it
# twice.
#
# HiSilicon is not in IPCHW_VENDORS' vocabulary -- it is the always-in vendor
# -- so `-DIPCHW_VENDORS=ingenic` says, unambiguously, that this binary will
# never boot on a HiSilicon part. It used to keep all ten generations anyway,
# and majestic paid about 7 KB per board on every Ingenic, SigmaStar,
# Rockchip, Novatek, Fullhan, GrainMedia, Xiongmai, Allwinner and v4l2 build
# for it, purely for not knowing a second knob existed.
#
# The two spellings that are NOT a narrowing keep every generation:
#
#   all   "identify any camera this is dropped on" -- which includes HiSi.
#   none  only the always-in vendors, which IS HiSilicon. A HiSilicon build.
#
# Both are what ipcinfo is built as (its own default, and the firmware
# package's `IPCHW_VENDORS=none`), so neither moves. That matters: ipcinfo
# exists to name an unknown camera, and a silently HiSi-blind ipcinfo would be
# worse than a large one.
#
# An explicit -DIPCHW_HISI wins -- this only fills in a value nobody gave.
#
# "Nobody gave" has to survive a SECOND configure of the same build directory,
# which is the whole difficulty. A derived value goes in the cache, and on the
# next run it is indistinguishable from one the user typed -- so a plain
# `if(NOT DEFINED IPCHW_HISI)` would derive `none` for
# `-DIPCHW_VENDORS=ingenic`, and then keep it when that same tree was
# reconfigured with `-DIPCHW_VENDORS=all`. A build asking to identify any
# camera would quietly fail to identify a HiSilicon one. Build directories are
# reused across boards; this is not hypothetical.
#
# So remember what the derivation last wrote. If the cache still holds exactly
# that, nobody has overridden it and it is ours to update; if it holds anything
# else, the user said so and we leave it alone.
#
# The one case this cannot tell apart is an explicit -D that happens to match
# what would have been derived anyway. CMake gives no way to distinguish that
# from the cached derivation, and the cost is that changing IPCHW_VENDORS in
# that tree also moves IPCHW_HISI -- re-pass -DIPCHW_HISI to pin it.
set(_hisi_default "all")
if(NOT IPCHW_VENDORS STREQUAL "all" AND NOT IPCHW_VENDORS STREQUAL "none")
  set(_hisi_default "none")
endif()

if(NOT DEFINED IPCHW_HISI)
  # Nobody has said anything yet.
  set(_hisi_value ${_hisi_default})
  set(_hisi_derived TRUE)
elseif(DEFINED _IPCHW_HISI_AUTO AND IPCHW_HISI STREQUAL "${_IPCHW_HISI_AUTO}")
  # Still carrying exactly what we derived last time, so it is ours to update
  # and IPCHW_VENDORS may have moved under it.
  set(_hisi_value ${_hisi_default})
  set(_hisi_derived TRUE)
else()
  set(_hisi_value ${IPCHW_HISI})
endif()

# Unconditionally, and FORCE: in the explicit case the value is already the
# user's, and this is what gives the entry its type and docstring. A bare -D
# creates it UNINITIALIZED, and leaving it that way hides it from ccmake and
# from anything that reads the cache by type.
set(IPCHW_HISI ${_hisi_value} CACHE STRING
    "HiSilicon generations to compile into libipchw: 'all', 'none', or a \
;-separated subset of: ${IPCHW_HISI_GENERATIONS}" FORCE)

if(_hisi_derived)
  set(_IPCHW_HISI_AUTO ${_hisi_default} CACHE INTERNAL
      "The IPCHW_HISI this project derived, so a later configure can tell it \
from one the user set")
else()
  # Explicitly set: stop tracking, so it is never rewritten from under them.
  unset(_IPCHW_HISI_AUTO CACHE)
endif()
unset(_hisi_value)
unset(_hisi_default)

if(IPCHW_HISI STREQUAL "all")
  set(_hisi_selected ${IPCHW_HISI_GENERATIONS})
elseif(IPCHW_HISI STREQUAL "none")
  set(_hisi_selected "")
else()
  set(_hisi_selected ${IPCHW_HISI})
endif()

foreach(_g IN LISTS IPCHW_HISI_GENERATIONS)
  string(TOUPPER ${_g} _G)
  list(APPEND IPCHW_HISI_ALL_DEFS IPCHW_HISI_${_G})
endforeach()

foreach(_g IN LISTS _hisi_selected)
  if(NOT _g IN_LIST IPCHW_HISI_GENERATIONS)
    message(FATAL_ERROR
            "IPCHW_HISI: unknown generation '${_g}'; "
            "expected 'all', 'none', or a subset of ${IPCHW_HISI_GENERATIONS}")
  endif()
  string(TOUPPER ${_g} _G)
  list(APPEND IPCHW_HISI_DEFS IPCHW_HISI_${_G})
endforeach()

# Nothing left to identify means the HAL itself can go, not just its arms.
# IPCHW_HISI_ANY is what the rest of the tree tests: chipid.c has to stop
# naming hisi_detect_cpu, and ipcinfo has to stop naming hisi_get_die_id.
set(IPCHW_HISI_SRC_ALL src/hal/hisi/hal_hisi.c src/hal/hisi/hal_hisi.h
                       src/hal/hisi/ispreg.c)
set(IPCHW_HISI_SRC "")
if(_hisi_selected)
  set(IPCHW_HISI_SRC ${IPCHW_HISI_SRC_ALL})
  list(APPEND IPCHW_HISI_DEFS IPCHW_HISI_ANY)
endif()
list(APPEND IPCHW_HISI_ALL_DEFS IPCHW_HISI_ANY)
if(_hisi_derived AND IPCHW_HISI STREQUAL "none")
  message(STATUS "libipchw HiSilicon generations: none "
                 "(derived from IPCHW_VENDORS=${IPCHW_VENDORS}; "
                 "set IPCHW_HISI explicitly to override)")
else()
  message(STATUS "libipchw HiSilicon generations: ${_hisi_selected}")
endif()
unset(_hisi_derived)

# Split either side of where the HiSilicon HAL sits so that a build carrying
# it hands the archiver the same member order as before: --gc-sections keeps
# whatever it keeps in link order, so appending the HAL instead of splicing it
# back in place relaid the whole .text and made an unchanged build unprovable.
set(_common_lib_src_head
    src/chipid.c
    src/chipid.h
    src/cjson/cJSON.c
    src/cjson/cJSON.h
    src/hal/common.c
    src/hal/common.h
    src/hal/die_id.c
    src/hal/die_id.h)
set(_common_lib_src_tail
    src/hwinfo.c
    src/hwinfo.h
    src/mmap.h
    src/padmux.c
    src/padmux.h
    # Generated by tools/gen_padmux_names.py; `--check` in CI keeps it honest.
    src/padmux_names.c
    src/padmux_names.h
    src/reginfo.c
    src/reginfo.h
    src/sensors.c
    src/sensors.h
    src/tools.c
    src/tools.h
    src/version.h)

# Full set, used by the ipctool executable
set(COMMON_LIB_SRC_ALL ${_common_lib_src_head} ${IPCHW_HISI_SRC_ALL}
    ${_common_lib_src_tail} ${IPCHW_PADMUX_BACKENDS_ALL}
    src/hal/sstar_gpio.c src/hal/sstar_gpio.h
    src/hal/novatek_gpio.c src/hal/novatek_gpio.h
    src/hal/anyka_gpio.c src/hal/anyka_gpio.h
    src/hal/axera_gpio.c src/hal/axera_gpio.h)
foreach(_v IN LISTS IPCHW_OPTIONAL_VENDORS)
  list(APPEND COMMON_LIB_SRC_ALL src/hal/${_v}.c src/hal/${_v}.h)
  string(TOUPPER ${_v} _V)
  list(APPEND IPCHW_ALL_VENDOR_DEFS IPCHW_VENDOR_${_V})
endforeach()

# Selected subset, used by libipchw
set(COMMON_LIB_SRC ${_common_lib_src_head} ${IPCHW_HISI_SRC}
    ${_common_lib_src_tail} ${IPCHW_PADMUX_BACKENDS})
foreach(_v IN LISTS _ipchw_selected)
  if(NOT _v IN_LIST IPCHW_OPTIONAL_VENDORS)
    message(FATAL_ERROR
            "IPCHW_VENDORS: unknown vendor '${_v}'; "
            "expected 'all', 'none', or a subset of ${IPCHW_OPTIONAL_VENDORS}")
  endif()
  list(APPEND COMMON_LIB_SRC src/hal/${_v}.c src/hal/${_v}.h)
  if(_v STREQUAL "sstar")
    list(APPEND COMMON_LIB_SRC src/hal/sstar_gpio.c src/hal/sstar_gpio.h)
  endif()
  if(_v STREQUAL "novatek")
    list(APPEND COMMON_LIB_SRC src/hal/novatek_gpio.c src/hal/novatek_gpio.h)
  endif()
  if(_v STREQUAL "anyka")
    list(APPEND COMMON_LIB_SRC src/hal/anyka_gpio.c src/hal/anyka_gpio.h)
  endif()
  if(_v STREQUAL "axera")
    list(APPEND COMMON_LIB_SRC src/hal/axera_gpio.c src/hal/axera_gpio.h)
  endif()
  string(TOUPPER ${_v} _V)
  list(APPEND IPCHW_VENDOR_DEFS IPCHW_VENDOR_${_V})
endforeach()
message(STATUS "libipchw vendor HALs: hisi ${_ipchw_selected}")

set(IPCTOOL_SRC
    src/backup.c
    src/backup.h
    src/emmc.c
    src/emmc.h
    src/bitbang_i2c.c
    src/bitbang_i2c.h
    src/decoders.c
    src/decoders.h
    src/jffs2.c
    src/jffs2.h
    src/upgrade_env.c
    src/upgrade_env.h
    src/nand_layout.c
    src/nand_layout.h
    src/nand_migrate.c
    src/nand_migrate.h
    src/raw_image.c
    src/raw_image.h
    src/bootrom.c
    src/bootrom.h
    src/clocks.c
    src/sdcard.c
    src/clocks.h
    src/cpubench.c
    src/cpubench.h
    src/crypto/aes.c
    src/crypto/aes.h
    src/crypto/chachapoly.c
    src/crypto/chachapoly.h
    src/crypto/gcm.c
    src/crypto/gcm.h
    src/crypto/hisi_cipher.c
    src/crypto/hisi_cipher.h
    src/cryptobench.c
    src/cryptobench.h
    src/dns.c
    src/dns.h
    src/ethernet.c
    src/ethernet.h
    src/fake_symbols.c
    src/firmware.c
    src/firmware.h
    src/hal/hisi/clocks_v4.c
    src/hal/hisi/clocks_v4a.c
    src/hal/hisi/clocks_v5.c
    src/hal/hisi/ethernet.c
    src/hal/hisi/ethernet.h
    src/hal/hisi/ispreg.c
    src/hal/hisi/ispreg.h
    src/hal/hisi/ptrace.c
    src/hal/hisi/ptrace.h
    src/hashtable.c
    src/hashtable.h
    src/http.c
    src/http.h
    src/i2cspi.c
    src/i2cspi.h
    src/main.c
    src/membw.c
    src/membw.h
    src/mtd.c
    src/mtd.h
    src/mtd_alias.c
    src/mtd_alias.h
    src/network.c
    src/network.h
    src/ptrace.c
    src/ptrace.h
    src/ram.c
    src/ram.h
    src/report.c
    src/report.h
    src/report_cmd.c
    src/sha1.c
    src/sha1.h
    src/snstool.c
    src/snstool.h
    #src/stack.c
    src/uboot.c
    src/uboot.h
    src/watchdog.c
    src/watchdog.h
    src/cjson/cJSON.c
    src/cjson/cJSON.h
    src/cjson/cYAML.c
    src/cjson/cYAML.h
    src/boards/anjoy.c
    src/boards/anjoy.h
    src/boards/buildroot.c
    src/boards/buildroot.h
    src/boards/common.c
    src/boards/common.h
    src/boards/hankvision.c
    src/boards/hankvision.h
    src/boards/linux.c
    src/boards/linux.h
    src/boards/longse.c
    src/boards/longse.h
    src/boards/openwrt.c
    src/boards/openwrt.h
    src/boards/ruision.c
    src/boards/ruision.h
    src/boards/xm.c
    src/boards/xm.h
    src/boards/sstar.c
    src/boards/sstar.h)

set(CYAML_TEST_SRC
    src/cjson/cYAML_test.c
    src/cjson/cJSON.c
    src/cjson/cJSON.h
    src/cjson/cYAML.c
    src/cjson/cYAML.h)

add_library(ipchw STATIC ${COMMON_LIB_SRC})
# include/ipchw.h is the published header; carry it on the target so a
# consumer that links this library can find it without naming the path.
target_include_directories(ipchw PUBLIC
                           $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
# PUBLIC on purpose: a consumer that trimmed a family out can #error on the
# missing macro at compile time rather than meet IPCHW_PADMUX_NO_TABLE on a
# camera.
target_compile_definitions(ipchw PUBLIC STANDALONE_LIBRARY ${IPCHW_VENDOR_DEFS}
                           ${IPCHW_PADMUX_DEFS} ${IPCHW_HISI_DEFS})
# Threads is carried on the interface so anything linking this static library
# (ipcinfo here, and external consumers of libipchw) pulls pthread in too.
target_link_libraries(ipchw m Threads::Threads)

if(NOT ONLY_LIBRARY)
  # version.c gets exactly one owner. Listing a generated file in the sources
  # of both ipctool and ipcinfo put a copy of its rule in *each* target's
  # build.make, and `make -jN` runs those two sub-makes independently and at
  # the same time -- instrumented, the two version.cmake instances started
  # 2ms apart. Each then rewrites version.c while the other target's compiler
  # may be reading it, so a parallel build failed now and then with
  # "version.c: No such file or directory"; -j1 was always clean, and CI
  # builds without -j, so it only ever bit local builds. add_custom_command's
  # own documentation says not to list an output in more than one independent
  # target. An object library compiles it once and both executables link that.
  if(SKIP_VERSION)
    set(VERSION_OBJ "")
  else()
    add_library(ipctool_version OBJECT ${VERSION_SRC})
    set(VERSION_OBJ $<TARGET_OBJECTS:ipctool_version>)
  endif()

  add_executable(ipctool ${IPCTOOL_SRC} ${COMMON_LIB_SRC_ALL} ${VERSION_OBJ})
  target_include_directories(ipctool PRIVATE include)
  target_compile_definitions(ipctool PRIVATE ${IPCHW_ALL_VENDOR_DEFS}
                             ${IPCHW_PADMUX_ALL_DEFS} ${IPCHW_HISI_ALL_DEFS})

  target_link_libraries(ipctool m Threads::Threads)
  install(TARGETS ipctool RUNTIME DESTINATION /usr/bin/)

  add_executable(ipcinfo example/ipcinfo.c src/tools.c ${VERSION_OBJ})
  target_include_directories(ipcinfo PUBLIC include)
  target_link_libraries(ipcinfo ipchw)
  install(TARGETS ipcinfo RUNTIME DESTINATION /usr/bin/)

  add_executable(cYAML_test ${CYAML_TEST_SRC})

  # Linking the real libipchw rather than recompiling reginfo.c is the point:
  # it proves the lookups are actually exported from the library, not just
  # present in the executable.
  add_executable(reginfo_test src/reginfo_test.c)
  target_include_directories(reginfo_test PRIVATE include src)
  target_link_libraries(reginfo_test ipchw)

  # Includes sensors.c rather than linking it, to reach the static probes,
  # so it must not also link ipchw. hal/common.c supplies the bus hooks the
  # mock installs; getchipvendor()/getchipname() are stubbed in the test,
  # which is what keeps chipid.c and every vendor HAL out of it.
  add_executable(sensors_test src/sensors_test.c src/hal/common.c src/tools.c
                              ${VERSION_OBJ})
  target_include_directories(sensors_test PRIVATE include src)
  target_compile_definitions(sensors_test PRIVATE STANDALONE_LIBRARY
    "PRINTK_FILE=\"${CMAKE_CURRENT_BINARY_DIR}/printk.mock\"")
  target_link_libraries(sensors_test m Threads::Threads)

  # Includes hal_hisi.c rather than linking it, to reach the sensor-clock
  # entitlement in its file-statics, and supplies mem_reg() itself: there is
  # no seam on /dev/mem and adding one would put an indirect call in every
  # libipchw consumer for the benefit of one test. Independent of IPCHW_HISI,
  # because it compiles the HAL directly -- so the generations it exercises
  # are named here rather than inherited from the library's configuration.
  add_executable(hal_hisi_test src/hal/hisi/hal_hisi_test.c src/hal/common.c)
  target_include_directories(hal_hisi_test PRIVATE include src)
  target_compile_definitions(hal_hisi_test PRIVATE STANDALONE_LIBRARY
                             IPCHW_HISI_ANY IPCHW_HISI_V2 IPCHW_HISI_V3
                             IPCHW_HISI_V4
                             IPCHW_HISI_V5 IPCHW_HISI_GOKE7206
                             IPCHW_HISI_V1 IPCHW_HISI_V2A IPCHW_HISI_3520D)
  target_link_libraries(hal_hisi_test m Threads::Threads)

  # The same arrangement for NA51089's direct temperature read: novatek.c is
  # included for its file-statics and the test models the eFuse controller and
  # the ADC behind its own mem_reg().
  add_executable(novatek_test src/hal/novatek_test.c src/hal/common.c)
  target_include_directories(novatek_test PRIVATE include src)
  target_compile_definitions(novatek_test PRIVATE STANDALONE_LIBRARY)
  target_link_libraries(novatek_test m Threads::Threads)

  # The generation register's names, the one input sstar_detect_cpu() has,
  # answered by the test's own mem_reg(); sstar.c is included for the same
  # reason novatek.c is.
  add_executable(sstar_test src/hal/sstar_test.c src/hal/common.c)
  target_include_directories(sstar_test PRIVATE include src)
  target_compile_definitions(sstar_test PRIVATE STANDALONE_LIBRARY)
  target_link_libraries(sstar_test m Threads::Threads)

  # The chip ID's eFuse words, answered by the test's own mem_reg(); ingenic.c
  # is included as sstar.c is, but in full, for the report's side of it.
  add_executable(ingenic_test src/hal/ingenic_test.c src/hal/common.c
                              src/cjson/cJSON.c)
  target_include_directories(ingenic_test PRIVATE include src)
  target_link_libraries(ingenic_test m Threads::Threads)

  # Parsing only: longse.c itself pulls in cJSON and the HAL, and the part
  # worth testing off a camera is the version extraction, which is standalone.
  add_executable(longse_test src/boards/longse_test.c src/boards/longse.c
                             src/tools.c ${VERSION_OBJ})
  target_include_directories(longse_test PRIVATE include src)

  # Same reason as longse_test -- nobody here has an Anyka camera. Compiled
  # the way ipctool compiles it, cJSON and all, so the report-building half of
  # the HAL is covered by the link even though the test only calls the parsing.
  add_executable(anyka_test src/hal/anyka_test.c src/hal/anyka.c
                            src/hal/die_id.c
                            src/hal/common.c src/tools.c src/cjson/cJSON.c
                            ${VERSION_OBJ})
  target_include_directories(anyka_test PRIVATE include src)
  target_link_libraries(anyka_test m Threads::Threads)

  # Same reason as anyka_test: the parser is all that can run off a camera.
  add_executable(ambarella_test src/hal/ambarella_test.c src/hal/ambarella.c
                                src/hal/common.c src/tools.c src/cjson/cJSON.c
                                ${VERSION_OBJ})
  target_include_directories(ambarella_test PRIVATE include src)
  target_link_libraries(ambarella_test m Threads::Threads)

  # Same reason as ambarella_test: the parser is all that can run off a
  # camera. The two model sources are the kernel release string and the media
  # driver's chip id; the ioctl itself needs the vendor module, so only the
  # mapping is covered here -- as are the sensor table's invariants, which
  # the table being exported for exactly that check.
  add_executable(goke_test src/hal/goke_test.c src/hal/goke.c
                           src/hal/common.c src/tools.c ${VERSION_OBJ})
  target_include_directories(goke_test PRIVATE include src)
  target_link_libraries(goke_test m Threads::Threads)

  # The Axera part naming, BL1's eFuse decode and ax_hwinfo.ko's bond rule,
  # off a camera. axera.c is included, as novatek.c is in novatek_test, for
  # its file-statics; no STANDALONE_LIBRARY, so this is ipctool's decode, the
  # one that corrects a flipped fuse bit as BL1 does.
  add_executable(axera_test src/hal/axera_test.c src/hal/die_id.c
                            src/hal/common.c src/tools.c src/cjson/cJSON.c
                            ${VERSION_OBJ})
  target_include_directories(axera_test PRIVATE include src)
  target_link_libraries(axera_test m Threads::Threads)

  # The temperature sensor in Fullhan's RTC core, modelled by the test.
  add_executable(fh_test src/hal/fh_test.c src/hal/common.c)
  target_include_directories(fh_test PRIVATE include src)
  target_compile_definitions(fh_test PRIVATE STANDALONE_LIBRARY)
  target_link_libraries(fh_test m Threads::Threads)

  # Die IDs from registers or else a vendor kernel's file, answered by the test.
  add_executable(die_id_test src/hal/die_id_test.c src/hal/axera.c
                             src/hal/common.c src/hal/die_id.c)
  target_include_directories(die_id_test PRIVATE include src)
  target_compile_definitions(die_id_test PRIVATE STANDALONE_LIBRARY)
  target_link_libraries(die_id_test m Threads::Threads)

  # Exercise the Rockchip HAL with device-tree and sysfs fixtures.
  add_executable(rockchip_test src/hal/rockchip_test.c src/hal/die_id.c
                               src/cjson/cJSON.c)
  target_include_directories(rockchip_test PRIVATE include src)
  target_link_libraries(rockchip_test m)
  # The same HAL as libipchw builds it, which is what ipcinfo -c runs.
  add_executable(rockchip_standalone_test src/hal/rockchip_test.c
                                          src/hal/die_id.c
                                          src/cjson/cJSON.c)
  target_include_directories(rockchip_standalone_test PRIVATE include src)
  target_compile_definitions(rockchip_standalone_test PRIVATE
                             STANDALONE_LIBRARY)
  target_link_libraries(rockchip_standalone_test m)

  # The body `ipctool upload` sends: part framing, the backup's layout and
  # the length that must match it, and openipc.org's answer. Off a camera,
  # like the others.
  add_executable(report_test src/report_test.c src/report.c src/cjson/cJSON.c)
  target_include_directories(report_test PRIVATE include src)

  # decoders.c is included, as sensors.c is in sensors_test: the probes and
  # the bus seam are file-statics. mem_reg() is the test's own model of the
  # Hi3520DV200's GPIO1 with an I2C slave on the lines.
  add_executable(decoders_test src/decoders_test.c src/bitbang_i2c.c
                               src/cjson/cJSON.c src/cjson/cYAML.c)
  target_include_directories(decoders_test PRIVATE include src)

  # How the upload meets a server: a redirect on the headers, an interim
  # 100, a body taken whole, and a connection that stops draining -- against
  # servers forked on the loopback.
  add_executable(http_test src/http_test.c src/http.c src/dns.c src/report.c
                           src/cjson/cJSON.c)
  target_include_directories(http_test PRIVATE include src)

  # Which partitions are another name for the chip ("all" on Novatek).
  add_executable(mtd_alias_test src/mtd_alias_test.c src/mtd_alias.c)
  target_include_directories(mtd_alias_test PRIVATE include src)

  # What upgrade edits in the bootloader's environment, and the image it
  # carries the settings across a repartition in.
  add_executable(upgrade_env_test src/upgrade_env_test.c src/upgrade_env.c)
  target_include_directories(upgrade_env_test PRIVATE include src)
  add_executable(jffs2_test src/jffs2_test.c src/jffs2.c)
  target_include_directories(jffs2_test PRIVATE include src)

  # What nand-migrate decides before it touches the flash.
  add_executable(nand_layout_test src/nand_layout_test.c src/nand_layout.c)
  target_include_directories(nand_layout_test PRIVATE include src)

  # What restore --raw decides before it touches the flash.
  add_executable(raw_image_test src/raw_image_test.c src/raw_image.c)
  target_include_directories(raw_image_test PRIVATE include src)

  # What the eMMC backup plans before it reads a partition: a fixture file
  # stands in for /dev/mmcblk0's GPT, the policy keeps the backup inside
  # what openipc.org takes. Off a camera, like the others.
  add_executable(emmc_test src/emmc_test.c src/emmc.c src/nand_layout.c)
  target_include_directories(emmc_test PRIVATE include src)
endif()
