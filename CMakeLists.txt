cmake_minimum_required(VERSION 3.14)
project(SQLsmith LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_MODULE_PATH ${CMAKE_CURRENT_SOURCE_DIR}/cmake/modules)

include(FeatureTests)

Option(USE_UPSTREAM_LIBPQXX "Fetch and use libpqxx from Github.")



# define our executable early, so we can set the properties, based on our dependencies
add_executable(sqlsmith)
target_sources(sqlsmith PRIVATE
        src/relmodel.cc src/schema.cc src/random.cc src/prod.cc src/query_depth.cc
        src/expr.cc src/grammar.cc src/grammar_ext.cc
        src/grammar_tree.cc src/grammar_tree.hh
        src/query_depth.hh src/grammar_ext.hh src/grammar_manifest.hh
        src/keyword_manifest.hh src/keyword_manifest.cc
        src/oracle_grammar.cc src/oracle_official_grammar.cc
        src/query_budget.cc src/query_budget.hh
        src/sql_shape.cc src/sql_shape.hh
        src/family_scheduler.cc src/family_scheduler.hh
        src/result_verify.cc src/result_verify.hh
        src/target_rotation.cc src/target_rotation.hh
        src/package_meta.cc src/package_meta.hh
        src/builtin_catalog.cc src/builtin_catalog.hh
        src/builtin_arg_policy.cc src/builtin_arg_policy.hh
        src/pg_builtin.cc src/pg_builtin.hh
        src/scenario_prods.cc src/scenario_prods.hh
        src/type_value.cc src/type_value.hh
        src/skip_filter.cc src/skip_filter.hh
        src/live_pretest.cc src/live_pretest.hh
        src/run_report.cc src/run_report.hh src/live_verify.cc src/live_verify.hh
        src/sql_minimizer.cc src/sql_minimizer.hh
        src/log.cc src/dump.cc src/impedance.cc src/sqlsmith.cc src/postgres.cc
        src/dialect.cc src/dialect.hh src/meta_generator.cc src/meta_generator.hh
        src/server_version.cc src/server_version.hh
        src/ivory_oracle.cc src/ivory_oracle.hh
        src/opengauss.cc src/opengauss.hh src/opengauss_grammar.cc
        src/oracle_official.cc src/oracle_official.hh
        src/parser/base_parser.cc src/parser/base_parser.hh
        src/parser/pg_parser.cc src/parser/pg_parser.hh
        src/parser/ivory_oracle_parser.cc src/parser/ivory_oracle_parser.hh
        src/parser/opengauss_parser.cc src/parser/opengauss_parser.hh
        src/parser/parser_abi.h
        src/redis_protocol.cc src/redis_protocol.hh
        src/redis_client.cc src/redis_client.hh
        src/redis_catalog.cc src/redis_catalog.hh
        src/redis_model.cc src/redis_model.hh
        src/redis_generator.cc src/redis_generator.hh
        src/redis_fuzz.cc src/redis_fuzz.hh)

target_include_directories(sqlsmith PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_BINARY_DIR})

target_link_libraries(sqlsmith PostgreSQL::PostgreSQL)
find_package(Threads REQUIRED)
target_link_libraries(sqlsmith Threads::Threads)

# Workaround for outdated cmake packages on debian
set(PostgreSQL_ADDITIONAL_VERSIONS 11 12 13 14)
find_package(PostgreSQL REQUIRED)

if (NOT USE_UPSTREAM_LIBPQXX)
    # If we use the system pqxx library, we have to check for libpq.
    # This check is done by the CMakeLists.txt of the libpqxx project otherwise
    find_package(PQXX REQUIRED)

    if (PQXX_VERSION VERSION_GREATER 7.0 AND PQXX_VERSION VERSION_LESS 8.0)
        set(HAVE_LIBPQXX7 TRUE)
        set_target_properties(sqlsmith PROPERTIES CXX_STANDARD 17)
    endif ()

    if (PQXX_VERSION VERSION_GREATER 8.0)
        set(HAVE_LIBPQXX8 TRUE)
        set_target_properties(sqlsmith PROPERTIES CXX_STANDARD 20)
    endif()

    target_link_libraries(sqlsmith PQXX::PQXX)
else (NOT USE_UPSTREAM_LIBPQXX)
    set(SKIP_BUILD_TEST TRUE)
    include(FetchContent)
    FetchContent_Declare(
            libpqxx
            GIT_REPOSITORY https://github.com/jtv/libpqxx.git
            GIT_TAG 7.6.0
    )
    FetchContent_MakeAvailable(libpqxx)
    FetchContent_GetProperties(libpqxx)
    unset(SKIP_BUILD_TEST)

    set(HAVE_LIBPQXX7 TRUE)

    target_include_directories(sqlsmith PRIVATE ${libpqxx_SOURCE_DIR}/include)
    target_link_libraries(sqlsmith pqxx)
endif (NOT USE_UPSTREAM_LIBPQXX)

if(NOT std_regex_ok)
    find_package(Boost REQUIRED COMPONENTS regex)
    set(REGEX_LIBRARY Boost::regex)
    set(HAVE_BOOST TRUE)
    set(HAVE_BOOST_REGEX TRUE)
endif(NOT std_regex_ok)

## optional dependencies
# sqlite
find_package(SQLite3)
if (SQLite3_FOUND)
    set(HAVE_LIBSQLITE3 TRUE)
    target_sources(sqlsmith PRIVATE src/sqlite.cc)
    target_link_libraries(sqlsmith SQLite::SQLite3)
endif ()

# monetdb
find_package(MonetDB)
if (MonetDB_FOUND)
    set(HAVE_MONETDB 1)
    target_sources(sqlsmith PRIVATE src/monetdb.cc)
    target_link_libraries(sqlsmith MonetDB::mapi)
endif ()


# Optional standalone Bison/Flex parser layer (must run before config.h is
# configured so HAVE_PGFUZZ_PARSER is reflected in config.h).
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/Parser.cmake)

## target configuration
string(TOLOWER ${PROJECT_NAME} PACKAGE)
set(PACKAGE_NAME ${PROJECT_NAME})
configure_file(config_h.cmake.in config.h)


# get our git tag
set(GIT_TAG UNRELEASED)
execute_process(
        COMMAND git describe --exclude=debian* --dirty --tags --always
        WORKING_DIRECTORY ${CMAKE_CURRENT_LIST_DIR}
        OUTPUT_VARIABLE GIT_TAG
        OUTPUT_STRIP_TRAILING_WHITESPACE
)

# our gitrev.h
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/gitrev.h "#define GITREV \"${GIT_TAG}\"")

# make sure our target finds gitrev.h and config.h
# (src/ include path is set above)

include(CTest)
if (BUILD_TESTING)
    get_target_property(SQLSMITH_STD sqlsmith CXX_STANDARD)

    function(sqlsmith_add_unit_test target_name)
        add_executable(${target_name} ${ARGN})
        set_target_properties(${target_name} PROPERTIES CXX_STANDARD ${SQLSMITH_STD})
        target_include_directories(${target_name} PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
            ${CMAKE_CURRENT_BINARY_DIR})
    endfunction()

    # Pure C++ tests: report classification/JSON/dedup, minimizer tokenizer and
    # pre_test plan/package parser; no pqxx or libpqxx linkage needed.
    sqlsmith_add_unit_test(test_live_pretest
        tests/test_live_pretest.cc
        src/package_meta.cc src/live_pretest.cc src/type_value.cc
        src/builtin_catalog.cc src/skip_filter.cc)
    add_test(NAME live_pretest_unit COMMAND test_live_pretest)

    sqlsmith_add_unit_test(test_report_logic
        tests/test_report_logic.cc src/run_report.cc src/sql_minimizer.cc)
    add_test(NAME report_minimizer_unit COMMAND test_report_logic)

    sqlsmith_add_unit_test(test_grammar_trace
        tests/test_grammar_trace.cc src/grammar_tree.cc src/random.cc)
    add_test(NAME grammar_trace_unit COMMAND test_grammar_trace)

    sqlsmith_add_unit_test(test_builtin_arg_policy
        tests/test_builtin_arg_policy.cc src/builtin_arg_policy.cc)
    add_test(NAME builtin_arg_policy_unit COMMAND test_builtin_arg_policy)

    sqlsmith_add_unit_test(test_generation_policy
        tests/test_generation_policy.cc
        src/query_budget.cc src/sql_shape.cc src/family_scheduler.cc
        src/result_verify.cc src/target_rotation.cc src/keyword_manifest.cc
        src/server_version.cc)
    add_test(NAME generation_policy_unit COMMAND test_generation_policy)

    sqlsmith_add_unit_test(test_parser_layer
        tests/test_parser_layer.cc
        src/parser/base_parser.cc
        src/parser/pg_parser.cc
        src/parser/ivory_oracle_parser.cc
        src/parser/opengauss_parser.cc)
    if (PGFUZZ_PARSER_ENABLED)
        target_link_libraries(test_parser_layer
            pgfuzz_pg_parser pgfuzz_ivory_oracle_parser)
    endif ()
    if (PGFUZZ_OPENGAUSS_PARSER_ENABLED)
        target_link_libraries(test_parser_layer
            pgfuzz_opengauss_parser)
    endif ()
    add_test(NAME parser_layer_unit COMMAND test_parser_layer)

    sqlsmith_add_unit_test(test_redis_unit
        tests/test_redis.cc
        src/redis_protocol.cc src/redis_catalog.cc src/redis_model.cc
        src/redis_generator.cc src/skip_filter.cc src/package_meta.cc
        src/live_pretest.cc src/type_value.cc src/builtin_catalog.cc)
    add_test(NAME redis_unit COMMAND test_redis_unit)

    sqlsmith_add_unit_test(report_evidence_fixture
        tests/report_evidence_fixture.cc src/run_report.cc)

    # CPU-only native AST fixture: real generator and report call chain, but
    # a small synthetic catalog (no database connection). Reuse exactly the
    # production source list/dependencies, without the production CLI main.
    get_target_property(SQLSMITH_FIXTURE_SOURCES sqlsmith SOURCES)
    list(REMOVE_ITEM SQLSMITH_FIXTURE_SOURCES src/sqlsmith.cc)
    sqlsmith_add_unit_test(native_rhs_fixture
        tests/native_rhs_fixture.cc ${SQLSMITH_FIXTURE_SOURCES})
    get_target_property(SQLSMITH_FIXTURE_INCLUDES sqlsmith INCLUDE_DIRECTORIES)
    get_target_property(SQLSMITH_FIXTURE_LIBS sqlsmith LINK_LIBRARIES)
    target_include_directories(native_rhs_fixture PRIVATE ${SQLSMITH_FIXTURE_INCLUDES})
    target_link_libraries(native_rhs_fixture PRIVATE ${SQLSMITH_FIXTURE_LIBS})

    find_package(Python3 QUIET COMPONENTS Interpreter)
    if (Python3_Interpreter_FOUND)
        add_test(NAME native_grammar_cli COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_grammar.py"
            "$<TARGET_FILE:sqlsmith>")
        add_test(NAME keyword_manifest_cli COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_keyword_manifest.py"
            "$<TARGET_FILE:sqlsmith>")
        add_test(NAME query_depth_cli COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_query_depth.py"
            "$<TARGET_FILE:sqlsmith>")
        add_test(NAME live_cli COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_live_cli.py"
            "$<TARGET_FILE:sqlsmith>")
        add_test(NAME oracle_diff_cli COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_oracle_diff.py")
        add_test(NAME redis_cli COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_redis_cli.py"
            "$<TARGET_FILE:sqlsmith>")
        add_test(NAME live_matrix_gate_cli COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_live_matrix.py")
        add_test(NAME baseline_evidence_cli COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_compare_baseline.py"
            "$<TARGET_FILE:report_evidence_fixture>")
        add_test(NAME coverage_report_unit COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_coverage_report.py")
        add_test(NAME grammar_rhs_manifest_unit COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_grammar_rhs_manifest.py"
            GrammarRhsManifestTest)
        add_test(NAME native_rhs_report_unit COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_rhs_report.py"
            "$<TARGET_FILE:native_rhs_fixture>" NativeRhsEvidenceTest)
        set(PGFUZZ_RHS_SOURCE_DIR "" CACHE PATH
            "Directory containing exact locked upstream Bison .y source files (optional)")
        if (PGFUZZ_RHS_SOURCE_DIR)
            add_test(NAME grammar_rhs_official_sources COMMAND "${CMAKE_COMMAND}" -E env
                "PGFUZZ_RHS_SOURCE_DIR=${PGFUZZ_RHS_SOURCE_DIR}"
                "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_grammar_rhs_manifest.py"
                OfficialSourceInventoryTest)
            add_test(NAME native_rhs_official_mapping COMMAND "${CMAKE_COMMAND}" -E env
                "PGFUZZ_RHS_SOURCE_DIR=${PGFUZZ_RHS_SOURCE_DIR}"
                "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_native_rhs_report.py"
                "$<TARGET_FILE:native_rhs_fixture>" OfficialMappedSourceTest)
        endif ()
    endif ()
endif ()
