# 从真正装入 DLL 的静态归档生成确定性 .def；CMake 的自动导出只能看到直接源对象，
# 看不到 WHOLE_ARCHIVE 解包出来的成员。
if(NOT NM OR NOT ARCHIVES OR NOT OUTPUT)
    message(FATAL_ERROR "GenerateEngineExports: NM, ARCHIVES and OUTPUT are required")
endif()
string(REPLACE "|" ";" archive_list "${ARCHIVES}")
execute_process(
    COMMAND "${NM}" --defined-only --extern-only --no-demangle ${archive_list}
    OUTPUT_VARIABLE nm_output
    ERROR_VARIABLE nm_error
    RESULT_VARIABLE nm_result
)
if(NOT nm_result EQUAL 0)
    message(FATAL_ERROR "GenerateEngineExports: llvm-nm failed: ${nm_error}")
endif()
string(REPLACE "\r\n" "\n" nm_output "${nm_output}")
string(REPLACE "\n" ";" nm_lines "${nm_output}")
set(seen_names "")
set(export_lines "EXPORTS\n")
foreach(nm_line IN LISTS nm_lines)
    # LTCG (/GL) 归档的 llvm-nm 不给出地址，而以连字符占位；仍应视为已定义符号。
    if(nm_line MATCHES "^([0-9A-Fa-f]+|-+) ([TDBRGWV]) (.+)$")
        set(symbol_kind "${CMAKE_MATCH_2}")
        set(symbol_name "${CMAKE_MATCH_3}")
        if(symbol_name STREQUAL "mcEngineAbiVersion" OR symbol_name IN_LIST seen_names)
            continue()
        endif()
        if(symbol_name MATCHES "^__real@" OR symbol_name MATCHES "^__xmm@" OR symbol_name MATCHES "^_Avx" OR symbol_name MATCHES "^\\?\\?__[EF]" OR symbol_name MATCHES "^\\?\\?_B" OR symbol_name MATCHES "^\\?\\?_C@")
            continue()
        endif()
        if(symbol_kind STREQUAL "T")
            string(APPEND export_lines "    ${symbol_name}\n")
        else()
            string(APPEND export_lines "    ${symbol_name} DATA\n")
        endif()
        list(APPEND seen_names "${symbol_name}")
    endif()
endforeach()
list(LENGTH seen_names export_total)
file(WRITE "${OUTPUT}" "${export_lines}")
message(STATUS "GenerateEngineExports: wrote ${export_total} exports to ${OUTPUT}")
