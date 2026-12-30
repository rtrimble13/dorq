# The classes gate (DE-32): dorq-synth's universe of unlike classes. It is generated
# twice and held byte for byte. `dorq calibrate` fits it once with one set of settings
# (--no-classes) and once by class and profile, with 40% of the series held out: by class
# must be the better fit of the held-out labels, and of their volatilities, and the same
# file whatever --threads. Both fits then check three universes they have not seen; the
# class fit's precision at 95% recall may not be the worse over the three by more than
# TOLERANCE.
#
#   cmake -DSYNTH=... -DDORQ=... -DCONFIG=... -DOUT=... -DSEED=N -P synth_classes_gate.cmake
set(TOLERANCE 10)  # thousandths, on one fit: tools/synth/README.md has the mean over many
file(REMOVE_RECURSE "${OUT}" "${OUT}-again")
function(run)
  execute_process(COMMAND ${ARGN} RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE err)
  if(NOT status EQUAL 0)
    message(FATAL_ERROR "${ARGN} failed (${status})\n${err}")
  endif()
  set(output "${out}" PARENT_SCOPE)
endfunction()
function(same a b what)
  execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${a}" "${b}"
                  RESULT_VARIABLE status)
  if(NOT status EQUAL 0)
    message(FATAL_ERROR "seed ${SEED}: ${what}")
  endif()
endfunction()
# "0.875" or "1" in thousandths.
function(thousandths value out)
  if(value MATCHES "^([0-9]+)(\\.([0-9]*))?$")
    string(SUBSTRING "${CMAKE_MATCH_3}000" 0 3 digits)
    math(EXPR n "${CMAKE_MATCH_1} * 1000 + 1${digits} - 1000")
    set(${out} "${n}" PARENT_SCOPE)
  else()
    message(FATAL_ERROR "not a number: ${value}")
  endif()
endfunction()

foreach(dir "${OUT}" "${OUT}-again")
  run("${SYNTH}" classes --seed "${SEED}" --out "${dir}")
endforeach()
foreach(name bars.csv meta.csv labels.csv labels.jsonl)
  same("${OUT}/${name}" "${OUT}-again/${name}" "a different ${name} the second time")
endforeach()

set(fit "${DORQ}" calibrate "${OUT}/bars.csv" --meta "${OUT}/meta.csv" --labels
        "${OUT}/labels.jsonl" --config "${CONFIG}" --clean-unlabelled --holdout 0.4)
run(${fit} --threads 4 --no-classes --out "${OUT}/global.toml")
run(${fit} --threads 4 --out "${OUT}/class.toml")
set(summary "${output}")
run(${fit} --threads 1 --out "${OUT}/one.toml")
same("${OUT}/class.toml" "${OUT}/one.toml" "one thread fits another file than four")

file(READ "${OUT}/class.toml" text)
foreach(part "[price.classes.\"etf/3x/20+/liquid\"]" "[price.model]\nclass_volatility = ")
  string(FIND "${text}" "${part}" at)
  if(at EQUAL -1)
    message(FATAL_ERROR "the class fit wrote no ${part}")
  endif()
endforeach()
if(NOT summary MATCHES "held out: -([0-9.]+) with the global fit, -([0-9.]+) by class, -([0-9.]+)")
  message(FATAL_ERROR "no held-out comparison:\n${summary}")
endif()
message(STATUS "held-out loss: ${CMAKE_MATCH_1} global, ${CMAKE_MATCH_2} by class, "
               "${CMAKE_MATCH_3} with the profiles' priors")
if(NOT CMAKE_MATCH_2 LESS CMAKE_MATCH_1 OR CMAKE_MATCH_3 GREATER CMAKE_MATCH_2)
  message(FATAL_ERROR "the class fit is no better on the held-out labels")
endif()
if(NOT summary MATCHES "in logs ([0-9.]+) as configured, ([0-9.]+) with the table fitted, ([0-9.]+) by")
  message(FATAL_ERROR "no volatility comparison:\n${summary}")
endif()
message(STATUS "held-out volatility error: ${CMAKE_MATCH_1}, ${CMAKE_MATCH_2}, ${CMAKE_MATCH_3}")
if(NOT CMAKE_MATCH_3 LESS CMAKE_MATCH_2 OR NOT CMAKE_MATCH_2 LESS CMAKE_MATCH_1)
  message(FATAL_ERROR "the fitted volatilities are no nearer the held-out series' own")
endif()

foreach(kind global class)
  set(${kind}_total 0)
  foreach(ahead 20 40 60)
    math(EXPR other "${SEED} + ${ahead}")
    set(dir "${OUT}/${other}")
    if(kind STREQUAL "global")
      run("${SYNTH}" classes --seed "${other}" --out "${dir}")
    endif()
    file(WRITE "${OUT}/${kind}-run.toml" "include = [\"${CONFIG}\", \"${kind}.toml\"]\n")
    run("${DORQ}" "${dir}/bars.csv" --meta "${dir}/meta.csv" --config "${OUT}/${kind}-run.toml"
        --select DQ2 --show-info --exit-zero --format csv --threads 4)
    file(WRITE "${dir}/${kind}.csv" "${output}")
    run("${SYNTH}" precision --labels "${dir}/labels.csv" --results "${dir}/${kind}.csv"
        --recall 0.95)
    string(STRIP "${output}" output)
    message(STATUS "seed ${other}: precision ${output} at recall 0.95, ${kind}")
    thousandths("${output}" n)
    math(EXPR ${kind}_total "${${kind}_total} + ${n}")
  endforeach()
endforeach()
math(EXPR least "${global_total} - 3 * ${TOLERANCE}")
if(class_total LESS least)
  message(FATAL_ERROR "the class fit's precision at 95% recall is the worse")
endif()
