cmake_minimum_required(VERSION 3.14)
project(SQLsmith LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_MODULE_PATH ${CMAKE_CURRENT_SOURCE_DIR}/cmake/modules)

include(FeatureTests)

Option(USE_UPSTREAM_LIBPQXX "Fetch and use libpqxx from Github.")



# define our executable early, so we can set the properties, based on our dependencies
add_executable(sqlsmith)
target_sources(sqlsmith PRIVATE
        relmodel.cc schema.cc random.cc prod.cc query_depth.cc expr.cc grammar.cc grammar_ext.cc
        grammar_tree.cc grammar_tree.hh
        query_depth.hh grammar_ext.hh grammar_manifest.hh keyword_manifest.hh keyword_manifest.cc oracle_grammar.cc oracle_official_grammar.cc
        query_budget.cc query_budget.hh sql_shape.cc sql_shape.hh
        family_scheduler.cc family_scheduler.hh result_verify.cc result_verify.hh
        target_rotation.cc target_rotation.hh
        package_meta.cc package_meta.hh builtin_catalog.cc builtin_catalog.hh
        type_value.cc type_value.hh
        skip_filter.cc skip_filter.hh
        live_pretest.cc live_pretest.hh
        run_report.cc run_report.hh live_verify.cc live_verify.hh
        sql_minimizer.cc sql_minimizer.hh
        log.cc dump.cc impedance.cc sqlsmith.cc postgres.cc
        dialect.cc dialect.hh meta_generator.cc meta_generator.hh
        ivory_oracle.cc ivory_oracle.hh
        oracle_official.cc oracle_official.hh)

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
    target_sources(sqlsmith PRIVATE sqlite.cc)
    target_link_libraries(sqlsmith SQLite::SQLite3)
endif ()

# monetdb
find_package(MonetDB)
if (MonetDB_FOUND)
    set(HAVE_MONETDB 1)
    target_sources(sqlsmith PRIVATE monetdb.cc)
    target_link_libraries(sqlsmith MonetDB::mapi)
endif ()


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
target_include_directories(sqlsmith PRIVATE ${CMAKE_CURRENT_BINARY_DIR})

include(CTest)
if (BUILD_TESTING)
    get_target_property(SQLSMITH_STD sqlsmith CXX_STANDARD)
    # Pure C++ tests: report classification/JSON/dedup, minimizer tokenizer and
    # pre_test plan/package parser; no pqxx or libpqxx linkage needed.
    add_executable(test_live_pretest test_live_pretest.cc package_meta.cc live_pretest.cc type_value.cc builtin_catalog.cc skip_filter.cc)
    set_target_properties(test_live_pretest PROPERTIES CXX_STANDARD ${SQLSMITH_STD})
    add_test(NAME live_pretest_unit COMMAND test_live_pretest)
    add_executable(test_report_logic test_report_logic.cc run_report.cc sql_minimizer.cc)
    set_target_properties(test_report_logic PROPERTIES CXX_STANDARD ${SQLSMITH_STD})
    add_test(NAME report_minimizer_unit COMMAND test_report_logic)
    add_executable(test_generation_policy test_generation_policy.cc
        query_budget.cc sql_shape.cc family_scheduler.cc result_verify.cc
        target_rotation.cc keyword_manifest.cc)
    set_target_properties(test_generation_policy PROPERTIES CXX_STANDARD ${SQLSMITH_STD})
    add_test(NAME generation_policy_unit COMMAND test_generation_policy)
    find_package(Python3 QUIET COMPONENTS Interpreter)
    if (Python3_Interpreter_FOUND)
        add_test(NAME native_grammar_cli COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/test_native_grammar.py" "$<TARGET_FILE:sqlsmith>")
        add_test(NAME keyword_manifest_cli COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/test_keyword_manifest.py" "$<TARGET_FILE:sqlsmith>")
        add_test(NAME query_depth_cli COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/test_query_depth.py" "$<TARGET_FILE:sqlsmith>")
        add_test(NAME live_cli COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/test_live_cli.py" "$<TARGET_FILE:sqlsmith>")
        add_test(NAME oracle_diff_cli COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/test_oracle_diff.py")
        add_test(NAME coverage_report_unit COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/test_coverage_report.py")
    endif ()
endif ()
