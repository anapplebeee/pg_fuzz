-include Makefile.local

BUILT_SOURCES = gitrev.h

bin_PROGRAMS = sqlsmith

DUT = src/postgres.cc

if DUT_MONETDB
DUT += src/monetdb.cc
endif

if DUT_SQLITE
DUT += src/sqlite.cc
endif

sqlsmith_SOURCES = \
    $(DUT) \
    src/relmodel.cc src/relmodel.hh \
    src/schema.cc src/schema.hh \
    src/random.cc src/random.hh \
    src/prod.cc src/prod.hh \
    src/query_depth.cc src/query_depth.hh \
    src/expr.cc src/expr.hh \
    src/grammar.cc src/grammar.hh \
    src/grammar_ext.cc src/grammar_ext.hh \
    src/grammar_tree.cc src/grammar_tree.hh \
    src/grammar_manifest.hh \
    src/keyword_manifest.cc src/keyword_manifest.hh \
    src/oracle_grammar.cc src/oracle_official_grammar.cc \
    src/query_budget.cc src/query_budget.hh \
    src/sql_shape.cc src/sql_shape.hh \
    src/family_scheduler.cc src/family_scheduler.hh \
    src/result_verify.cc src/result_verify.hh \
    src/target_rotation.cc src/target_rotation.hh \
    src/package_meta.cc src/package_meta.hh \
    src/builtin_catalog.cc src/builtin_catalog.hh \
    src/type_value.cc src/type_value.hh \
    src/skip_filter.cc src/skip_filter.hh \
    src/live_pretest.cc src/live_pretest.hh \
    src/live_verify.cc src/live_verify.hh \
    src/run_report.cc src/run_report.hh \
    src/sql_minimizer.cc src/sql_minimizer.hh \
    src/dialect.cc src/dialect.hh \
    src/meta_generator.cc src/meta_generator.hh \
    src/ivory_oracle.cc src/ivory_oracle.hh \
    src/oracle_official.cc src/oracle_official.hh \
    src/log.cc src/log.hh src/dump.cc src/dump.hh \
    src/impedance.cc src/impedance.hh src/sqlsmith.cc

sqlsmith_LDADD = $(LIBPQXX_LIBS) $(MONETDB_MAPI_LIBS) $(BOOST_REGEX_LIB) $(POSTGRESQL_LIBS) -pthread

AM_LDFLAGS = $(BOOST_LDFLAGS) $(POSTGRESQL_LDFLAGS)
AM_CPPFLAGS = -Isrc $(BOOST_CPPFLAGS) $(LIBPQXX_CFLAGS) $(POSTGRESQL_CPPFLAGS) $(MONETDB_MAPI_CFLAGS) -Wall -Wextra -pthread


EXTRA_DIST = \
    gitrev.h \
    src/dump.hh src/expr.hh src/grammar.hh src/log.hh src/prod.hh \
    src/dialect.hh src/dialect.cc \
    src/meta_generator.hh src/meta_generator.cc \
    src/ivory_oracle.hh src/ivory_oracle.cc \
    src/oracle_official.hh src/oracle_official.cc \
    src/random.hh src/relmodel.hh src/schema.hh src/impedance.hh \
    src/util.hh src/sqlite.hh src/dut.hh src/postgres.hh \
    src/monetdb.hh src/log.hh src/log.cc src/dump.cc src/impedance.cc \
    src/query_depth.hh src/query_depth.cc \
    src/query_budget.hh src/query_budget.cc \
    src/sql_shape.hh src/sql_shape.cc \
    src/family_scheduler.hh src/family_scheduler.cc \
    src/result_verify.hh src/result_verify.cc \
    src/target_rotation.hh src/target_rotation.cc \
    src/keyword_manifest.hh src/keyword_manifest.cc \
    src/package_meta.hh src/package_meta.cc \
    src/builtin_catalog.hh src/builtin_catalog.cc \
    src/type_value.hh src/type_value.cc \
    src/skip_filter.hh src/skip_filter.cc \
    src/live_pretest.hh src/live_pretest.cc \
    src/live_verify.hh src/live_verify.cc \
    src/run_report.hh src/run_report.cc \
    src/sql_minimizer.hh src/sql_minimizer.cc \
    src/grammar_ext.hh src/grammar_ext.cc \
    src/grammar_tree.hh src/grammar_tree.cc \
    src/grammar_manifest.hh \
    src/oracle_grammar.cc src/oracle_official_grammar.cc \
    src/sqlsmith.cc src/schema.cc src/relmodel.cc src/random.cc \
    src/prod.cc src/expr.cc src/grammar.cc \
    tests/test_native_grammar.py tests/test_keyword_manifest.py \
    tests/test_query_depth.py tests/test_live_cli.py \
    tests/test_live_pretest.cc tests/test_report_logic.cc \
    tests/test_generation_policy.cc tests/test_grammar_trace.cc tests/test_oracle_diff.py \
    tests/test_coverage_report.py tests/test_compare_baseline.py tests/test_live_matrix.py \
    tests/report_evidence_fixture.cc \
    tests/test_grammar_rhs_manifest.py tests/native_rhs_fixture.cc tests/test_native_rhs_report.py \
    tools/coverage_report.py tools/oracle_diff.py tools/grammar_rhs_manifest.py tools/grammar_rhs_report.py \
    data/grammar_rhs_lock.json data/grammar_rhs_mappings.json docs/grammar-rhs-inventory.md \
    data/known.txt data/known_re.txt data/boring_sqlstates.txt \
    data/log.sql data/log-v1.0-to-v1.2.sql data/dump.xsl \
    docs/assets/ast.png docs/assets/logo.png \
    docs/skip-known-coredump.list docs/skip-filter-design.md \
    README.org TODO.org README.md README.zh-CN.md \
    ci/run_live_matrix.sh ci/compare_baseline.py ci/check_matrix_receipt.py

gitrev.h: $(HEADERS) $(SOURCES)
	-if git describe --exclude='debian*' --dirty --tags --always > /dev/null ; then \
	echo "#define GITREV \"$$(git describe --exclude='debian*' --dirty --tags --always)\"" > $@ ;\
	else \
	echo "#define GITREV \"unreleased\"" > $@ ;\
	fi

filterdump:
	psql -Xc 'copy (select error from known) to stdout' |sort -u > data/known.txt
	psql -Xc 'copy (select re from known_re) to stdout' |sort -u > data/known_re.txt
	psql -Xc 'copy (select sqlstate from boring_sqlstates) to stdout' |sort -u > data/boring_sqlstates.txt

.PHONY: filterdump