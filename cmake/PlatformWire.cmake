set(VOLARY_PLATFORM_WIRE_GEN_EXECUTABLE "" CACHE FILEPATH "Native host platform wire generator")
if(NOT COMMAND entropy_reflect_register_generator)
    message(FATAL_ERROR "Building EntropyNetworking requires a current EntropyCore package with entropy-reflect generator support. Install the matching EntropyCore and EntropyReflect host packages and set CMAKE_PREFIX_PATH to their prefix.")
endif()
if(NOT TARGET EntropyCore::Reflect AND NOT CMAKE_CROSSCOMPILING)
    find_package(EntropyReflect CONFIG QUIET GLOBAL NO_CMAKE_FIND_ROOT_PATH)
endif()
if(TARGET EntropyCore::Reflect AND NOT CMAKE_CROSSCOMPILING AND NOT VOLARY_PLATFORM_WIRE_GEN_EXECUTABLE)
    add_subdirectory(tools/platform-wire-gen)
else()
    if(VOLARY_PLATFORM_WIRE_GEN_EXECUTABLE)
        set(_wire_tool "${VOLARY_PLATFORM_WIRE_GEN_EXECUTABLE}")
    else()
        find_program(_wire_tool NAMES entropy-platform-wire-gen NO_CMAKE_FIND_ROOT_PATH)
    endif()
    if(NOT EXISTS "${_wire_tool}")
        message(FATAL_ERROR "Set VOLARY_PLATFORM_WIRE_GEN_EXECUTABLE to a native entropy-platform-wire-gen")
    endif()
    add_executable(EntropyNetworking::PlatformWireGen IMPORTED GLOBAL)
    set_property(TARGET EntropyNetworking::PlatformWireGen PROPERTY IMPORTED_LOCATION "${_wire_tool}")
endif()

entropy_reflect_register_generator(
    NAME PlatformWire
    ENABLE_PROPERTY VOLARY_GENERATE_PLATFORM_WIRE
    TOOL_TARGET EntropyNetworking::PlatformWireGen
    OUTPUTS PlatformTypes.capnp PlatformOperations.inc)
file(GLOB _wire_definitions CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/Networking/Protocol/Definition/*.h")
set_target_properties(EntropyNetworking PROPERTIES
    VOLARY_GENERATE_PLATFORM_WIRE ON
    ENTROPY_REFLECT_HEADERS "${_wire_definitions}"
    ENTROPY_REFLECT_SELECT "volary::wire.record;volary::wire.enum;volary::wire.operations;volary::wire.field"
    ENTROPY_REFLECT_DESCRIBE Volary::PlatformWire::Operations
    ENTROPY_REFLECT_PARSE_DEFINE VOLARY_PLATFORM_WIRE_REFLECT_PARSE)

set(_wire_outputs "$<TARGET_GENEX_EVAL:EntropyNetworking,$<TARGET_PROPERTY:EntropyNetworking,ENTROPY_REFLECT_GENERATOR_PlatformWire_OUTPUTS>>")
set(_wire_schema "$<LIST:GET,${_wire_outputs},0>")
set(_wire_operations "$<LIST:GET,${_wire_outputs},1>")
set(_wire_base "${CMAKE_CURRENT_BINARY_DIR}/platform-wire/$<CONFIG>")
set(_wire_dir "${_wire_base}/Networking/Protocol")
set(_wire_header "${_wire_dir}/PlatformTypes.capnp.h")
set(_wire_source "${_wire_dir}/PlatformTypes.capnp.c++")
set(_wire_table "${_wire_dir}/PlatformOperations.inc")
add_custom_command(
    OUTPUT "${_wire_header}" "${_wire_source}" "${_wire_table}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_wire_dir}"
    COMMAND "${CAPNP_EXECUTABLE}" compile "-o${CAPNPC_CXX_EXECUTABLE}:${_wire_dir}"
        "--src-prefix=$<PATH:GET_PARENT_PATH,${_wire_schema}>"
        "-I${CAPNP_INCLUDE_DIRECTORY}" "${_wire_schema}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_wire_operations}" "${_wire_table}"
    DEPENDS "${_wire_schema}" "${_wire_operations}" "${CAPNP_EXECUTABLE}" "${CAPNPC_CXX_EXECUTABLE}"
    COMMENT "Generating trusted platform wire readers and operation IDs"
    VERBATIM)
add_custom_target(volary_platform_wire DEPENDS "${_wire_header}" "${_wire_source}" "${_wire_table}")
function(_volary_link_platform_wire_source)
    get_target_property(producer EntropyNetworking ENTROPY_REFLECT_GENERATOR_PlatformWire_TARGET)
    add_dependencies(volary_platform_wire "${producer}")
endfunction()
cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL _volary_link_platform_wire_source)
add_dependencies(EntropyNetworking volary_platform_wire)
target_sources(EntropyNetworking PRIVATE "${_wire_source}"
    PUBLIC FILE_SET platform_wire_headers TYPE HEADERS BASE_DIRS "${_wire_base}"
    FILES "${_wire_header}" "${_wire_table}")
