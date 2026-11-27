add_executable(entropy-platform-wire-gen main.cpp)
add_executable(EntropyNetworking::PlatformWireGen ALIAS entropy-platform-wire-gen)
target_compile_features(entropy-platform-wire-gen PRIVATE cxx_std_20)
find_package(LLVM CONFIG REQUIRED)
target_include_directories(entropy-platform-wire-gen PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../src")
target_include_directories(entropy-platform-wire-gen SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
target_link_libraries(entropy-platform-wire-gen PRIVATE EntropyCore::Reflect LLVMSupport)

if(WIN32)
    target_compile_definitions(entropy-platform-wire-gen PRIVATE NOMINMAX)
endif()

include(GNUInstallDirs)
install(TARGETS entropy-platform-wire-gen RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
