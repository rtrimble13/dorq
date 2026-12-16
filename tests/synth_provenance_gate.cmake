# The provenance gate (DE-22): dorq-synth's provenance universe, generated twice
# and held byte for byte; checked with its source and loaded_on columns (bars.csv)
# and scored against tools/synth/gates-provenance.txt; and checked without them
# (plain.csv), where no report may name a source or a load.
#
#   cmake -DSYNTH=... -DDORQ=... -DGATES=... -DCONFIG=... -DOUT=... -DSEED=N
#         -P synth_provenance_gate.cmake
file(REMOVE_RECURSE "${OUT}" "${OUT}-again")
foreach(dir "${OUT}" "${OUT}-again")
  execute_process(COMMAND "${SYNTH}" provenance --seed "${SEED}" --out "${dir}"
                  RESULT_VARIABLE status)
  if(NOT status EQUAL 0)
    message(FATAL_ERROR "dorq-synth provenance failed (${status})")
  endif()
endforeach()
foreach(name bars.csv plain.csv labels.csv)
  execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${OUT}/${name}"
                          "${OUT}-again/${name}" RESULT_VARIABLE status)
  if(NOT status EQUAL 0)
    message(FATAL_ERROR "seed ${SEED} gave a different ${name} the second time")
  endif()
endforeach()
foreach(view bars plain)
  execute_process(
    COMMAND "${DORQ}" "${OUT}/${view}.csv" --config "${CONFIG}" --exit-zero --format csv
            --show-info --threads 4
    OUTPUT_FILE "${OUT}/${view}-results.csv"
    RESULT_VARIABLE status)
  if(NOT status EQUAL 0)
    message(FATAL_ERROR "dorq failed on ${view}.csv (${status})")
  endif()
endforeach()
file(STRINGS "${OUT}/plain-results.csv" named REGEX "DQ306|change source")
list(LENGTH named count)
if(NOT count EQUAL 0)
  message(FATAL_ERROR "without the columns, ${count} reports name a source or a load")
endif()
execute_process(
  COMMAND "${SYNTH}" score --labels "${OUT}/labels.csv" --results "${OUT}/bars-results.csv"
          --gates "${GATES}" --verbose
  RESULT_VARIABLE status)
if(NOT status EQUAL 0)
  message(FATAL_ERROR "the provenance gates failed")
endif()
