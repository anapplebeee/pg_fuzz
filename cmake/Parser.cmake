# Optional standalone SQL syntax parser layer.
#
# Three small shared libraries are built from each database's own Bison/Flex
# parser sources:
#   * libpgfuzz_pg_parser             -> PostgreSQL src/backend/parser
#   * libpgfuzz_ivory_oracle_parser   -> IvorySQL src/backend/oracle_parser
#   * libpgfuzz_opengauss_parser      -> openGauss src/common/backend/parser
#
# A minimal backend runtime shim makes those parser sources runnable without a
# database backend.  Everything is hidden except one C entry point per library,
# so multiple dialects can live in the same process without Bison/Flex symbol
# collisions.

option(PGFUZZ_ENABLE_PARSER
       "Build local SQL syntax parser libraries from PostgreSQL/IvorySQL/openGauss sources"
       ON)

set(PGFUZZ_PG_SOURCE_DIR CACHE PATH
    "Path to a configured PostgreSQL source tree (for src/backend/parser)")
set(PGFUZZ_IVORYSQL_SOURCE_DIR CACHE PATH
    "Path to a configured IvorySQL source tree (for src/backend/oracle_parser)")
set(PGFUZZ_OPENGAUSS_SOURCE_DIR "" CACHE PATH
    "Path to an openGauss source tree (for src/common/backend/parser)")
set(PGFUZZ_OPENGAUSS_CONFIG_DIR "" CACHE PATH
    "Directory containing openGauss configured pg_config.h/pg_config_os.h/pg_config_version.h (defaults to PGFUZZ_OPENGAUSS_SOURCE_DIR/src/include)")

if(NOT PGFUZZ_ENABLE_PARSER)
    message(STATUS "pg_fuzz parser layer: disabled by PGFUZZ_ENABLE_PARSER=OFF")
    return()
endif()

if(WIN32)
    message(STATUS "pg_fuzz parser layer: disabled on Windows (requires POSIX database sources)")
    return()
endif()

find_program(PGFUZZ_BISON_EXECUTABLE bison)
find_program(PGFUZZ_FLEX_EXECUTABLE flex)
find_program(PGFUZZ_PERL_EXECUTABLE perl)
if(NOT PGFUZZ_BISON_EXECUTABLE OR NOT PGFUZZ_FLEX_EXECUTABLE)
    message(STATUS "pg_fuzz parser layer: disabled (bison/flex not found)")
    return()
endif()
if(NOT PGFUZZ_PERL_EXECUTABLE)
    message(STATUS "pg_fuzz parser layer: openGauss parser disabled (perl not found)")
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
    elseif(kind STREQUAL "OPENGAUSS")
        set(candidates
            "${PGFUZZ_OPENGAUSS_SOURCE_DIR}"
            "$ENV{PGFUZZ_OPENGAUSS_SOURCE_DIR}"
            "${CMAKE_CURRENT_SOURCE_DIR}/../openGauss-server"
            "/home/rjdb_opt/pgfuzz-env/openGauss-server"
            "D:/code/openGauss-server")
        set(required
            "src/common/backend/parser/gram.y"
            "src/common/backend/parser/scan.l"
            "src/common/backend/parser/parser.cpp"
            "src/common/backend/parser/scansup.cpp"
            "src/common/backend/parser/keywords.cpp"
            "src/common/backend/parser/kwlookup.cpp"
            "src/common/backend/nodes/list.cpp"
            "src/common/backend/nodes/makefuncs.cpp"
            "src/common/backend/nodes/value.cpp"
            "src/common/backend/nodes/nodes.cpp"
            "src/common/backend/nodes/bitmapset.cpp"
            "src/include/utils/errcodes.h"
            "src/include/parser/kwlist.h"
            "src/include/securec.h"
            "src/tools/gen_keywordlist.pl"
            "src/tools/PerfectHash.pm"
            "src/common/backend/utils/errcodes.txt"
            "src/common/backend/utils/generate-errcodes.pl")
        set(required_generated
            "src/include/utils/errcodes.h")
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
# openGauss source trees are often unconfigured; do not require generated
# errcodes.h from the source tree because CMake regenerates it in the build.
set(_og_tree "")
foreach(candidate
        "${PGFUZZ_OPENGAUSS_SOURCE_DIR}"
        "$ENV{PGFUZZ_OPENGAUSS_SOURCE_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/../openGauss-server"
        "/home/rjdb_opt/pgfuzz-env/openGauss-server"
        "D:/code/openGauss-server")
    if(NOT candidate)
        continue()
    endif()
    if(NOT IS_DIRECTORY "${candidate}")
        continue()
    endif()
    set(_og_ok TRUE)
    foreach(rel
            "src/common/backend/parser/gram.y"
            "src/common/backend/parser/scan.l"
            "src/common/backend/parser/parser.cpp"
            "src/common/backend/parser/scansup.cpp"
            "src/common/backend/parser/keywords.cpp"
            "src/common/backend/parser/kwlookup.cpp"
            "src/common/backend/nodes/list.cpp"
            "src/common/backend/nodes/makefuncs.cpp"
            "src/common/backend/nodes/value.cpp"
            "src/common/backend/nodes/nodes.cpp"
            "src/common/backend/nodes/bitmapset.cpp"
            "src/include/parser/kwlist.h"
            "src/include/securec.h"
            "src/tools/gen_keywordlist.pl"
            "src/tools/PerfectHash.pm"
            "src/common/backend/utils/errcodes.txt"
            "src/common/backend/utils/generate-errcodes.pl")
        if(NOT EXISTS "${candidate}/${rel}")
            set(_og_ok FALSE)
            break()
        endif()
    endforeach()
    if(_og_ok)
        get_filename_component(_og_tree "${candidate}" ABSOLUTE)
        break()
    endif()
endforeach()

set(_parser_runtime "${CMAKE_CURRENT_SOURCE_DIR}/src/parser/runtime/parser_runtime.c")

function(pgfuzz_copy_parser_file src dst)
    if(NOT EXISTS "${src}")
        message(FATAL_ERROR "pg_fuzz parser source missing: ${src}")
    endif()
    configure_file("${src}" "${dst}" COPYONLY)
endfunction()

set(PGFUZZ_PARSER_ENABLED FALSE)
set(PGFUZZ_OPENGAUSS_PARSER_ENABLED FALSE)

# ---------------------------------------------------------------------------
# PostgreSQL + IvorySQL Oracle parser libraries (existing paired build)
# ---------------------------------------------------------------------------
if(_pg_tree AND _ivory_tree)
    message(STATUS "pg_fuzz parser layer: PostgreSQL sources ${_pg_tree}")
    message(STATUS "pg_fuzz parser layer: IvorySQL sources ${_ivory_tree}")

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
else()
    if(NOT _pg_tree)
        message(STATUS "pg_fuzz parser layer: PostgreSQL source tree not found; "
                       "set -DPGFUZZ_PG_SOURCE_DIR=/path/to/postgresql-16.4")
    endif()
    if(NOT _ivory_tree)
        message(STATUS "pg_fuzz parser layer: IvorySQL source tree not found; "
                       "set -DPGFUZZ_IVORYSQL_SOURCE_DIR=/path/to/ivorysql")
    endif()
    message(STATUS "pg_fuzz parser layer: PostgreSQL/IvorySQL parsers disabled")
endif()

# ---------------------------------------------------------------------------
# openGauss parser library (built independently when its source/configured
# headers are available)
# ---------------------------------------------------------------------------
if(_og_tree AND PGFUZZ_PERL_EXECUTABLE)
    set(_og_config_dir "${PGFUZZ_OPENGAUSS_CONFIG_DIR}")
    if(NOT _og_config_dir)
        set(_og_config_dir "${_og_tree}/src/include")
    endif()
    set(_og_config_ok TRUE)
    foreach(header "pg_config.h" "pg_config_os.h" "pg_config_version.h")
        if(NOT EXISTS "${_og_config_dir}/${header}")
            set(_og_config_ok FALSE)
            message(STATUS "pg_fuzz parser layer: openGauss configured header "
                           "${_og_config_dir}/${header} not found")
            break()
        endif()
    endforeach()
    if(NOT _og_config_ok)
        message(STATUS "pg_fuzz parser layer: openGauss parser disabled; set "
                       "-DPGFUZZ_OPENGAUSS_CONFIG_DIR=/path/to/configured/include")
    else()
        message(STATUS "pg_fuzz parser layer: openGauss sources ${_og_tree}")
        message(STATUS "pg_fuzz parser layer: openGauss config headers ${_og_config_dir}")
        set(_og_build "${CMAKE_CURRENT_BINARY_DIR}/parser/opengauss")
        set(_og_include "${_og_build}/include")
        file(MAKE_DIRECTORY
            "${_og_build}"
            "${_og_include}/parser"
            "${_og_include}/utils")

        # Use the configured pg_config.h but drop feature macros that belong
        # to the installed server build and do not match the source headers.
        file(READ "${_og_config_dir}/pg_config.h" _og_pg_config_text)
        string(REGEX REPLACE "#define ENABLE_GSS[^\n]*" "#undef ENABLE_GSS"
               _og_pg_config_text "${_og_pg_config_text}")
        string(REGEX REPLACE "#define ENABLE_PRIVATEGAUSS[^\n]*" "#undef ENABLE_PRIVATEGAUSS"
               _og_pg_config_text "${_og_pg_config_text}")
        file(WRITE "${_og_include}/pg_config.h" "${_og_pg_config_text}")
        pgfuzz_copy_parser_file("${_og_config_dir}/pg_config_os.h"
                                "${_og_include}/pg_config_os.h")
        pgfuzz_copy_parser_file("${_og_config_dir}/pg_config_version.h"
                                "${_og_include}/pg_config_version.h")

        add_custom_command(
            OUTPUT "${_og_include}/utils/errcodes.h"
            COMMAND sh -c
                    "${PGFUZZ_PERL_EXECUTABLE} generate-errcodes.pl errcodes.txt > '${_og_include}/utils/errcodes.h'"
            DEPENDS
                "${_og_tree}/src/common/backend/utils/errcodes.txt"
                "${_og_tree}/src/common/backend/utils/generate-errcodes.pl"
            WORKING_DIRECTORY "${_og_tree}/src/common/backend/utils"
            VERBATIM)
        add_custom_command(
            OUTPUT "${_og_include}/parser/kwlist_d.h"
            COMMAND "${PGFUZZ_PERL_EXECUTABLE}"
                    -I "${_og_tree}/src/tools"
                    "${_og_tree}/src/tools/gen_keywordlist.pl"
                    --extern "${_og_tree}/src/include/parser/kwlist.h"
            DEPENDS
                "${_og_tree}/src/include/parser/kwlist.h"
                "${_og_tree}/src/tools/gen_keywordlist.pl"
                "${_og_tree}/src/tools/PerfectHash.pm"
            WORKING_DIRECTORY "${_og_include}/parser"
            VERBATIM)
        add_custom_command(
            OUTPUT "${_og_build}/gram.cpp" "${_og_build}/gram.hpp"
                   "${_og_include}/parser/gram.hpp"
            COMMAND "${PGFUZZ_BISON_EXECUTABLE}" -d -o gram.cpp
                    "${_og_tree}/src/common/backend/parser/gram.y"
            COMMAND sh -c "sed -i 's/YY_NULL nullptr/YY_NULL 0/g' gram.cpp"
            COMMAND sh -c "sed -i 's/# define YYINITDEPTH .*/# define YYINITDEPTH 1000/g' gram.cpp"
            COMMAND "${CMAKE_COMMAND}" -E copy
                    "${_og_build}/gram.hpp" "${_og_include}/parser/gram.hpp"
            DEPENDS "${_og_tree}/src/common/backend/parser/gram.y"
            WORKING_DIRECTORY "${_og_build}"
            VERBATIM)
        add_custom_command(
            OUTPUT "${_og_build}/scan.inc"
            COMMAND "${PGFUZZ_FLEX_EXECUTABLE}" -CF -b -p -p -o scan.inc
                    "${_og_tree}/src/common/backend/parser/scan.l"
            COMMAND sh -c "sed -i 's/YY_NULL/YY_ZERO/g' scan.inc"
            COMMAND sh -c "rm -f lex.backup"
            DEPENDS "${_og_tree}/src/common/backend/parser/scan.l"
            WORKING_DIRECTORY "${_og_build}"
            VERBATIM)
        add_custom_target(pgfuzz_opengauss_parser_generated DEPENDS
            "${_og_include}/utils/errcodes.h"
            "${_og_include}/parser/kwlist_d.h"
            "${_og_build}/gram.cpp"
            "${_og_build}/gram.hpp"
            "${_og_include}/parser/gram.hpp"
            "${_og_build}/scan.inc")

        add_library(pgfuzz_opengauss_parser SHARED
            "${CMAKE_CURRENT_SOURCE_DIR}/src/parser/runtime/parser_runtime_opengauss.cpp"
            "${_og_build}/gram.cpp"
            "${_og_tree}/src/common/backend/parser/parser.cpp"
            "${_og_tree}/src/common/backend/parser/keywords.cpp"
            "${_og_tree}/src/common/backend/parser/kwlookup.cpp"
            "${_og_tree}/src/common/backend/parser/scansup.cpp"
            "${_og_tree}/src/common/backend/nodes/list.cpp"
            "${_og_tree}/src/common/backend/nodes/makefuncs.cpp"
            "${_og_tree}/src/common/backend/nodes/value.cpp"
            "${_og_tree}/src/common/backend/nodes/nodes.cpp"
            "${_og_tree}/src/common/backend/nodes/bitmapset.cpp")
        add_dependencies(pgfuzz_opengauss_parser pgfuzz_opengauss_parser_generated)
        set_target_properties(pgfuzz_opengauss_parser PROPERTIES
            CXX_STANDARD 14
            CXX_STANDARD_REQUIRED ON
            CXX_EXTENSIONS ON
            CXX_VISIBILITY_PRESET hidden
            VISIBILITY_INLINES_HIDDEN ON
            POSITION_INDEPENDENT_CODE ON)
        target_include_directories(pgfuzz_opengauss_parser PRIVATE
            "${_og_include}"
            "${_og_build}"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/parser"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/parser/runtime/opengauss_compat"
            "${_og_tree}/src/include"
            "${_og_tree}/src/include/parser"
            "${_og_tree}/src/common/backend/parser"
            "${_og_tree}/src/lib/gstrace"
            "${_og_config_dir}")
        target_compile_definitions(pgfuzz_opengauss_parser PRIVATE
            _GNU_SOURCE
            PGXC
            ENABLE_GSTRACE
            _POSIX_PTHREAD_SEMANTICS
            _REENTRANT
            STREAMPLAN
            _THREAD_SAFE
            USE_SPQ
            _GLIBCXX_USE_CXX11_ABI=0)
        target_compile_options(pgfuzz_opengauss_parser PRIVATE
            -fvisibility=hidden
            -w)
        target_link_libraries(pgfuzz_opengauss_parser PRIVATE m)
        target_link_options(pgfuzz_opengauss_parser PRIVATE -Wl,-Bsymbolic)

        set(HAVE_PGFUZZ_OPENGAUSS_PARSER TRUE)
        set(PGFUZZ_OPENGAUSS_PARSER_ENABLED TRUE)
        target_link_libraries(sqlsmith pgfuzz_opengauss_parser)
    endif()
elseif(NOT _og_tree)
    message(STATUS "pg_fuzz parser layer: openGauss source tree not found; "
                   "set -DPGFUZZ_OPENGAUSS_SOURCE_DIR=/path/to/openGauss-server")
endif()