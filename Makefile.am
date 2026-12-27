-include Makefile.local

BUILT_SOURCES = gitrev.h

bin_PROGRAMS = sqlsmith

DUT = postgres.cc

if DUT_MONETDB
DUT += monetdb.cc
endif

if DUT_SQLITE
DUT += sqlite.cc
endif


sqlsmith_SOURCES = relmodel.cc schema.cc $(DUT)	 			\
    dialect.cc dialect.hh meta_generator.cc meta_generator.hh \
    ivory_oracle.cc ivory_oracle.hh \
    oracle_official.cc oracle_official.hh \
    random.cc prod.cc query_depth.cc query_depth.hh expr.cc grammar.cc grammar_ext.cc grammar_ext.hh grammar_manifest.hh \
    query_budget.cc query_budget.hh sql_shape.cc sql_shape.hh family_scheduler.cc family_scheduler.hh \
    result_verify.cc result_verify.hh target_rotation.cc target_rotation.hh \
    grammar_tree.cc grammar_tree.hh \
    keyword_manifest.cc keyword_manifest.hh package_meta.cc package_meta.hh live_pretest.cc live_pretest.hh \
    run_report.cc run_report.hh live_verify.cc live_verify.hh sql_minimizer.cc sql_minimizer.hh \
    oracle_grammar.cc oracle_official_grammar.cc log.cc dump.cc impedance.cc sqlsmith.cc

sqlsmith_LDADD = $(LIBPQXX_LIBS) $(MONETDB_MAPI_LIBS) $(BOOST_REGEX_LIB) $(POSTGRESQL_LIBS) -pthread

AM_LDFLAGS = $(BOOST_LDFLAGS) $(POSTGRESQL_LDFLAGS)
AM_CPPFLAGS = $(BOOST_CPPFLAGS) $(LIBPQXX_CFLAGS) $(POSTGRESQL_CPPFLAGS) $(MONETDB_MAPI_CFLAGS) -Wall -Wextra -pthread


EXTRA_DIST = gitrev.h dump.hh expr.hh grammar.hh log.hh prod.hh		\
    dialect.hh dialect.cc meta_generator.hh meta_generator.cc \
    ivory_oracle.hh ivory_oracle.cc \
    oracle_official.hh oracle_official.cc \
    random.hh relmodel.hh schema.hh impedance.hh known.txt known_re.txt log.sql	\
    README.org TODO.org ast.png logo.png dump.xsl util.hh sqlite.hh	\
    dut.hh postgres.hh monetdb.hh log-v1.0-to-v1.2.sql boring_sqlstates.txt \
    test_native_grammar.py test_keyword_manifest.py test_query_depth.py \
    test_live_pretest.cc test_live_cli.py test_report_logic.cc \
    test_generation_policy.cc \
    keyword_manifest.hh keyword_manifest.cc package_meta.hh package_meta.cc \
    live_pretest.hh live_pretest.cc run_report.hh run_report.cc \
    live_verify.hh live_verify.cc sql_minimizer.hh sql_minimizer.cc \
    grammar_ext.hh grammar_ext.cc grammar_tree.hh grammar_tree.cc grammar_manifest.hh oracle_grammar.cc oracle_official_grammar.cc \
    query_budget.hh query_budget.cc sql_shape.hh sql_shape.cc family_scheduler.hh family_scheduler.cc \
    result_verify.hh result_verify.cc target_rotation.hh target_rotation.cc \
    ci/run_live_matrix.sh ci/compare_baseline.py README.md README.zh-CN.md

gitrev.h: $(HEADERS) $(SOURCES)
	-if git describe --exclude='debian*' --dirty --tags --always > /dev/null ; then \
	echo "#define GITREV \"$$(git describe --exclude='debian*' --dirty --tags --always)\"" > $@ ;\
	else \
	echo "#define GITREV \"unreleased\"" > $@ ;\
	fi

filterdump:
	psql -Xc 'copy (select error from known) to stdout' |sort -u > known.txt
	psql -Xc 'copy (select re from known_re) to stdout' |sort -u > known_re.txt
	psql -Xc 'copy (select sqlstate from boring_sqlstates) to stdout' |sort -u > boring_sqlstates.txt

.PHONY: filterdump
