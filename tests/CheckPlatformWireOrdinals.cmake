cmake_minimum_required(VERSION 3.28)

string(RANDOM LENGTH 12 ALPHABET 0123456789abcdef run_id)
set(run_dir "${WORK_DIR}/${run_id}")
set(include_flags "-I${NETWORKING_INCLUDE}\n")
foreach(core_include_directory IN LISTS CORE_INCLUDE)
    string(APPEND include_flags "-I${core_include_directory}\n")
endforeach()

function(check_platform_wire case_name record_fields operation_fields expected_diagnostic)
    set(case_dir "${run_dir}/${case_name}")
    set(header "${case_dir}/Wire.h")
    set(description_dir "${case_dir}/description")
    set(output_dir "${case_dir}/generated")
    file(MAKE_DIRECTORY "${case_dir}")
    file(WRITE "${case_dir}/flags.rsp"
        "-std=c++20\n-DVOLARY_PLATFORM_WIRE_REFLECT_PARSE\n${include_flags}")
    file(WRITE "${case_dir}/headers.txt" "${header}\n")
    file(WRITE "${header}" "
#include <Networking/Protocol/Definition/Field.h>
namespace Volary::PlatformWire {
struct VOLARY_PLATFORM_RECORD Sample {
${record_fields}
};
struct VOLARY_PLATFORM_OPERATIONS Operations {
${operation_fields}
};
}
")
    execute_process(COMMAND "${REFLECT_TOOL}" --describe-only --response-file "${case_dir}/flags.rsp"
        --header-list "${case_dir}/headers.txt" --output-dir "${description_dir}" --source-root "${case_dir}"
        --name fixture --describe Volary::PlatformWire::Operations
        --select volary::wire.record --select volary::wire.operations --select volary::wire.field
        TIMEOUT 20 RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result STREQUAL "0")
        message(FATAL_ERROR "${case_name}: reflection failed (${result})\n${output}\n${error}")
    endif()

    execute_process(COMMAND "${WIRE_TOOL}" --description "${description_dir}/fixture.description.json"
        --output-dir "${output_dir}" --name fixture
        TIMEOUT 20 RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT expected_diagnostic STREQUAL "")
        string(FIND "${output}\n${error}" "${expected_diagnostic}" diagnostic_position)
        if(NOT result STREQUAL "1" OR diagnostic_position EQUAL -1 OR
           EXISTS "${output_dir}/PlatformTypes.capnp" OR EXISTS "${output_dir}/PlatformOperations.inc")
            message(FATAL_ERROR "${case_name}: expected '${expected_diagnostic}' and no generated outputs\n${output}\n${error}")
        endif()
    elseif(NOT result STREQUAL "0")
        message(FATAL_ERROR "${case_name}: generation failed (${result})\n${output}\n${error}")
    endif()
endfunction()

set(automatic_operations [=[
    VOLARY_PLATFORM_MEMBER(Sample, report);
    VOLARY_PLATFORM_MEMBER(Sample, read);
]=])
check_platform_wire(automatic [=[
    VOLARY_PLATFORM_MEMBER(std::uint32_t, count);
    VOLARY_PLATFORM_DEFAULT(bool, enabled, true);
    VOLARY_PLATFORM_ALTERNATIVE(std::uint32_t, number, "numeric", "choice");
    VOLARY_PLATFORM_ALTERNATIVE(Text, label, "text", "choice");
]=] "${automatic_operations}" "")
check_platform_wire(mixed [=[
    VOLARY_PLATFORM_ALTERNATIVE(std::uint32_t, number, "numeric", "choice");
    VOLARY_PLATFORM_ALTERNATIVE_AT(3, Text, label, "text", "choice");
    VOLARY_PLATFORM_DEFAULT_AT(1, bool, enabled, true);
    VOLARY_PLATFORM_MEMBER_AT(0, std::uint32_t, count);
]=] [=[
    VOLARY_PLATFORM_MEMBER(Sample, read);
    VOLARY_PLATFORM_MEMBER_AT(0, Sample, report);
]=] "")
check_platform_wire(duplicate [=[
    VOLARY_PLATFORM_MEMBER_AT(0, std::uint32_t, count);
    VOLARY_PLATFORM_DEFAULT_AT(0, bool, enabled, true);
]=] "${automatic_operations}" "duplicate wire ordinal")
check_platform_wire(out_of_range [=[
    VOLARY_PLATFORM_MEMBER(std::uint32_t, count);
    VOLARY_PLATFORM_DEFAULT_AT(2, bool, enabled, true);
]=] "${automatic_operations}" "contiguous wire ordinals")
check_platform_wire(negative [=[
    VOLARY_PLATFORM_MEMBER_AT(-1, std::uint32_t, count);
]=] "${automatic_operations}" "Invalid platform wire ordinal")

foreach(output IN ITEMS PlatformTypes.capnp PlatformOperations.inc)
    execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files
        "${run_dir}/automatic/generated/${output}" "${run_dir}/mixed/generated/${output}"
        RESULT_VARIABLE result)
    if(NOT result STREQUAL "0")
        message(FATAL_ERROR "Automatic and mixed ordinals produced different ${output}")
    endif()
endforeach()

set(output_dir "${run_dir}/automatic/generated")
set(schema "${output_dir}/PlatformTypes.capnp")
file(READ "${schema}" schema_contents)
set(expected_record [=[
struct Sample {
  count @0 :UInt32;
  enabled @1 :Bool = true;
  choice :union {
    numeric @2 :UInt32;
    text @3 :Text;
  }
}
]=])
string(FIND "${schema_contents}" "${expected_record}" record_position)
file(READ "${output_dir}/PlatformOperations.inc" operations_contents)
if(record_position EQUAL -1 OR NOT operations_contents MATCHES
   "^VOLARY_PLATFORM_OPERATION\\(report,[^\n]*\nVOLARY_PLATFORM_OPERATION\\(read,")
    message(FATAL_ERROR "Platform wire output has unexpected field or operation ordering")
endif()

execute_process(COMMAND "${CAPNP_EXECUTABLE}" compile -o- "--src-prefix=${output_dir}"
    "-I${CAPNP_INCLUDE}" "${schema}" OUTPUT_QUIET
    TIMEOUT 20 RESULT_VARIABLE result ERROR_VARIABLE error)
if(NOT result STREQUAL "0")
    message(FATAL_ERROR "Platform wire schema compilation failed (${result})\n${error}")
endif()

file(REMOVE_RECURSE "${run_dir}")
