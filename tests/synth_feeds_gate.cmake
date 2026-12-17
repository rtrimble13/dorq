# The feeds gate (DE-21): dorq-synth's feeds universe, generated twice and held
# byte for byte, checked with its meta (an exchange per series, fund families as
# peer groups) and scored against tools/synth/gates-feeds.txt. An outage's members
# are reported at info, as its DQ303's: at least MEMBER_RECALL percent of them
# must be named in a DQ303's `members`, and at least MEMBER_PRECISION percent of
# the series named must be ones it hit (a fund that also had no bar that day by
# chance is one that cannot be told from them).
#
#   cmake -DSYNTH=... -DDORQ=... -DGATES=... -DCONFIG=... -DOUT=... -DSEED=N
#         [-DMEMBER_RECALL=90] [-DMEMBER_PRECISION=85] -P synth_feeds_gate.cmake
cmake_policy(SET CMP0057 NEW)  # if(IN_LIST) in a script
if(NOT DEFINED MEMBER_RECALL)
  set(MEMBER_RECALL 90)
endif()
if(NOT DEFINED MEMBER_PRECISION)
  set(MEMBER_PRECISION 85)
endif()
file(REMOVE_RECURSE "${OUT}" "${OUT}-again")
foreach(dir "${OUT}" "${OUT}-again")
  execute_process(COMMAND "${SYNTH}" feeds --seed "${SEED}" --out "${dir}"
                  RESULT_VARIABLE status)
  if(NOT status EQUAL 0)
    message(FATAL_ERROR "dorq-synth feeds failed (${status})")
  endif()
endforeach()
foreach(name bars.csv meta.csv labels.csv)
  execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${OUT}/${name}"
                          "${OUT}-again/${name}" RESULT_VARIABLE status)
  if(NOT status EQUAL 0)
    message(FATAL_ERROR "seed ${SEED} gave a different ${name} the second time")
  endif()
endforeach()
foreach(format csv jsonl)
  execute_process(
    COMMAND "${DORQ}" "${OUT}/bars.csv" --meta "${OUT}/meta.csv" --config "${CONFIG}"
            --exit-zero --format ${format} --show-info --threads 4
    OUTPUT_FILE "${OUT}/results.${format}"
    RESULT_VARIABLE status)
  if(NOT status EQUAL 0)
    message(FATAL_ERROR "dorq --format ${format} failed on bars.csv (${status})")
  endif()
endforeach()

# The outages' members, as the DQ303s name them.
file(STRINGS "${OUT}/results.jsonl" loads REGEX "\"code\":\"DQ303\"")
set(named "")
foreach(line IN LISTS loads)
  if(line MATCHES "\"members\":\"([^\"]*)\"")
    string(REPLACE "," ";" ids "${CMAKE_MATCH_1}")
    list(APPEND named ${ids})
  endif()
endforeach()
file(STRINGS "${OUT}/labels.csv" hits REGEX ",feed_gap(_dense)?,")
set(members "")
foreach(line IN LISTS hits)
  string(REGEX REPLACE ",.*" "" id "${line}")
  list(APPEND members "${id}")
endforeach()
set(found 0)
foreach(id IN LISTS members)
  if(id IN_LIST named)
    math(EXPR found "${found} + 1")
  endif()
endforeach()
list(LENGTH members total)
list(LENGTH named count)
message(STATUS "outage members named by a DQ303: ${found} of ${total}, in ${count} named")
if(total EQUAL 0 OR found LESS 1)
  message(FATAL_ERROR "no DQ303 names an outage member")
endif()
math(EXPR recall "${found} * 100 / ${total}")
math(EXPR precision "${found} * 100 / ${count}")
if(recall LESS MEMBER_RECALL)
  message(FATAL_ERROR "DQ303 names ${found} of ${total} outage members (${recall}%)")
endif()
if(precision LESS MEMBER_PRECISION)
  message(FATAL_ERROR "${found} of the ${count} series DQ303 names were hit (${precision}%)")
endif()
execute_process(
  COMMAND "${SYNTH}" score --labels "${OUT}/labels.csv" --results "${OUT}/results.csv"
          --gates "${GATES}" --verbose
  RESULT_VARIABLE status)
if(NOT status EQUAL 0)
  message(FATAL_ERROR "the feeds gates failed")
endif()
