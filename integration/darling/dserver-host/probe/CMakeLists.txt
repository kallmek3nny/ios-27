# Development probe (surface_probe.c): which duct-tape routines abort or crash
# the server for some selector? Built only on request:
#   ninja -C <build> dtape_surface_probe && <build>/probe/dtape_surface_probe
set(dtape_dir "${DSERVER_SOURCE}/duct-tape")
get_directory_property(dtape_definitions DIRECTORY "${dtape_dir}" COMPILE_DEFINITIONS)
get_directory_property(dtape_includes DIRECTORY "${dtape_dir}" INCLUDE_DIRECTORIES)
get_directory_property(dtape_options DIRECTORY "${dtape_dir}" COMPILE_OPTIONS)
get_directory_property(dtape_link_options DIRECTORY "${dtape_dir}" LINK_OPTIONS)
function(dtape_probe target source)
	add_executable(${target} ${ARGN} ${source})
	add_dependencies(${target} kernel_mig_generate generate_dserver_rpc_wrappers rtsig_h)
	# set_property, not target_compile_definitions: duct-tape defines a macro named PRIVATE
	set_property(TARGET ${target} APPEND PROPERTY COMPILE_DEFINITIONS ${dtape_definitions})
	target_include_directories(${target} PRIVATE ${dtape_includes}
		"${dtape_dir}/internal-include" "${dtape_dir}/include" "${DSERVER_SOURCE}/include"
		"${CMAKE_BINARY_DIR}/darlingserver/internal-include" "${CMAKE_BINARY_DIR}/darlingserver/include")
	target_compile_options(${target} PRIVATE ${dtape_options})
	target_link_libraries(${target} PRIVATE darlingserver_duct_tape)
	target_link_options(${target} PRIVATE ${dtape_link_options} -pthread -Wl,--gc-sections)
	set_target_properties(${target} PROPERTIES LINKER_LANGUAGE CXX)
endfunction()

dtape_probe(dtape_surface_probe surface_probe.c EXCLUDE_FROM_ALL)
function(dtape_contract name)
	set(target dtape_${name}_test)
	dtape_probe(${target} ${name}.c)
	target_include_directories(${target} PRIVATE "${DSERVER_SOURCE}/tests/host")
	add_test(NAME darlingserver_${name} COMMAND ${target})
	set_tests_properties(darlingserver_${name} PROPERTIES TIMEOUT 30)
endfunction()

if(NOT EXISTS "${DSERVER_SOURCE}/tests/host/dtape_test_harness.h")
	return()
endif()
file(STRINGS "${dtape_dir}/xnu/osfmk/mach/mach_exc.defs" protected_rpc
	REGEX "routine[ \t]+mach_exception_raise_identity_protected\\(")
if(protected_rpc)
	dtape_contract(protected_identity)
	target_link_options(dtape_protected_identity_test PRIVATE -Wl,--wrap=ipc_kmsg_send)
endif()
file(STRINGS "${dtape_dir}/include/darlingserver/duct-tape.h" spawn_ports
	REGEX "dtape_spawn_ports_copy\\(")
if(spawn_ports)
	dtape_contract(spawn_ports)
endif()
