#!/bin/bash
#
# ci-hatari.sh - build and run the regression tests under Hatari, several at
#                a time
#
# Usage: tools/ci-hatari.sh --group GROUP   run GROUP, building what is not
#                                           in products/ yet
#        tools/ci-hatari.sh --prepare CONFIG
#                                           in a tree that has just built CONFIG,
#                                           put its system and test disk into
#                                           products/CONFIG/ if a combination of
#                                           the event uses it
#        tools/ci-hatari.sh --list GROUP    print the combinations of GROUP
#        tools/ci-hatari.sh --check         check the groups (see below)
#        tools/ci-hatari.sh [CONFIG:MODE...]
#                                           run these, or with none every
#                                           combination of the event, on what
#                                           is in products/ already
#
# EVENT (or else GITHUB_EVENT_NAME) =pull_request selects the combinations of a
# pull request, anything else all of them; a push runs none, so --prepare does
# nothing for one.  A run is tools/run-hatari-tests.py on products/CONFIG/system.img
# and test-hd.img, in one screen mode, one Hatari each, as many at a time as
# the machine has CPUs (Hatari's clock is the emulated one: the load does not
# change the results, only how long they take).  Output goes to logs/ and, on
# GitHub Actions, to the job's summary, with an annotation for each that failed.
# Hatari and python3 have to be installed (CI: the pinned Hatari of
# tools/hatari-pin.sh), and the m68k toolchain for a --group that has to build.
#
# CI runs the event's full set on one runner using the systems and test disks
# from "build m68k-atari" (tools/ci-build.sh runs --prepare, #987). The manual
# CPU groups can build missing inputs locally. --check compares those groups
# with the event's full set and checks that the workflow selects the full set.
#

set -e -o pipefail

EVENT=${EVENT:-${GITHUB_EVENT_NAME:-}}

PR_GROUPS="030 040"
ALL_GROUPS="$PR_GROUPS"
ALL_COMBOS="falcon-aspace:f030a falcon-aspace:tta falcon-aspace040:f040a falcon-aspace040:tt040a"
PR_COMBOS="$ALL_COMBOS"

group_combos() {
  case $2 in
    030) echo "falcon-aspace:f030a falcon-aspace:tta" ;;
    040) echo "falcon-aspace040:f040a falcon-aspace040:tt040a" ;;
    *) return 1 ;;
  esac
}

# event_combos: every combination of the event
event_combos() {
  case $EVENT in
    pull_request) echo "$PR_COMBOS" ;;
    push)         ;;
    *)            echo "$ALL_COMBOS" ;;
  esac
}

# prepare CONFIG, in a tree that has built CONFIG: products/CONFIG/system.img
# and test-hd.img
prepare() {
  config=$1
  mkdir -p "products/$config"
  cp ptos512k.img "products/$config/system.img"
  cp emutos.map "products/$config/emutos.map"
  make test-hd-shell
  cp test-hd-shell.img "products/$config/test-hd.img"
}

# build CONFIG: build it here, then prepare it
build() {
  make distclean >/dev/null 2>&1
  make "${1}_defconfig"
  make
  prepare "$1"
}

# the sorted, one-per-line form of a list of combinations
sorted() { printf '%s\n' $* | sort; }

check() {
  status=0
  for event in pull_request schedule; do
    if [ $event = pull_request ]; then
      groups=$PR_GROUPS want=$PR_COMBOS
    else
      groups=$ALL_GROUPS want=$ALL_COMBOS
    fi
    got=
    for group in $groups; do
      got="$got $(group_combos $event "$group")" || { echo "error: no group $group for $event" >&2; status=1; }
    done
    if [ "$(sorted $got)" != "$(sorted $want)" ]; then
      echo "error: the groups of $event do not run exactly its combinations:" >&2
      diff <(sorted $want) <(sorted $got) | sed 's/^/  /' >&2 || true
      status=1
    fi
    if [ -n "$(sorted $got | uniq -d)" ]; then
      echo "error: a combination is in two groups of $event: $(sorted $got | uniq -d)" >&2
      status=1
    fi
  done
  lines=$(awk '/^  [a-z0-9_-]+:$/ { job = $1 }
               job == "hatari:" && ($1 == "matrix:" || ($1 == "run:" && $2 == "tools/ci-hatari.sh")) { $1 = $1; print }' .github/workflows/build.yml)
  if [ "$lines" != 'run: tools/ci-hatari.sh' ]; then
    echo 'error: the hatari job must run tools/ci-hatari.sh once without arguments' >&2
    status=1
  fi
  [ $status -eq 0 ] && echo "The Hatari regression job selects every combination once."
  return $status
}

case ${1:-} in
  --check)
    check
    exit
    ;;
  --list)
    group_combos "$EVENT" "$2" || { echo "no group $2" >&2; exit 2; }
    exit
    ;;
  --prepare)
    if printf '%s\n' $(event_combos) | sed 's/:.*//' | grep -qx -- "$2"; then
      prepare "$2"
    fi
    exit
    ;;
  --group)
    combos=$(group_combos "$EVENT" "$2") || { echo "no group $2" >&2; exit 2; }
    for config in $(printf '%s\n' $combos | sed 's/:.*//' | sort -u); do
      if [ -f "products/$config/system.img" ] && [ -f "products/$config/test-hd.img" ]; then
        echo "$config: the system and test disk of the build job"
      elif [ -n "${GITHUB_ACTIONS:-}" ]; then
        # the job has no toolchain: the build job did not make them
        echo "::error title=$config::products/$config has no system.img and test-hd.img: did \"build m68k-atari\" fail, or is $config not in it (.github/ci-configs)?"
        exit 1
      else
        echo "::group::build $config"
        build "$config"
        echo "::endgroup::"
      fi
    done
    ;;
  '')
    combos=$(event_combos)
    ;;
  *)
    combos="$*"
    ;;
esac
summary=${GITHUB_STEP_SUMMARY:-/dev/null}
mkdir -p logs
run_one() {
  config=${1%%:*}
  mode=${1#*:}
  local product="products/$config"
  local rom="$product/system.img" disk="$product/test-hd.img" map=
  local log="logs/$config-$mode.log" result=FAILED
  local evidence=()
  if [[ $mode == f030a || $mode == tta || $mode == f040a || $mode == tt040a ]]; then
    map="$product/emutos.map"
  fi
  start=$(date +%s)
  if [[ ! -s "$rom" || ! -s "$disk" || ( -n "$map" && ! -s "$map" ) ]]; then
    echo "$product: missing ROM, test disk or required ROM map from build m68k-atari" >"$log"
  else
    if [ -n "$map" ]; then
      # Collect the test log when the higher-half ROM halts. Console
      # interception reads the BIOS stack as a physical address.
      evidence=(--halt "$(awk '$2 == "halt" {print $1; exit}' "$map")"
                --panic "$(awk '$2 == "dopanic" {print $1; exit}' "$map")")
    fi
    if timeout 2700 python3 tools/run-hatari-tests.py --tos "$rom" --disk "$disk" \
         --mode "$mode" "${evidence[@]}" --timeout 2400 >"$log" 2>&1; then
      result=ok
    fi
  fi
  echo "$result" >"logs/$config-$mode.result"
  echo $(($(date +%s) - start)) >"logs/$config-$mode.seconds"
}
export -f run_one
printf '%s\n' $combos | xargs -P "$(nproc)" -I{} bash -c 'run_one {}'

failed=
{
  echo "| configuration | mode | result | seconds |"
  echo "| --- | --- | --- | ---: |"
} >>"$summary"
for combo in $combos; do
  config=${combo%%:*}
  mode=${combo#*:}
  result=$(cat "logs/$config-$mode.result" 2>/dev/null || echo FAILED)
  seconds=$(cat "logs/$config-$mode.seconds" 2>/dev/null || echo "?")
  echo "::group::$config, $mode: $result ($seconds s)"
  cat "logs/$config-$mode.log"
  echo "::endgroup::"
  echo "| $config | $mode | $result | $seconds |" >>"$summary"
  if [ "$result" != ok ]; then
    failed="$failed $config,$mode"
    echo "::error title=$config, $mode::the tests failed on $config in the $mode mode"
  fi
done
if [ -n "$failed" ]; then
  echo "::error::failed:$failed"
  exit 1
fi
