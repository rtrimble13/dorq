# Unit tests: in-process, through dorq_lib.
add_executable(
  dorq_tests
  unit/test_build_info.cpp
  unit/test_calendar.cpp
  unit/test_cli.cpp
  unit/test_csv_json.cpp
  unit/test_date_number.cpp
  unit/test_reader.cpp
  unit/test_stats.cpp
  unit/test_checks.cpp
  unit/test_config.cpp
  unit/test_coverage.cpp
  unit/test_price.cpp
  unit/test_volume_stale.cpp
  unit/test_context.cpp
  unit/test_calibrate.cpp
  unit/test_statements.cpp
  unit/test_statement_checks.cpp
  unit/test_identity_checks.cpp
  unit/test_value_checks.cpp
  unit/test_share_checks.cpp
  unit/test_timeline_checks.cpp
  unit/test_engine.cpp
  unit/test_load_failure.cpp
  unit/test_sequence_checks.cpp)
target_include_directories(dorq_tests PRIVATE "${PROJECT_SOURCE_DIR}/src")
# The docs that list settings are checked against the settings.
target_compile_definitions(dorq_tests PRIVATE "DORQ_DOC_DIR=\"${PROJECT_SOURCE_DIR}/doc\"")
target_link_libraries(dorq_tests PRIVATE dorq_lib doctest::doctest_with_main)
dorq_configure_target(dorq_tests)

include("${doctest_SOURCE_DIR}/scripts/cmake/doctest.cmake")
doctest_discover_tests(dorq_tests TEST_PREFIX "unit.")

# CLI tests: the real binary, as a script or job would run it. Every check run is
# --isolated, so a config file on the machine cannot change the result.
add_test(NAME cli.version-flag COMMAND dorq --version)
# The project's version, with -dev unless this is a build of its tag.
set_tests_properties(cli.version-flag PROPERTIES PASS_REGULAR_EXPRESSION
                                                 "^${PROJECT_VERSION}(-dev)?\n$")

set(DATA "${CMAKE_CURRENT_SOURCE_DIR}/data")

function(dorq_cli_exit_test name expected)
  list(JOIN ARGN "|" args)
  add_test(NAME cli.${name}
           COMMAND "${CMAKE_COMMAND}" "-DEXE=$<TARGET_FILE:dorq>" "-DEXPECTED=${expected}"
                   "-DARGS=${args}" -P "${CMAKE_CURRENT_SOURCE_DIR}/cli/expect_exit.cmake")
endfunction()

dorq_cli_exit_test(help 0 --help)
# The configuration shipped for fafnir (priors/fafnir.toml) must stay valid.
dorq_cli_exit_test(fafnir-config 0 config show --config
                   "${PROJECT_SOURCE_DIR}/priors/fafnir.toml")
# config show takes a check command line as it is (fafnir's, here), to print the
# config_hash that run reports. It reads no input or context file.
dorq_cli_exit_test(
  config-show-check-options 0 config show --config "${PROJECT_SOURCE_DIR}/priors/fafnir.toml" -
  --format fafnir --exit-zero --calendar-exchange NASDAQ --actions actions.csv --meta meta.csv
  --restore-actions before-actions.csv --as-of 2026-10-09 --since 2026-10-02)
# And fafnir's statements configuration (priors/fafnir-statements.toml).
dorq_cli_exit_test(fafnir-statements-config 0 config show --config
                   "${PROJECT_SOURCE_DIR}/priors/fafnir-statements.toml")
dorq_cli_exit_test(version-json 0 version --format json)
dorq_cli_exit_test(list-checks 0 list-checks)
dorq_cli_exit_test(explain 0 explain DQ101)
dorq_cli_exit_test(unknown-option 2 --no-such-option)
dorq_cli_exit_test(unknown-check 2 --isolated --select DQ999x ${DATA}/clean.csv)
dorq_cli_exit_test(clean 0 --isolated ${DATA}/clean.csv)
dorq_cli_exit_test(missing-file 3 --isolated ${DATA}/no-such-file.csv)
dorq_cli_exit_test(no-date-column 3 --isolated ${DATA}/no_date.csv)
dorq_cli_exit_test(exit-zero 0 --isolated --exit-zero ${DATA}/bad_bars.csv)
foreach(format text json jsonl csv fafnir)
  dorq_cli_exit_test(violations-${format} 1 --isolated --format ${format} ${DATA}/bad_bars.csv)
endforeach()

# dorq-eval on fafnir-format and jsonl results of two nights: distinct conditions
# (DQ601's record_key ratio keeps two cohorts apart), a cohort label matched by its
# members, applies_until against --input-time, and verified labels. Within an
# expected line, "/" stands for the table's "|".
function(dorq_eval_test name args expect)
  add_test(NAME cli.${name}
           COMMAND "${CMAKE_COMMAND}" "-DEVAL=$<TARGET_FILE:dorq-eval>" "-DARGS=${args}"
                   "-DEXPECT=${expect}" -P "${CMAKE_CURRENT_SOURCE_DIR}/eval_test.cmake")
endfunction()
set(EVAL_ARGS
    "--labels|${DATA}/eval/labels.jsonl|--results|${DATA}/eval/night-1.jsonl|--results|${DATA}/eval/night-2.jsonl"
)
dorq_eval_test(
  eval-nights "${EVAL_ARGS}"
  "night-1.jsonl / warn and above / 5 / 4 / 0.800 / 1 / 1 / 2 / 1 / 0.250 / 0.500|distinct conditions / warn and above / 6 / 5 / 0.833 / 2 / 1 / 2 / 1 / 0.400 / 0.600|distinct conditions / error / 4 / 4 / 1.000 / 2 / 1 / 1 / 0 / 0.500 / 0.750|verified labels (3) / warn and above / 6 / 4 / 0.667 / 1 / 1 / 2 / 2 / 0.250 / 0.500"
)
dorq_eval_test(
  eval-input-time "${EVAL_ARGS}|--input-time|2026-10-14"
  "distinct conditions / warn and above / 6 / 4 / 0.667 / 1 / 1 / 2 / 2 / 0.250 / 0.500")
# Statement labels match a finding by its statement, period type, version and item
# as well as its series and date: another item, the year rather than the quarter,
# another version or another statement is a false positive. JSON Lines and CSV
# results agree, and the same findings in both are one set of conditions.
set(STATEMENT_EVAL_ARGS "--labels|${DATA}/eval/statements-labels.jsonl|--complete")
set(STATEMENT_EVAL_EXPECT
    "all labels / warn and above / 7 / 7 / 1.000 / 2 / 0 / 5 / 0 / 0.286 / 0.286|DQ912 / 3 / 1 / 0 / 2 / 0 / 0.333 / 0.333 / 1 / 1 / 1.000 / 0.500|DQ932 / 1 / 1 / 0 / 0 / 0 / 1.000 / 1.000 / 1 / 1 / 1.000 / 1.000|hn_reclassification / 1 /"
)
foreach(format jsonl csv)
  dorq_eval_test(eval-statements-${format}
                 "${STATEMENT_EVAL_ARGS}|--results|${DATA}/eval/statements.${format}"
                 "${STATEMENT_EVAL_EXPECT}")
endforeach()
dorq_eval_test(
  eval-statements-distinct
  "${STATEMENT_EVAL_ARGS}|--results|${DATA}/eval/statements.jsonl|--results|${DATA}/eval/statements.csv|--gates|${DATA}/eval/statements-gates.txt"
  "distinct conditions / warn and above / 7 / 7 / 1.000 / 2 / 0 / 5 / 0 / 0.286 / 0.286|all gates passed")

# DE-01: an audit sample's labels (--sample), weighted. The weighted shares and their
# Wilson intervals on the effective size, a second engine's generic flags (codes as
# prefixes, severity info not counted), and the paired comparison: Newcombe's
# one-sided lower bound and the exact McNemar p. The figures are computed
# independently in tools/eval/README.md's formulas.
dorq_eval_test(
  eval-weighted-compare
  "--labels|${DATA}/eval/audit-labels.jsonl|--sample|audit|--results|${DATA}/eval/audit-dorq.jsonl|--compare|${DATA}/eval/audit-flags.jsonl|--compare-name|sql"
  "all labels / warn and above / 5 / 11 / 3.9 / 0.455 [0.126, 0.828] / 0.636 [0.223, 0.914]|all labels / error / 2 / 7 / 2.0 / 0.571 [0.119, 0.930]|sql / warn and above / 4 / 4 / 0.833 [0.343, 0.980] / 0.833 [0.343, 0.980]|dorq / 4 / 2 / 0.556 [0.158, 0.893]|sql / 4 / 3 / 0.556 [0.158, 0.893]|dorq found / 1 (1) / 4 (1)|dorq missed / 4 (2) / 0 (0)|lower bound (Newcombe, method 10): **-0.638**|p = 0.8750, on 3 discordant labels (1 dorq only, 2 sql only)|Expected calibration error: **0.378**"
)

# The bars output on a dorq-synth universe, held to fixed hashes: work on another
# series kind (M9's statements) must not change a bars run. ADR 0001 promises
# byte-identical output per binary, and C libraries differ in a number's last
# digits, so the hash is of numbers rounded to 10 significant digits. The test runs
# on Linux, where fafnir does.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_test(
    NAME synth.bars-golden
    COMMAND
      "${CMAKE_COMMAND}" "-DSYNTH=$<TARGET_FILE:dorq-synth>" "-DDORQ=$<TARGET_FILE:dorq>"
      "-DCONFIG=${PROJECT_SOURCE_DIR}/tools/synth/dorq.toml"
      "-DOUT=${CMAKE_CURRENT_BINARY_DIR}/bars-golden" "-DEXPECTED=${DATA}/bars-golden.sha256" -P
      "${CMAKE_CURRENT_SOURCE_DIR}/bars_golden.cmake")
endif()

# The synthetic-data gate (DR-0308): precision and recall per check on dorq-synth
# universes, against tools/synth/gates.txt.
foreach(seed 1 2)
  add_test(
    NAME synth.gate-seed-${seed}
    COMMAND
      "${CMAKE_COMMAND}" "-DSYNTH=$<TARGET_FILE:dorq-synth>" "-DDORQ=$<TARGET_FILE:dorq>"
      "-DEVAL=$<TARGET_FILE:dorq-eval>"
      "-DGATES=${PROJECT_SOURCE_DIR}/tools/synth/gates.txt"
      "-DCONFIG=${PROJECT_SOURCE_DIR}/tools/synth/dorq.toml"
      "-DOUT=${CMAKE_CURRENT_BINARY_DIR}/synth-${seed}" "-DSEED=${seed}" -P
      "${CMAKE_CURRENT_SOURCE_DIR}/synth_gate.cmake")
endforeach()

# The newest-bar gate (DE-13): events on a universe's last bars, judged as of that
# night and once the bars after them are in.
foreach(seed 1 2)
  add_test(
    NAME synth.newest-seed-${seed}
    COMMAND
      "${CMAKE_COMMAND}" "-DSYNTH=$<TARGET_FILE:dorq-synth>" "-DDORQ=$<TARGET_FILE:dorq>"
      "-DGATES_DIR=${PROJECT_SOURCE_DIR}/tools/synth"
      "-DCONFIG=${PROJECT_SOURCE_DIR}/tools/synth/dorq.toml"
      "-DOUT=${CMAKE_CURRENT_BINARY_DIR}/synth-newest-${seed}" "-DSEED=${seed}" -P
      "${CMAKE_CURRENT_SOURCE_DIR}/synth_newest_gate.cmake")
endforeach()

# The provenance gate (DE-22): bars with a source and a load date, and without.
foreach(seed 1 2)
  add_test(
    NAME synth.provenance-seed-${seed}
    COMMAND
      "${CMAKE_COMMAND}" "-DSYNTH=$<TARGET_FILE:dorq-synth>" "-DDORQ=$<TARGET_FILE:dorq>"
      "-DGATES=${PROJECT_SOURCE_DIR}/tools/synth/gates-provenance.txt"
      "-DCONFIG=${PROJECT_SOURCE_DIR}/tools/synth/dorq.toml"
      "-DOUT=${CMAKE_CURRENT_BINARY_DIR}/synth-provenance-${seed}" "-DSEED=${seed}" -P
      "${CMAKE_CURRENT_SOURCE_DIR}/synth_provenance_gate.cmake")
endforeach()

# The feeds gate (DE-21): partial-feed outages across thin funds and a family's
# split on the newest bar, with thin market days as hard negatives.
foreach(seed 1 2)
  add_test(
    NAME synth.feeds-seed-${seed}
    COMMAND
      "${CMAKE_COMMAND}" "-DSYNTH=$<TARGET_FILE:dorq-synth>" "-DDORQ=$<TARGET_FILE:dorq>"
      "-DGATES=${PROJECT_SOURCE_DIR}/tools/synth/gates-feeds.txt"
      "-DCONFIG=${PROJECT_SOURCE_DIR}/tools/synth/feeds.toml"
      "-DOUT=${CMAKE_CURRENT_BINARY_DIR}/synth-feeds-${seed}" "-DSEED=${seed}" -P
      "${CMAKE_CURRENT_SOURCE_DIR}/synth_feeds_gate.cmake")
endforeach()

# The classes gate (DE-32): classes of series that move unlike each other, fitted by
# class against one fit for all.
foreach(seed 1 2)
  add_test(
    NAME synth.classes-seed-${seed}
    COMMAND
      "${CMAKE_COMMAND}" "-DSYNTH=$<TARGET_FILE:dorq-synth>" "-DDORQ=$<TARGET_FILE:dorq>"
      "-DCONFIG=${PROJECT_SOURCE_DIR}/tools/synth/classes.toml"
      "-DOUT=${CMAKE_CURRENT_BINARY_DIR}/synth-classes-${seed}" "-DSEED=${seed}" -P
      "${CMAKE_CURRENT_SOURCE_DIR}/synth_classes_gate.cmake")
endforeach()

# The statements gate (DR-0903): dorq-synth's statements universe on the same two
# seeds. The same seed gives the same files; every identity holds on the rows with
# no fault; dorq reads every row; and the scores meet tools/synth/gates.txt.
foreach(seed 1 2)
  add_test(
    NAME synth.statements-seed-${seed}
    COMMAND
      "${CMAKE_COMMAND}" "-DSYNTH=$<TARGET_FILE:dorq-synth>" "-DDORQ=$<TARGET_FILE:dorq>"
      "-DEVAL=$<TARGET_FILE:dorq-eval>"
      "-DGATES=${PROJECT_SOURCE_DIR}/tools/synth/gates.txt"
      "-DCONFIG=${PROJECT_SOURCE_DIR}/tools/synth/statements.toml"
      "-DFAFNIR_CONFIG=${PROJECT_SOURCE_DIR}/priors/fafnir-statements.toml"
      "-DOUT=${CMAKE_CURRENT_BINARY_DIR}/statements-${seed}" "-DSEED=${seed}" -P
      "${CMAKE_CURRENT_SOURCE_DIR}/synth_statements_gate.cmake")
  set_tests_properties(synth.statements-seed-${seed} PROPERTIES FIXTURES_SETUP
                                                                 statements-seed-${seed})
endforeach()

# DR-0911: the statement models fitted on seed 1 and applied to seed 2.
add_test(
  NAME synth.statements-calibrate
  COMMAND
    "${CMAKE_COMMAND}" "-DSYNTH=$<TARGET_FILE:dorq-synth>" "-DDORQ=$<TARGET_FILE:dorq>"
    "-DEVAL=$<TARGET_FILE:dorq-eval>" "-DGATES=${PROJECT_SOURCE_DIR}/tools/synth/gates.txt"
    "-DCONFIG=${PROJECT_SOURCE_DIR}/tools/synth/statements.toml"
    "-DTRAIN=${CMAKE_CURRENT_BINARY_DIR}/statements-1"
    "-DTEST=${CMAKE_CURRENT_BINARY_DIR}/statements-2"
    "-DOUT=${CMAKE_CURRENT_BINARY_DIR}/statements-calibrate" -P
    "${CMAKE_CURRENT_SOURCE_DIR}/synth_statements_calibrate.cmake")
set_tests_properties(synth.statements-calibrate PROPERTIES FIXTURES_REQUIRED
                                                           "statements-seed-1;statements-seed-2")
