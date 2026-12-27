# Optional standalone SQL syntax parser layer.
#
# Two small shared libraries are built from each database's own Bison/Flex
# parser sources:
#   * libpgfuzz_pg_parser           -> PostgreSQL src/backend/parser
#   * libpgfuzz_ivory_oracle_parser -> IvorySQL src/backend/oracle_parser
#
# A minimal backend runtime shim (src/parser/runtime/parser_runtime.c) makes
# those parser sources runnable without a database backend.  Everything is
# hidden except one C entry point per library, so both dialects can live in
# the same process without Bison/Flex symbol collisions.

option(PGFUZZ_ENABLE_PARSER
       "Build local SQL syntax parser libraries from PostgreSQL/IvorySQL sources"
       ON)

set(PGFUZZ_PG_SOURCE_DIR CACHE PATH
    "Path to a configured PostgreSQL source tree (for src/backend/parser)")
set(PGFUZZ_IVORYSQL_SOURCE_DIR CACHE PATH
    "Path to a configured IvorySQL source tree (for src/backend/oracle_parser)")

if(NOT PGFUZZ_ENABLE_PARSER)
    message(STATUS "pg_fuzz parser layer: disabled by PGFUZZ_ENABLE_PARSER=OFF")
    return()
endif()

if(WIN32)
    message(STATUS "pg_fuzz parser layer: disabled on Windows (requires POSIX PG sources)")
    return()
endif()

find_program(PGFUZZ_BISON_EXECUTABLE bison)
find_program(PGFUZZ_FLEX_EXECUTABLE flex)
if(NOT PGFUZZ_BISON_EXECUTABLE OR NOT PGFUZZ_FLEX_EXECUTABLE)
    message(STATUS "pg_fuzz parser layer: disabled (bison/flex not found)")
    return()
endif()

function(pgfuzz_find_source_tree kind out_var)
    if(kind STREQUAL "PG")
        set(candidates
            "${PGFUZZ_PG_SOURCE_DIR}"
            "$ENV{PGFUZZ_PG_SOURCE_DIR}"
            "${CMAKE_CURRENT_SOURCE_DIR}/../postgresql-16.4"
            "/home/rjdb_opt/pgfuzz-env/postgresql-16.4"
            "D:/code/postgres-REL_16_4")
        set(required
            "src/include/pg_config.h"
            "src/backend/parser/gram.y"
            "src/backend/parser/scan.l"
            "src/backend/parser/parser.c"
            "src/backend/parser/scansup.c"
            "src/backend/parser/gramparse.h"
            "src/common/kwlist_d.h")
    elseif(kind STREQUAL "IVORY")
        set(candidates
            "${PGFUZZ_IVORYSQL_SOURCE_DIR}"
            "$ENV{PGFUZZ_IVORYSQL_SOURCE_DIR}"
            "${CMAKE_CURRENT_SOURCE_DIR}/../ivorysql6-src"
            "/home/rjdb_opt/pgfuzz-env/ivorysql6-src"
            "D:/code/IvorySQL")
        set(required
            "src/include/pg_config.h"
            "src/backend/oracle_parser/ora_gram.y"
            "src/backend/oracle_parser/ora_scan.l"
            "src/backend/oracle_parser/liboracle_parser.c"
            "src/backend/oracle_parser/ora_gramparse.h"
            "src/backend/oracle_parser/ora_keywords.c"
            "src/backend/oracle_parser/ora_kwlist_d.h"
            "src/backend/parser/scansup.c")
    else()
        message(FATAL_ERROR "pg_fuzz parser: unknown source kind ${kind}")
    endif()
    foreach(candidate IN LISTS candidates)
        if(NOT candidate)
            continue()
        endif()
        if(NOT IS_DIRECTORY "${candidate}")
            continue()
        endif()
        set(ok TRUE)
        foreach(rel IN LISTS required)
            if(NOT EXISTS "${candidate}/${rel}")
                set(ok FALSE)
                break()
            endif()
        endforeach()
        if(ok)
            get_filename_component(resolved "${candidate}" ABSOLUTE)
            set(${out_var} "${resolved}" PARENT_SCOPE)
            return()
        endif()
    endforeach()
    set(${out_var} "" PARENT_SCOPE)
endfunction()

pgfuzz_find_source_tree(PG _pg_tree)
pgfuzz_find_source_tree(IVORY _ivory_tree)
if(NOT _pg_tree OR NOT _ivory_tree)
    if(NOT _pg_tree)
        message(STATUS "pg_fuzz parser layer: PostgreSQL source tree not found; "
                       "set -DPGFUZZ_PG_SOURCE_DIR=/path/to/postgresql-16.4")
    endif()
    if(NOT _ivory_tree)
        message(STATUS "pg_fuzz parser layer: IvorySQL source tree not found; "
                       "set -DPGFUZZ_IVORYSQL_SOURCE_DIR=/path/to/ivorysql")
    endif()
    message(STATUS "pg_fuzz parser layer: disabled (source trees unavailable)")
    return()
endif()

message(STATUS "pg_fuzz parser layer: PostgreSQL sources ${_pg_tree}")
message(STATUS "pg_fuzz parser layer: IvorySQL sources ${_ivory_tree}")

set(_parser_runtime "${CMAKE_CURRENT_SOURCE_DIR}/src/parser/runtime/parser_runtime.c")

function(pgfuzz_copy_parser_file src dst)
    if(NOT EXISTS "${src}")
        message(FATAL_ERROR "pg_fuzz parser source missing: ${src}")
    endif()
    configure_file("${src}" "${dst}" COPYONLY)
endfunction()

# ---------------------------------------------------------------------------
# PostgreSQL parser library
# ---------------------------------------------------------------------------
set(_pg_build "${CMAKE_CURRENT_BINARY_DIR}/parser/pg")
file(MAKE_DIRECTORY "${_pg_build}")
pgfuzz_copy_parser_file("${_pg_tree}/src/backend/parser/gram.y" "${_pg_build}/gram.y")
pgfuzz_copy_parser_file("${_pg_tree}/src/backend/parser/scan.l" "${_pg_build}/scan.l")
pgfuzz_copy_parser_file("${_pg_tree}/src/backend/parser/parser.c" "${_pg_build}/parser.c")
pgfuzz_copy_parser_file("${_pg_tree}/src/backend/parser/scansup.c" "${_pg_build}/scansup.c")
pgfuzz_copy_parser_file("${_pg_tree}/src/backend/parser/gramparse.h" "${_pg_build}/gramparse.h")
pgfuzz_copy_parser_file("${_pg_tree}/src/common/keywords.c" "${_pg_build}/keywords.c")
pgfuzz_copy_parser_file("${_pg_tree}/src/common/kwlist_d.h" "${_pg_build}/kwlist_d.h")

add_custom_command(
    OUTPUT "${_pg_build}/gram.c" "${_pg_build}/gram.h"
    COMMAND "${PGFUZZ_BISON_EXECUTABLE}" -Wno-deprecated -d
            -o "${_pg_build}/gram.c" "${_pg_build}/gram.y"
    DEPENDS "${_pg_build}/gram.y"
    WORKING_DIRECTORY "${_pg_build}"
    VERBATIM)
add_custom_command(
    OUTPUT "${_pg_build}/scan.c"
    COMMAND "${PGFUZZ_FLEX_EXECUTABLE}" -CF
            -o "${_pg_build}/scan.c" "${_pg_build}/scan.l"
    DEPENDS "${_pg_build}/scan.l"
    WORKING_DIRECTORY "${_pg_build}"
    VERBATIM)

add_library(pgfuzz_pg_parser SHARED
    "${_parser_runtime}"
    "${_pg_build}/gram.c"
    "${_pg_build}/scan.c"
    "${_pg_build}/parser.c"
    "${_pg_build}/scansup.c"
    "${_pg_build}/keywords.c"
    "${_pg_tree}/src/common/kwlookup.c"
    "${_pg_tree}/src/backend/nodes/makefuncs.c"
    "${_pg_tree}/src/backend/nodes/list.c"
    "${_pg_tree}/src/backend/nodes/value.c")
set_target_properties(pgfuzz_pg_parser PROPERTIES
    C_STANDARD 99
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS ON
    C_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
    POSITION_INDEPENDENT_CODE ON)
target_include_directories(pgfuzz_pg_parser PRIVATE
    "${_pg_build}"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/parser"
    "${_pg_tree}/src/include"
    "${_pg_tree}/src/backend"
    "${_pg_tree}/src/backend/parser")
target_compile_definitions(pgfuzz_pg_parser PRIVATE
    _GNU_SOURCE
    PGFUZZ_PARSER_EXPORT=pg_parser_parse)
target_compile_options(pgfuzz_pg_parser PRIVATE
    -fvisibility=hidden
    -Wno-unused-function
    -Wno-implicit-function-declaration)
target_link_libraries(pgfuzz_pg_parser PRIVATE m)
target_link_options(pgfuzz_pg_parser PRIVATE -Wl,-Bsymbolic)

# ---------------------------------------------------------------------------
# IvorySQL Oracle-compatible parser library
# ---------------------------------------------------------------------------
set(_ora_build "${CMAKE_CURRENT_BINARY_DIR}/parser/ivory_oracle")
file(MAKE_DIRECTORY "${_ora_build}")
pgfuzz_copy_parser_file("${_ivory_tree}/src/backend/oracle_parser/ora_gram.y"
                        "${_ora_build}/ora_gram.y")
pgfuzz_copy_parser_file("${_ivory_tree}/src/backend/oracle_parser/ora_scan.l"
                        "${_ora_build}/ora_scan.l")
pgfuzz_copy_parser_file("${_ivory_tree}/src/backend/oracle_parser/liboracle_parser.c"
                        "${_ora_build}/liboracle_parser.c")
pgfuzz_copy_parser_file("${_ivory_tree}/src/backend/oracle_parser/ora_gramparse.h"
                        "${_ora_build}/ora_gramparse.h")
pgfuzz_copy_parser_file("${_ivory_tree}/src/backend/oracle_parser/ora_keywords.c"
                        "${_ora_build}/ora_keywords.c")
pgfuzz_copy_parser_file("${_ivory_tree}/src/backend/oracle_parser/ora_kwlist_d.h"
                        "${_ora_build}/ora_kwlist_d.h")
pgfuzz_copy_parser_file("${_ivory_tree}/src/backend/parser/scansup.c"
                        "${_ora_build}/scansup.c")

add_custom_command(
    OUTPUT "${_ora_build}/ora_gram.c" "${_ora_build}/ora_gram.h"
    COMMAND "${PGFUZZ_BISON_EXECUTABLE}" -Wno-deprecated -d
            -o "${_ora_build}/ora_gram.c" "${_ora_build}/ora_gram.y"
    DEPENDS "${_ora_build}/ora_gram.y"
    WORKING_DIRECTORY "${_ora_build}"
    VERBATIM)
add_custom_command(
    OUTPUT "${_ora_build}/ora_scan.c"
    COMMAND "${PGFUZZ_FLEX_EXECUTABLE}" -CF
            -o "${_ora_build}/ora_scan.c" "${_ora_build}/ora_scan.l"
    DEPENDS "${_ora_build}/ora_scan.l"
    WORKING_DIRECTORY "${_ora_build}"
    VERBATIM)

set(_ora_entry "${CMAKE_CURRENT_SOURCE_DIR}/src/parser/ivory_oracle_parser_entry.c")
set_source_files_properties("${_ora_entry}" PROPERTIES
    OBJECT_DEPENDS "${_ora_build}/liboracle_parser.c;${_ora_build}/ora_gram.h")

add_library(pgfuzz_ivory_oracle_parser SHARED
    "${_parser_runtime}"
    "${_ora_entry}"
    "${_ora_build}/ora_gram.c"
    "${_ora_build}/ora_scan.c"
    "${_ora_build}/ora_keywords.c"
    "${_ora_build}/scansup.c"
    "${_ivory_tree}/src/common/kwlookup.c"
    "${_ivory_tree}/src/backend/nodes/makefuncs.c"
    "${_ivory_tree}/src/backend/nodes/list.c"
    "${_ivory_tree}/src/backend/nodes/value.c")
set_target_properties(pgfuzz_ivory_oracle_parser PROPERTIES
    C_STANDARD 99
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS ON
    C_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
    POSITION_INDEPENDENT_CODE ON)
target_include_directories(pgfuzz_ivory_oracle_parser PRIVATE
    "${_ora_build}"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/parser"
    "${_ivory_tree}/src/include"
    "${_ivory_tree}/src/backend"
    "${_ivory_tree}/src/backend/parser"
    "${_ivory_tree}/src/backend/oracle_parser")
target_compile_definitions(pgfuzz_ivory_oracle_parser PRIVATE
    _GNU_SOURCE
    PGFUZZ_PARSER_EXPORT=ivory_oracle_parser_parse
    PGFUZZ_ORACLE_PARSER)
target_compile_options(pgfuzz_ivory_oracle_parser PRIVATE
    -fvisibility=hidden
    -Wno-unused-function
    -Wno-implicit-function-declaration)
target_link_libraries(pgfuzz_ivory_oracle_parser PRIVATE m)
target_link_options(pgfuzz_ivory_oracle_parser PRIVATE -Wl,-Bsymbolic)

set(HAVE_PGFUZZ_PARSER TRUE)
set(PGFUZZ_PARSER_ENABLED TRUE)
target_link_libraries(sqlsmith
    pgfuzz_pg_parser
    pgfuzz_ivory_oracle_parser)