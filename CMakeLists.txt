cmake_minimum_required(VERSION 3.14)
project(SQLsmith LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_MODULE_PATH ${CMAKE_CURRENT_SOURCE_DIR}/cmake/modules)

include(FeatureTests)

Option(USE_UPSTREAM_LIBPQXX "Fetch and use libpqxx from Github.")



# define our executable early, so we can set the properties, based on our dependencies
add_executable(sqlsmith)
target_sources(sqlsmith PRIVATE
        relmodel.cc schema.cc random.cc prod.cc expr.cc grammar.cc grammar_ext.cc
        grammar_ext.hh grammar_manifest.hh oracle_grammar.cc
        log.cc dump.cc impedance.cc sqlsmith.cc postgres.cc
        offline_select.cc offline_select.hh offline_select_model.cc offline_select_model.hh offline_body.cc offline_body.hh offline_pipeline.cc offline_pipeline.hh
        dialect.cc dialect.hh ivory_oracle.cc ivory_oracle.hh)

target_link_libraries(sqlsmith PostgreSQL::PostgreSQL)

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
    # Tests compile the same binding code but do not link the query factory,
    # client adapters, or the SQLsmith main loop.
    add_executable(test_offline_select_model test_offline_select_model.cc
        offline_select_model.cc relmodel.cc random.cc prod.cc impedance.cc dialect.cc ivory_oracle.cc)
    get_target_property(SQLSMITH_STD sqlsmith CXX_STANDARD)
    set_target_properties(test_offline_select_model PROPERTIES CXX_STANDARD ${SQLSMITH_STD})
    target_link_libraries(test_offline_select_model PRIVATE PostgreSQL::PostgreSQL)
    if (USE_UPSTREAM_LIBPQXX)
        target_link_libraries(test_offline_select_model PRIVATE pqxx)
    else ()
        target_link_libraries(test_offline_select_model PRIVATE PQXX::PQXX)
    endif ()
    add_test(NAME offline_select_model COMMAND test_offline_select_model)
    add_executable(test_offline_pipeline test_offline_pipeline.cc offline_pipeline.cc)
    add_test(NAME offline_pipeline COMMAND test_offline_pipeline)
    find_package(Python3 QUIET COMPONENTS Interpreter)
    if (Python3_Interpreter_FOUND)
        # Fixed receipt/checker tests use synthetic data and mocked DB processes.
        if (Python3_VERSION VERSION_GREATER_EQUAL "3.10")
            add_test(NAME fixed_compatibility_receipts COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/compat_regression/test_run.py")
        endif ()
        add_test(NAME offline_select_cli COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/test_offline_select.py" "$<TARGET_FILE:sqlsmith>")
        add_test(NAME offline_dialects_cli COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/test_offline_dialects.py" "$<TARGET_FILE:sqlsmith>")
        add_test(NAME offline_pipeline_cli COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/test_offline_pipeline.py" "$<TARGET_FILE:sqlsmith>")
        add_test(NAME generated_nulls_cli COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/compat_regression/test_generated_nulls.py" "$<TARGET_FILE:sqlsmith>")
        add_test(NAME offline_breadth_cli COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/test_offline_breadth.py" "$<TARGET_FILE:sqlsmith>")
        add_test(NAME native_grammar_cli COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/test_native_grammar.py" "$<TARGET_FILE:sqlsmith>")
    endif ()
endif ()
