# Standalone host build of darlingserver (and its duct-tape XNU layer) from a
# pinned Darling checkout, without configuring the rest of Darling. Used for
# host tests of server patches (tests/bank-voucher.py); it is not the Android
# build, which tools/darling-android.py prepares.
#
# The checkout needs these submodules: src/external/darlingserver,
# bootstrap_cmds (the MIG compiler), xnu, libpthread and architecture (headers
# for MIG). Clang is required (duct-tape uses blocks), with bison, flex,
# OpenSSL 3 and libxml2 development files.
#
#   cmake -S integration/darling/dserver-host -B /tmp/dserver -G Ninja \
#     -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
#     -DDARLING_ROOT=/path/to/pinned/darling
#   ninja -C /tmp/dserver darlingserver dtape_voucher_attr_test
#
# For an ARM64 build run under qemu-user (developer convenience, not device
# evidence), add -DCMAKE_TOOLCHAIN_FILE=.../aarch64-linux-gnu-clang.cmake and
# -DDSERVER_DUCT_TAPE_ONLY=ON, then run the test through the toolchain's
# emulator (ctest does this).
cmake_minimum_required(VERSION 3.13)
project(dserver_host C CXX ASM)
enable_testing()

set(DARLING_ROOT "" CACHE PATH "Pinned Darling checkout")
if (NOT IS_DIRECTORY "${DARLING_ROOT}/src/external/darlingserver")
	message(FATAL_ERROR "Set DARLING_ROOT to a pinned Darling checkout with its darlingserver submodule")
endif()
get_filename_component(DARLING_ROOT "${DARLING_ROOT}" ABSOLUTE)
set(CMAKE_MODULE_PATH "${DARLING_ROOT}/cmake")
include(mig)

if (CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
	set(APPLE_ARCH_PRIMARY arm64)
	set(APPLE_TARGET_TRIPLET_PRIMARY arm64-apple-darwin20)
else()
	set(APPLE_ARCH_PRIMARY x86_64)
	set(APPLE_TARGET_TRIPLET_PRIMARY x86_64-apple-darwin20)
endif()

add_definitions(-DDARLING)
set(DARLING TRUE)

set(GIT_BRANCH "pinned")
set(GIT_COMMIT_HASH "e41ffd0")
configure_file("${DARLING_ROOT}/src/include/darling-config.h.in" "${CMAKE_BINARY_DIR}/src/include/darling-config.h")
include_directories("${CMAKE_BINARY_DIR}/src/include" "${DARLING_ROOT}/src/include")

# src/CMakeLists.txt adds the compiler's resource headers as system headers
include(compiler_include)
GetCompilerInclude(COMPILER_INC_PATH)
include_directories(SYSTEM ${COMPILER_INC_PATH})

file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/src/startup")
if (CMAKE_CROSSCOMPILING)
	# migcom is then built with the build machine's compiler (bootstrap_cmds)
	set(DARLING_CROSS_BUILD TRUE)
	# rtsig cannot run here; glibc reserves the first two real-time signals
	set(LINUX_SIGRTMIN 34 CACHE STRING "Target SIGRTMIN")
	set(LINUX_SIGRTMAX 64 CACHE STRING "Target SIGRTMAX")
	file(WRITE "${CMAKE_BINARY_DIR}/src/startup/rtsig.h"
		"#define LINUX_SIGRTMIN ${LINUX_SIGRTMIN}\n#define LINUX_SIGRTMAX ${LINUX_SIGRTMAX}\n")
	add_custom_target(rtsig_h)
else()
	# rtsig.h from the build machine's C library (src/startup/CMakeLists.txt)
	add_executable(rtsig "${DARLING_ROOT}/src/startup/rtsig.c")
	add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/src/startup/rtsig.h" DEPENDS rtsig
		COMMAND rtsig "${CMAKE_BINARY_DIR}/src/startup/rtsig.h")
	add_custom_target(rtsig_h DEPENDS "${CMAKE_BINARY_DIR}/src/startup/rtsig.h")
endif()

add_subdirectory("${DARLING_ROOT}/src/libsimple" libsimple-linux)
set(DSERVER_SOURCE "${DARLING_ROOT}/src/external/darlingserver" CACHE PATH "darlingserver tree to build")
option(DSERVER_DUCT_TAPE_ONLY "Build only the duct-tape layer and its tests (no OpenSSL or libxml2 needed)" OFF)
if (DSERVER_DUCT_TAPE_ONLY)
	# what darlingserver's CMakeLists.txt provides to duct-tape
	option(DSERVER_ASAN "Build the host tests with AddressSanitizer" OFF)
	option(DSERVER_UBSAN "Build the host tests with UndefinedBehaviorSanitizer" OFF)
	set(dserver_sanitizers "")
	if(DSERVER_ASAN)
		list(APPEND dserver_sanitizers address)
	endif()
	if(DSERVER_UBSAN)
		list(APPEND dserver_sanitizers undefined)
	endif()
	list(JOIN dserver_sanitizers "," dserver_sanitizers)
	# MIG receives these definitions directly, so they must be plain integers.
	foreach(mode ASAN UBSAN)
		if(DSERVER_${mode})
			add_compile_definitions(DSERVER_${mode}=1)
		else()
			add_compile_definitions(DSERVER_${mode}=0)
		endif()
	endforeach()
	add_compile_definitions(DSERVER_EXTENDED_DEBUG=0 DSERVER_SINGLE_THREADED=1)
	set(dserver_generated "${CMAKE_BINARY_DIR}/darlingserver")
	add_custom_command(
		OUTPUT
			"${dserver_generated}/include/darlingserver/rpc.h"
			"${dserver_generated}/internal-include/darlingserver/rpc.internal.h"
			"${dserver_generated}/src/rpc.c"
		COMMAND
			"${DSERVER_SOURCE}/scripts/generate-rpc-wrappers.py"
			"${dserver_generated}/include/darlingserver/rpc.h"
			"${dserver_generated}/internal-include/darlingserver/rpc.internal.h"
			"${dserver_generated}/src/rpc.c"
			"../include/darlingserver/rpc.h"
		VERBATIM
		MAIN_DEPENDENCY "${DSERVER_SOURCE}/scripts/generate-rpc-wrappers.py"
	)
	add_custom_target(generate_dserver_rpc_wrappers ALL DEPENDS
		"${dserver_generated}/include/darlingserver/rpc.h"
		"${dserver_generated}/internal-include/darlingserver/rpc.internal.h"
		"${dserver_generated}/src/rpc.c")
	add_subdirectory("${DSERVER_SOURCE}/duct-tape" darlingserver/duct-tape)
else()
	add_subdirectory("${DSERVER_SOURCE}" darlingserver)
endif()

# Keep the in-process probes independent of the bootstrap compiler headers.
add_subdirectory(probe)

include_directories("${DARLING_ROOT}/basic-headers")
add_subdirectory("${DARLING_ROOT}/src/external/bootstrap_cmds" bootstrap_cmds)

