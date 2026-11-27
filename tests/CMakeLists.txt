# Test configuration for EntropyNetworking

find_package(GTest CONFIG REQUIRED)

# Test executable
add_executable(EntropyNetworkingTests
    PlatformWireTests.cpp
    PropertyHashTests.cpp
    PropertyRegistryTests.cpp
    PropertyTypesTests.cpp
    ComponentSchemaTests.cpp
    ComponentSchemaRegistryTests.cpp
    SchemaGenerationTests.cpp
    SchemaNackTrackerTests.cpp
    ConnectionManagerTests.cpp
    WebRTCConnectionTests.cpp
    WebRTCIntegrationTests.cpp
    SchemaIntegrationTests.cpp
    LocalIpcTests.cpp
    CallbackFanoutTests.cpp
    ConnectionManagerLifecycleTests.cpp
    ManagerMetricsTests.cpp
    NetworkSessionNackTests.cpp
    NetworkSessionHandshakeTests.cpp
    NetworkSessionPropertyChannelTests.cpp
    NetworkSessionActionTests.cpp
    HttpClientTests.cpp
    HttpClientRobustnessTests.cpp
    HttpClientWebDAVIntegrationTest.cpp
    HttpClientStreamingTests.cpp
    SharedMemoryTransportTests.cpp
    NetworkSessionPermissionTests.cpp
)

# Tests link libraries

target_link_libraries(EntropyNetworkingTests
    PRIVATE
        EntropyNetworking
        GTest::gtest
        GTest::gtest_main
)

# Link Winsock on Windows for test-local raw socket server
if (WIN32)
    target_link_libraries(EntropyNetworkingTests PRIVATE ws2_32)
endif()

# Reflection tables for SchemaGenerationTests; entropy_reflect comes from EntropyCore's cmake module
if(NOT COMMAND entropy_reflect)
    message(FATAL_ERROR "EntropyNetworking tests need entropy_reflect() from EntropyCore's cmake/EntropyReflect.cmake; configure from the monorepo")
endif()

entropy_reflect(EntropyNetworkingTests
    NAME schema_generation_tests
    PREFIX Schema
    HEADERS SchemaGenerationTestTypes.h
    SELECT entropy::class entropy::field
    PARSE_DEFINE ENTROPY_REFLECT_PARSE
    GENERATE Reflect
    BASELINE_DIR generated
    BASELINE_TRIPLE x86_64-pc-windows-msvc
)

target_include_directories(EntropyNetworkingTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

# Enable testing
include(GoogleTest)
gtest_discover_tests(EntropyNetworkingTests)

set(_wire_reflect_tool "${ENTROPY_REFLECT_EXECUTABLE}")
if(NOT _wire_reflect_tool AND TARGET EntropyCore::ReflectTool)
    set(_wire_reflect_tool "$<TARGET_FILE:EntropyCore::ReflectTool>")
elseif(NOT _wire_reflect_tool AND TARGET entropy-reflect)
    set(_wire_reflect_tool "$<TARGET_FILE:entropy-reflect>")
endif()

if(_wire_reflect_tool)
    add_test(NAME EntropyNetworking.PlatformWireOrdinalGeneration
        COMMAND "${CMAKE_COMMAND}"
            "-DREFLECT_TOOL=${_wire_reflect_tool}"
            "-DWIRE_TOOL=$<TARGET_FILE:EntropyNetworking::PlatformWireGen>"
            "-DCAPNP_EXECUTABLE=${CAPNP_EXECUTABLE}"
            "-DCAPNP_INCLUDE=${CAPNP_INCLUDE_DIRECTORY}"
            "-DNETWORKING_INCLUDE=${CMAKE_CURRENT_SOURCE_DIR}/../src"
            "-DCORE_INCLUDE=$<TARGET_PROPERTY:EntropyCore::Core,INTERFACE_INCLUDE_DIRECTORIES>"
            "-DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/platform-wire-ordinals/$<CONFIG>"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/CheckPlatformWireOrdinals.cmake")
    set_tests_properties(EntropyNetworking.PlatformWireOrdinalGeneration PROPERTIES TIMEOUT 180)
endif()


# Fuzzing target (optional)
option(ENABLE_FUZZING "Build fuzzing targets (requires Clang/libFuzzer)" OFF)

if(ENABLE_FUZZING)
    if (CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        add_executable(entropy_unix_frame_fuzz
            FuzzUnixFrame.cpp
        )
        # Do not add heavy dependencies; fuzz harness is standalone
        target_compile_options(entropy_unix_frame_fuzz PRIVATE -O1)
        # Link flags will be provided by CI; keep target simple here
        set_target_properties(entropy_unix_frame_fuzz PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/tests)
    else()
        message(WARNING "ENABLE_FUZZING is ON but compiler is not Clang; skipping fuzz target.")
    endif()
endif()
