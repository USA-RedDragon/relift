#!/usr/bin/env bash
# Run every CI job this host can run, in parallel, the same scripts the
# workflows call. Prints each job's wall time and exits nonzero if any failed.
# Usage: all.sh [--help | [--allow-skip PATTERN[,PATTERN...]] JOB...]
# With --help, prints this text and runs nothing. With names, runs only those
# jobs; a name may be a shell pattern, such as "mac-*", and one that matches no
# job fails and lists the valid names.
#
# Jobs named mac-* run on the macOS host CI_MAC (default: the ssh host "mac")
# from a copy of this working tree: the macOS tests, the macOS and iOS cross
# builds of the Game Boy, Game Boy Advance, Nintendo 64 and Master System
# programs, and relift for both Apple targets (the CI image builds those on
# Linux). With CI_MAC empty or the host unreachable they are reported as
# skipped. At most CI_MAC_JOBS of them run at once (default: a share of the
# Mac's cores and memory), the way each runs alone on a CI runner; a job's time
# starts when it does, and the wait is printed apart.
#
# Every other job runs on this host in a slot of its own: a set of
# CI_SLOT_CPUS (default 4, the size of a hosted Linux runner) cores it is
# pinned to, with its docker container, so a job sees the cores a runner has
# and its time does not depend on how many jobs share the host. There are as
# many slots as whole sets fit in the cores this script may use, or CI_JOBS
# if that is set; a job waits for a free slot, and its time starts when it
# gets one. CI_JOBS does not override a job's own worker count. The name
# gb-corpus selects its three ROM shards and the separate gdb job.
#
# A job that takes longer than the timeout-minutes of the workflow job it
# stands for is killed, with its children, and fails. Each job's processes
# carry RELIFT_CI_JOB in their environment, so a stopped job takes down
# even the descendants that left its process group (a setsid, a daemon) or
# were handed to init when their parent died, which a group kill misses.
# Jobs named image-* need docker and the pinned rust-cross image (about 16 GB
# unpacked); without docker, or without the image and room to pull it, they
# are reported as skipped with the reason. Any skipped job fails the run unless a
# leading `--allow-skip PATTERN[,PATTERN...]` names it.
#
# On TERM, INT or HUP it stops every job's process group (with its mac ssh
# session) and lets go of the mac lock before it exits. The whole script is
# one function called on its last line, so editing or replacing this file
# while it runs (a checkout or rebase of the tree) does not change the run.
#
# Build output: CI_WORK and CARGO_TARGET_DIR, when not set, go under
# CI_SCRATCH (default ~/spare when that folder exists, a disk kept for
# builds), as relift-ci and relift-ci/target. The run refuses to start when
# the disk of CI_WORK, of the target dir or of / has under CI_MIN_FREE_GB
# (default 40) GB free: a full run writes tens of GB, and a full / stops the
# whole machine. A read-only / is not checked.
main() {
  case ${1:-} in
    -h | --help)
      sed -n '2,/^[^#]/{/^#/s/^# \{0,1\}//p}' "$0"
      exit 0
      ;;
    -*)
      if [ "$1" != --allow-skip ] || [ $# -lt 2 ]; then
        echo "all.sh: unknown option $1 (see all.sh --help)" >&2
        exit 2
      fi
      ;;
  esac
  # --allow-skip PATTERN[,PATTERN...]: the jobs that may be skipped (no Mac,
  # no docker) without failing the run.
  local allow_skip=
  if [ "${1:-}" = --allow-skip ]; then
    allow_skip=$2
    shift 2
  fi

  local scratch=${CI_SCRATCH:-}
  [ -n "$scratch" ] || [ ! -d "$HOME/spare" ] || scratch=$HOME/spare
  if [ -n "$scratch" ]; then
    export CI_WORK=${CI_WORK:-$scratch/relift-ci}
    export CARGO_TARGET_DIR=${CARGO_TARGET_DIR:-$scratch/relift-ci/target}
  fi

  . "$(dirname "$0")/lib.sh"

  local min=${CI_MIN_FREE_GB:-40} d free
  mkdir -p "${CARGO_TARGET_DIR:-$ROOT/target}"
  # / is checked unless it is mounted read-only (an image-based host such as
  # an immutable OS has no space there to run out of; its work dirs are checked).
  local root=/
  awk '$2 == "/" { ro = ($4 ~ /(^|,)ro(,|$)/) } END { exit !ro }' /proc/self/mounts 2>/dev/null && root=
  for d in "$CI_WORK" "${CARGO_TARGET_DIR:-$ROOT/target}" $root; do
    free=$(df -Pk "$d" | awk 'NR == 2 { print int($4 / 1048576) }')
    if [ "$free" -lt "$min" ]; then
      echo "all.sh: refused: $d has $free GB free, under $min GB (CI_MIN_FREE_GB); free space first" >&2
      exit 98
    fi
  done

  logs="$CI_WORK/logs"
  mkdir -p "$logs"
  # One run per CI_WORK: the next lines clear the previous run's statuses, which another run still
  # writing there would lose (a second all.sh on the same host did exactly that to a long run).
  # The lock goes with the process, so a killed run never leaves it held.
  exec {run_lock}>"$CI_WORK/all.lock"
  flock -n "$run_lock" || {
    echo "all.sh: refused: another all.sh run uses $CI_WORK; give this one its own CI_WORK" >&2
    exit 97
  }
  rm -f "$logs"/*.status "$logs"/*.pgid "$logs"/*.watcher

  jobs=(lint tests-workspace-cpus tests-workspace-switch tests-workspace-core tests-workspace-handhelds tests-workspace-gc tests-workspace-gc-emitted tests-workspace-gc-wii-1 tests-workspace-gc-wii-2 tests-workspace-wiiu-1 tests-workspace-wiiu-2 tests-workspace-wiiu-3 tests-workspace-rest tests-x86 tests-gb-devices tests-gpu-xlate tests-gpu-flipperc tests-gpuapi tests-relift-1 tests-relift-2 tests-relift-e2e-slow tests-relift-e2e-gb-1 tests-relift-e2e-gb-2 tests-relift-e2e-n64 tests-relift-e2e-linux-corpus-1 tests-relift-e2e-linux-corpus-2 tests-relift-e2e-linux-corpus-3 tests-relift-e2e-linux-corpus-4 tests-relift-e2e-linux-corpus-5 tests-relift-e2e-linux-corpus-6 tests-relift-e2e-linux-dynamic tests-relift-e2e-linux-small tests-relift-e2e-mods tests-relift-e2e-tools tests-relift-e2e-tiny tests-relift-e2e-wasm tests-relift-e2e-rest tests-i386-corpus-1 tests-i386-corpus-2 tests-i386-corpus-3 tests-i386-corpus-4 tests-i386-corpus-5 tests-i386-corpus-6 tests-i386-corpus-7 tests-i386-corpus-8 tests-i386-corpus-9 tests-i386-corpus-10 tests-i386-corpus-11 tests-i386-corpus-12 tests-i386-corpus-13 tests-i386-corpus-14 tests-i386-corpus-15 tests-i386-corpus-16 tests-i386-corpus-17 tests-i386-corpus-18 tests-i386-corpus-19 tests-i386-corpus-20 tests-i386-corpus-21 tests-i386-corpus-22 tests-i386-corpus-23 tests-i386-corpus-24 tests-x64-corpus-1 tests-x64-corpus-2 tests-x64-corpus-3 tests-x64-corpus-4 tests-x64-corpus-5 tests-x64-corpus-6 tests-x64-corpus-7 tests-x64-corpus-8 i386-corpus-cold mesh-kat windows-lavapipe windows-corpus-1 windows-corpus-2 windows-corpus-3 windows-corpus-4 nds-timing-sdk vita-sdk-samples ps4 docs gb-corpus-1 gb-corpus-2 gb-corpus-3 gb-corpus-gdb gb-cdev z80-sst z80-zexdoc m68k-kat generated workflows runtime-charter runtime-tests-default runtime-tests-pages16 runtime-tests-bits36 release-guard)
  if [ "$(uname -s):$(uname -m)" = Linux:x86_64 ]; then
    jobs+=(tests-relift-e2e-orbis-1 tests-relift-e2e-orbis-2 tests-relift-e2e-orbis-3)
  fi
  image_targets=(x86_64-unknown-linux-gnu aarch64-unknown-linux-gnu x86_64-pc-windows-gnullvm aarch64-pc-windows-gnullvm)
  if [ "$(uname -s)" = Linux ]; then
    jobs+=(appimage cross-windows-x64 cross-windows-arm64 cross-android-arm64)
    jobs+=(cross-gba-windows-x64 cross-gba-windows-arm64 cross-gba-android-arm64)
    jobs+=(cross-n64-windows-x64 cross-n64-windows-arm64 cross-n64-android-arm64)
    jobs+=(cross-sms-windows-x64 cross-sms-windows-arm64 cross-sms-android-arm64)
    jobs+=(cross-nds-windows-x64 cross-nds-windows-arm64 cross-nds-android-arm64)
    for t in "${image_targets[@]}"; do jobs+=("image-$t"); done
  fi
  jobs+=(mac-tests-workspace-cpus mac-tests-workspace-switch mac-tests-workspace-core mac-tests-workspace-handhelds mac-tests-workspace-gc mac-tests-workspace-gc-emitted mac-tests-workspace-gc-wii-1 mac-tests-workspace-gc-wii-2 mac-tests-workspace-wiiu-1 mac-tests-workspace-wiiu-2 mac-tests-workspace-wiiu-3 mac-tests-workspace-rest mac-tests-workspace-x86 mac-release-aarch64-apple-darwin mac-release-x86_64-apple-darwin mac-tests-relift-1 mac-tests-relift-2)
  jobs+=(mac-tests-relift-e2e-slow mac-tests-relift-e2e-gb-1 mac-tests-relift-e2e-gb-2 mac-tests-relift-e2e-tiny mac-tests-relift-e2e-tools mac-tests-relift-e2e-rest mac-tests-relift-e2e-linux-corpus-1 mac-tests-relift-e2e-linux-corpus-2 mac-tests-relift-e2e-linux-corpus-3 mac-tests-relift-e2e-linux-corpus-4 mac-tests-relift-e2e-linux-corpus-5 mac-tests-relift-e2e-linux-corpus-6 mac-tests-relift-e2e-linux-dynamic mac-tests-relift-e2e-linux-small mac-tests-relift-e2e-mods mac-cross-ios-arm64 mac-cross-gba-ios-arm64)
  jobs+=(mac-cross-n64-ios-arm64 mac-cross-sms-ios-arm64 mac-cross-macos-x64 mac-cross-gba-macos-x64)
  jobs+=(mac-cross-n64-macos-x64 mac-cross-sms-macos-x64 mac-runtime-tests mac-runtime-switch)

  if [ $# -gt 0 ]; then
    picked=()
    for pat in "$@"; do
      [ "$pat" != gb-corpus ] || pat='gb-corpus-*'
      found=
      for j in "${jobs[@]}"; do
        case $j in $pat) found=1 ;; *) continue ;; esac
        case " ${picked[*]-} " in *" $j "*) ;; *) picked+=("$j") ;; esac
      done
      [ -n "$found" ] || { echo "no job matches $pat; the jobs are: ${jobs[*]}" >&2; exit 2; }
    done
    want=("${jobs[@]}")
    jobs=()
    for j in "${want[@]}"; do
      case " ${picked[*]} " in *" $j "*) jobs+=("$j") ;; esac
    done
  fi

  has_mac=
  for j in "${jobs[@]}"; do
    case $j in mac-*) has_mac=1 ;; esac
  done

  CI_MAC=${CI_MAC-mac}
  mac_ssh() {
    ssh -o BatchMode=yes -o ConnectTimeout=8 "$CI_MAC" "$@" 7>&-
  }

  mac_prune='find "$HOME/relift-ci/cache" -mindepth 3 -maxdepth 3 -path "*/target/tmp" -prune -exec rm -rf {} + 2>/dev/null; true'
  mac_clear_scratch() { mac_ssh "$mac_prune"; }

  mac_fit_cache() {
    local floor=${CI_MAC_MIN_FREE_GB:-20}
    [[ $floor =~ ^[0-9]+$ ]] || return 1
    mac_ssh "bash -s -- $floor" <<'EOF'
set -euo pipefail
floor=$1
root="$HOME/relift-ci/cache"
free_gb() { df -Pk "$HOME" | awk 'NR==2 && $4 ~ /^[0-9]+$/ {print int($4 / 1048576); valid=1} END {exit !valid}'; }
free=$(free_gb)
while [ "$free" -lt "$floor" ]; do
  victim=
  oldest=0
  for entry in "$root"/*; do
    [ -d "$entry" ] && [ ! -L "$entry" ] && [ "${entry%.lock}" = "$entry" ] &&
      [ ! -e "$entry.lock" ] && [ ! -L "$entry.lock" ] || continue
    stamp=$(stat -f %m "$entry/.run" 2>/dev/null) || stamp=0
    if [ -z "$victim" ] || [ "$stamp" -lt "$oldest" ]; then
      victim=$entry
      oldest=$stamp
    fi
  done
  [ -n "$victim" ] || break
  mkdir "$victim.lock" 2>/dev/null || exit 1
  status=0
  rm -rf -- "$victim" || status=$?
  rmdir "$victim.lock"
  [ "$status" -eq 0 ] || exit "$status"
  free=$(free_gb)
done
printf '%s\n' "$free"
EOF
  }
  mac_prepare() {
    local mac_free candidate
    if ! mac_ssh true 2>/dev/null; then
      mac_reason="ssh $CI_MAC is unreachable"
    elif ! mac_retry_stale; then
      mac_reason="could not remove stale Mac scratch recorded in $mac_stale"
    elif ! mac_clear_scratch; then
      mac_reason="could not clear the test scratch on $CI_MAC"
    elif ! mac_free=$(exec 7>&-; mac_fit_cache); then
      mac_reason="could not fit the build cache to the free-space floor on $CI_MAC"
    elif [ "$mac_free" -lt "${CI_MAC_MIN_FREE_GB:-20}" ]; then
      mac_reason="$CI_MAC has $mac_free GB free, under CI_MAC_MIN_FREE_GB=${CI_MAC_MIN_FREE_GB:-20}: not starting"
      return 1
    else
      mac_defer_stop
      if candidate=$(exec 7>&-; mac_ssh 'mkdir -p relift-ci && mktemp -d relift-ci/run.XXXXXXXX') &&
        [[ $candidate =~ ^relift-ci/run\.[a-zA-Z0-9]+$ ]]; then
        mac_dir=$candidate
        if ! printf '%s\n' "$mac_dir" >"$mac_stale"; then
          mac_reason="could not record Mac scratch in $mac_stale"
          return 1
        fi
      fi
      mac_honor_stop
      if [ -z "$mac_dir" ]; then
        mac_reason="could not allocate a run directory on $CI_MAC"
      elif mac_copy; then
        return 0
      else
        mac_reason="could not copy the tree to $CI_MAC"
      fi
    fi
    return 77
  }

  image_skip=
  image=$(sed -n 's/^CROSS_IMAGE=//p' "$ROOT/scripts/ci/cross-image.sh")
  if ! docker info >/dev/null 2>&1; then
    image_skip="docker is not available"
  elif ! docker image inspect "$image" >/dev/null 2>&1; then
    free=$(df -Pk "$(docker info --format '{{.DockerRootDir}}' 2>/dev/null || echo /)" 2>/dev/null | awk 'NR==2 {print int($4 / 1048576)}')
    [ "${free:-0}" -ge 24 ] || image_skip="the rust-cross image is not pulled and only ${free:-0} GB are free (it needs about 16 GB)"
  fi

  # mac_default_cap: how many mac jobs to run at once, from the Mac's cores and
  # memory: one per three cores (the size of a hosted macOS runner) and one per
  # 2.5 GB, at least one.
  mac_default_cap() {
    local cpus mem
    read -r cpus mem < <(ssh -o BatchMode=yes "$CI_MAC" 'sysctl -n hw.ncpu hw.memsize' | tr '\n' ' '; echo) || true
    if [[ ! $cpus =~ ^[0-9]+$ || ! $mem =~ ^[0-9]+$ ]]; then
      echo 1
      return
    fi
    local by_cpu=$(((cpus + 2) / 3)) by_mem=$((mem / 2684354560))
    local cap=$((by_cpu < by_mem ? by_cpu : by_mem))
    echo $((cap < 1 ? 1 : cap))
  }

  # limit_minutes NAME: the timeout-minutes of the workflow job that runs NAME.
  limit_minutes() {
    local wf=
    case $1 in
      tests-relift-e2e-*) wf=ci.yaml:tests-relift-e2e ;;
      tests-relift-[12]) wf=ci.yaml:tests-relift ;;
      tests-i386-corpus-*) wf=ci.yaml:tests-i386-corpus ;;
      tests-x64-corpus-*) wf=ci.yaml:tests-x64-corpus ;;
      tests-workspace-*) wf=ci.yaml:tests-workspace ;;
      gb-corpus-*) wf=ci.yaml:gb-corpus ;;
      windows-corpus-*) wf=ci.yaml:windows-corpus ;;
      lint | tests-x86 | tests-gb-devices | tests-gpu-xlate | tests-gpu-flipperc | tests-gpuapi | tests-relift | mesh-kat | windows-lavapipe | windows-corpus | nds-timing-sdk | vita-sdk-samples | ps4 | docs | gb-cdev | z80-sst | z80-zexdoc | m68k-kat | generated | workflows | appimage) wf=ci.yaml:$1 ;;
      mac-runtime-tests | mac-runtime-switch) wf=runtime.yaml:c-tests ;;
      mac-tests-workspace-*) wf=ci.yaml:macos-workspace ;;
      mac-tests-relift-[12]) wf=ci.yaml:macos-relift ;;
      mac-tests-relift-e2e-gb-[12]) wf=ci.yaml:macos-relift-e2e-gb ;;
      mac-tests-relift-e2e-linux-* | mac-tests-relift-e2e-mods) wf=ci.yaml:macos-relift-e2e-linux ;;
      mac-tests-*) wf=ci.yaml:macos-${1#mac-tests-} ;;
      image-*) wf=ci.yaml:cross ;;
      runtime-charter) wf=runtime.yaml:charter ;;
      runtime-tests | runtime-tests-*) wf=runtime.yaml:c-tests ;;
      release-guard) wf=cross.yaml:release-guard ;;
      mac-cross-*) wf=cross.yaml:macos ;;
      cross-*) wf=cross.yaml:linux ;;
      mac-release-*) wf=release-cli.yaml:relift ;;
    esac
    [ -n "$wf" ] || return 0
    awk -v want="${wf#*:}" '
      /^  [A-Za-z0-9_-]+:$/ { in_job = ($1 == want ":") }
      in_job && $1 == "timeout-minutes:" { print $2; exit }
    ' "$ROOT/.github/workflows/${wf%%:*}"
  }

  # reap PATTERN: KILL every process of this user whose RELIFT_CI_JOB matches
  # the regular expression PATTERN. Linux only (it reads /proc/PID/environ); a no-op elsewhere.
  reap() {
    local e p
    [ -d /proc/self ] || return 0
    for e in /proc/[0-9]*/environ; do
      p=${e#/proc/}
      p=${p%/environ}
      [ "$p" = "$$" ] && continue
      grep -azq "^RELIFT_CI_JOB=$1\$" "$e" 2>/dev/null 4>&- 7>&- && kill -KILL "$p" 2>/dev/null
    done
    return 0
  }

  # stop_all CODE: on TERM, INT or HUP, stop every job's process group (a
  # job runs in a group of its own, with its mac ssh session), the per-job
  # watchers and the holder of the mac lock, then exit with CODE.
  stop_mac_wait() {
    mac_wait_interrupted=1
    [ -z "$mac_holder" ] || kill -USR2 "$mac_holder" 2>/dev/null || true
  }

  stop_all() {
    trap stop_mac_wait TERM INT HUP
    set +e
    local f g
    for f in "$logs"/*.pgid; do
      [ -f "$f" ] && g=$(cat "$f" 4>&-) && kill -TERM -- "-$g" 2>/dev/null
    done
    kill -TERM "${subs[@]}" 2>/dev/null
    sleep 2 4>&-
    for f in "$logs"/*.pgid; do
      [ -f "$f" ] && g=$(cat "$f" 4>&-) && kill -KILL -- "-$g" 2>/dev/null
    done
    kill -KILL "${subs[@]}" 2>/dev/null
    reap "$$-.*"
    if [ -n "$mac_holder" ]; then
      kill -TERM "$mac_holder" 2>/dev/null
      while :; do
        mac_wait_interrupted=
        wait "$mac_holder"
        [ -n "$mac_wait_interrupted" ] || break
      done
    fi
    rm -f "$logs"/*.pgid "$tokens" "$slots" 4>&-
    exit "$1"
  }

  # on_mac JOB KIND CMD: run CMD on the mac in the copied tree (see
  # mac-run.sh), with the target cache of what KIND builds.
  # The macOS e2e jobs fail a test that cannot run instead of skipping it, as the workflow's
  # RELIFT_CI=1 does for those jobs: without it a missing tool turns the job into a 1 second pass.
  on_mac() {
    local mac_ci= mac_run=${mac_dir##*/}
    case $1 in
      mac-tests-relift-e2e-mods) ;;
      mac-tests-relift-e2e-*) mac_ci=1 ;;
    esac
    # The pinned zig (ZIG_VERSION, lib.sh) and its ld.lld and llvm-objcopy shims, kept on the Mac under
    # ~/relift-ci/zig as install-zig.sh lays it out on a hosted runner, and Homebrew's LLVM (llvm-mc) go on
    # PATH where present; a ssh command gets no login PATH. An e2e job without zig fails at once.
    local tools="for d in \$HOME/relift-ci/zig/shim \$HOME/relift-ci/zig/zig-aarch64-macos-$ZIG_VERSION; do [ ! -d \$d ] || PATH=\$d:\$PATH; done
      [ ! -d /opt/homebrew/opt/llvm/bin ] || PATH=\$PATH:/opt/homebrew/opt/llvm/bin"
    [ -z "$mac_ci" ] || tools="$tools
      command -v zig >/dev/null || { echo \"$1: no zig $ZIG_VERSION on PATH (looked in \$HOME/relift-ci/zig/zig-aarch64-macos-$ZIG_VERSION, then PATH)\" >&2; exit 1; }"
    ssh -tt -o BatchMode=yes "$CI_MAC" "eval \"\$(/opt/homebrew/bin/brew shellenv 2>/dev/null || true)\"
      $tools
      cd \"\$HOME/$mac_dir/src\" && CI_MAC_WORK=\"\$HOME/$mac_dir/work\" CI_MAC_RUN=$mac_run ${mac_ci:+RELIFT_CI=1} ${CI_MAC_CACHE_GB:+CI_MAC_CACHE_GB=$CI_MAC_CACHE_GB} ${CI_MAC_JOB_MIN_FREE_GB:+CI_MAC_JOB_MIN_FREE_GB=$CI_MAC_JOB_MIN_FREE_GB} scripts/ci/mac-run.sh $1 $2 $3"
  }

  # job NAME: run one job; exit 77 means skipped, with the reason on stdout.
  job() {
    case $1 in
      tests-relift-e2e-orbis-[1-3]) RELIFT_CI=1 "$ROOT/scripts/ci/tests-relift-e2e.sh" "${1#tests-relift-e2e-}" ;;
      tests-relift-e2e-*) "$ROOT/scripts/ci/tests-relift-e2e.sh" "${1#tests-relift-e2e-}" ;;
      tests-workspace-*) "$ROOT/scripts/ci/tests-workspace.sh" "${1#tests-workspace-}" ;;
      runtime-tests-*) "$ROOT/scripts/ci/runtime-tests.sh" "${1#runtime-tests-}" ;;
      tests-relift-[12]) "$ROOT/scripts/ci/tests-relift.sh" "${1#tests-relift-}" ;;
      tests-i386-corpus-*) "$ROOT/scripts/ci/tests-i386-corpus.sh" "${1#tests-i386-corpus-}" ;;
      tests-x64-corpus-*) "$ROOT/scripts/ci/tests-i386-corpus.sh" "${1#tests-x64-corpus-}" 8 x86_64 ;;
      # Local only: every i386 program in the cold mode, one part (no hosted job: it takes longer than 15 minutes).
      i386-corpus-cold) I386_MODES=cold "$ROOT/scripts/ci/tests-i386-corpus.sh" 1 1 ;;
      gb-corpus-*)
        # Match the hosted matrix. Concurrent shards must not share ROM downloads or builds.
        local part=${1#gb-corpus-}
        [ "$part" = gdb ] || part=$part/3
        CI_WORK="$CI_WORK/$1" "$ROOT/scripts/ci/gb-corpus.sh" "$part"
        ;;
      windows-lavapipe) "$ROOT/scripts/ci/windows-corpus-docker.sh" lavapipe ;;
      windows-corpus-*) "$ROOT/scripts/ci/windows-corpus-docker.sh" corpus "${1#windows-corpus-}/4" ;;
      cross-gba-*) "$ROOT/scripts/ci/gbcross.sh" "${1#cross-gba-}" --guest gba --jobs 4 ;;
      cross-n64-*) "$ROOT/scripts/ci/gbcross.sh" "${1#cross-n64-}" --guest n64 --jobs 4 ;;
      cross-sms-*) "$ROOT/scripts/ci/gbcross.sh" "${1#cross-sms-}" --guest sms --jobs 4 ;;
      cross-nds-*) "$ROOT/scripts/ci/gbcross.sh" "${1#cross-nds-}" --guest nds --jobs 4 ;;
      cross-*) "$ROOT/scripts/ci/gbcross.sh" "${1#cross-}" --jobs 4 ;;
      image-*)
        [ -z "$image_skip" ] || { echo "$image_skip"; return 77; }
        "$ROOT/scripts/ci/cross-image.sh" "${1#image-}"
        ;;
      nds-timing-sdk)
        docker info >/dev/null 2>&1 || { echo "docker is not available"; return 77; }
        "$ROOT/scripts/ci/nds-timing-sdk.sh"
        ;;
      vita-sdk-samples) "$ROOT/scripts/ci/vita-sdk-samples.sh" ;;
      mac-*)
        [ "$mac_rc" -eq 0 ] || { echo "$mac_reason"; return "$mac_rc"; }
        case $1 in
          mac-runtime-tests) on_mac "$1" runtime "scripts/ci/runtime-tests.sh" ;;
          mac-runtime-switch) on_mac "$1" runtime "scripts/ci/runtime-tests.sh switch" ;;
          mac-tests-workspace-*) on_mac "$1" debug "scripts/ci/tests.sh workspace ${1#mac-tests-workspace-}" ;;
          mac-tests-relift-[12]) on_mac "$1" debug "scripts/ci/tests.sh relift ${1#mac-tests-relift-}" ;;
          mac-tests-relift-e2e-slow) on_mac "$1" debug "scripts/ci/tests.sh e2e-slow" ;;
          mac-tests-relift-e2e-gb-[12]) on_mac "$1" debug "scripts/ci/tests.sh e2e-gb ${1#mac-tests-relift-e2e-gb-}" ;;
          mac-tests-relift-e2e-tiny) on_mac "$1" debug "scripts/ci/tests.sh e2e-tiny" ;;
          mac-tests-relift-e2e-tools) on_mac "$1" debug "scripts/ci/tests.sh e2e-tools" ;;
          mac-tests-relift-e2e-rest) on_mac "$1" debug "scripts/ci/tests.sh e2e-rest" ;;
          mac-tests-relift-e2e-linux-*) on_mac "$1" debug "scripts/ci/tests.sh e2e-linux ${1#mac-tests-relift-e2e-linux-}" ;;
          mac-tests-relift-e2e-mods) on_mac "$1" debug "scripts/ci/tests.sh e2e-mods" ;;
          mac-cross-gba-*) on_mac "$1" debug "scripts/ci/gbcross.sh ${1#mac-cross-gba-} --guest gba --jobs 4" ;;
          mac-cross-n64-*) on_mac "$1" debug "scripts/ci/gbcross.sh ${1#mac-cross-n64-} --guest n64 --jobs 4" ;;
          mac-cross-sms-*) on_mac "$1" debug "scripts/ci/gbcross.sh ${1#mac-cross-sms-} --guest sms --jobs 4" ;;
          mac-cross-*) on_mac "$1" debug "scripts/ci/gbcross.sh ${1#mac-cross-} --jobs 4" ;;
          mac-release-*) on_mac "$1" "release-${1#mac-release-}" "scripts/ci/release-mac.sh relift ${1#mac-release-}" ;;
        esac
        ;;
      *) "$ROOT/scripts/ci/$1.sh" ;;
    esac
  }

  # slot_cpus: the CPU list of each slot, CI_SLOT_CPUS cores of the ones
  # this script may run on, CI_JOBS of them if set, at least one. A slot is
  # handed out as one byte, its index as a letter, because readers of a FIFO
  # read a line a byte at a time and would interleave longer tokens.
  slot_cpus=()
  local per=${CI_SLOT_CPUS:-4} cpus=() n i
  mapfile -t cpus < <(taskset -cp $$ | sed 's/.*: //' | tr ',' '\n' | awk -F- '{ e = NF > 1 ? $2 : $1; for (c = $1; c <= e; c++) print c }')
  n=$((${#cpus[@]} / per))
  [ "$n" -ge 1 ] || n=1
  [ "$n" -le 26 ] || n=26
  [ -z "${CI_JOBS:-}" ] || [ "$CI_JOBS" -ge "$n" ] || n=$CI_JOBS
  # CI_JOBS limits admission, not the worker count inside each pinned job.
  unset CI_JOBS
  for ((i = 0; i < n; i++)); do
    local set=("${cpus[@]:i*per:per}")
    [ "${#set[@]}" -gt 0 ] || set=("${cpus[@]}")
    slot_cpus+=("$(IFS=,; echo "${set[*]}")")
  done
  letters=abcdefghijklmnopqrstuvwxyz

  slots="$logs/host.slots"
  rm -f "$slots"
  mkfifo "$slots"
  exec 9<>"$slots"
  printf '%s' "${letters:0:n}" >&9
  mac_lock=${CI_MAC_LOCK:-$HOME/.cache/relift/mac.lock}
  tokens="$logs/mac.tokens"
  rm -f "$tokens"
  mkfifo "$tokens"
  exec 8<>"$tokens"
  subs=()
  mac_holder=
  trap 'stop_all 143' TERM
  trap 'stop_all 130' INT
  trap 'stop_all 129' HUP
  if [ -n "$has_mac" ]; then
    mac_total=0
    for j in "${jobs[@]}"; do
      case $j in mac-*) mac_total=$((mac_total + 1)) ;; esac
    done
    mac_parent="$logs/mac-parent"
    rm -f "$mac_parent"
    mkfifo "$mac_parent"
    exec 6<>"$mac_parent" 5<"$mac_parent" 4>"$mac_parent"
    exec 6>&-
    rm -f "$mac_parent" 4>&-
    set -m
    (
      set +m
      mac_dir= mac_rc=0 mac_reason= mac_cap=1
      mac_stopping= mac_parent_dead= mac_abort= mac_cleanup_pid= mac_in_cleanup=
      mac_flock_pid= mac_copy_pid= mac_watch_pid= mac_copy_watchdog=
      mac_stop_copy() {
        [ -n "$mac_copy_pid" ] && [ -z "$mac_copy_watchdog" ] || return 0
        kill -TERM -- "-$mac_copy_pid" 2>/dev/null || true
        set -m
        ( sleep 5; kill -KILL -- "-$mac_copy_pid" 2>/dev/null || true ) 7>&- &
        mac_copy_watchdog=$!
        set +m
      }
      mac_request_stop() {
        mac_stopping=1
        [ -z "$mac_flock_pid" ] || kill -TERM "$mac_flock_pid" 2>/dev/null || true
        [ -z "$mac_cleanup_pid" ] || mac_abort_cleanup
        mac_stop_copy
      }
      mac_defer_stop() {
        trap mac_request_stop TERM INT HUP
        trap 'mac_parent_dead=1; mac_request_stop' USR1
      }
      mac_honor_stop() {
        trap 'mac_stopping=1; exit 143' TERM INT HUP
        trap 'mac_parent_dead=1; mac_stopping=1; exit 143' USR1
        [ -z "$mac_stopping" ] || exit 143
      }
      mac_abort_cleanup() {
        mac_abort=1
        [ -z "$mac_cleanup_pid" ] || kill -KILL -- "-$mac_cleanup_pid" 2>/dev/null || true
      }
      mac_cleanup_stop() {
        [ -z "$mac_stopping" ] || mac_abort_cleanup
        mac_stopping=1
      }
      mac_watch_parent() {
        local holder=$BASHPID
        ( read -r -u 5 || kill -USR1 "$holder" 2>/dev/null ) &
        mac_watch_pid=$!
        exec 5<&-
      }
      mac_remove() {
        local dir=$1 rc=0 left
        [[ $dir =~ ^relift-ci/run\.[a-zA-Z0-9]+$ ]] || return 1
        [ -z "$mac_abort" ] || return 1
        [ -n "$mac_in_cleanup" ] || mac_defer_stop
        set -m
        timeout -k 2 "${mac_cleanup_seconds}s" ssh -o BatchMode=yes -o ConnectTimeout=8 "$CI_MAC" \
          "$mac_prune; rm -rf $dir; [ -e $dir ] && echo left || echo gone" >"$logs/mac-cleanup.out" 7>&- &
        mac_cleanup_pid=$!
        set +m
        [ -z "$mac_abort" ] || mac_abort_cleanup
        [ -n "$mac_in_cleanup" ] || [ -z "$mac_stopping" ] || exit 143
        while :; do
          rc=0
          wait "$mac_cleanup_pid" 2>/dev/null || rc=$?
          [ "$rc" -gt 128 ] && kill -0 "$mac_cleanup_pid" 2>/dev/null || break
        done
        mac_cleanup_pid=
        [ -n "$mac_in_cleanup" ] || mac_honor_stop
        [ "$rc" -eq 0 ] && read -r left <"$logs/mac-cleanup.out" && [ "$left" = gone ]
      }
      mac_retry_stale() {
        local dir
        [ -f "$mac_stale" ] || return 0
        read -r dir <"$mac_stale" && mac_remove "$dir" && rm -f "$mac_stale" 7>&-
      }
      mac_acquire() {
        mkdir -p "$(dirname "$mac_lock")" && { exec 7>"$mac_lock"; } || return 1
        mac_defer_stop
        flock 7 &
        mac_flock_pid=$!
        [ -z "$mac_stopping" ] || exit 143
        local rc=0
        wait "$mac_flock_pid" || rc=$?
        mac_honor_stop
        mac_flock_pid=
        return "$rc"
      }
      mac_copy() {
        mac_defer_stop
        set -m
        (
          set +m
          trap ':' TERM
          mac_ssh "mkdir -p $mac_dir/src" &&
            git ls-files -z | rsync -a --from0 --files-from=- "$ROOT/" "$CI_MAC:$mac_dir/src/"
        ) 7>&- &
        mac_copy_pid=$!
        set +m
        [ -z "$mac_stopping" ] || exit 143
        local rc=0
        wait "$mac_copy_pid" || rc=$?
        mac_honor_stop
        mac_copy_pid=
        return "$rc"
      }
      mac_cleanup() {
        mac_in_cleanup=1
        trap mac_cleanup_stop TERM INT HUP
        trap '' USR1
        if [ -n "$mac_watch_pid" ]; then
          kill -TERM "$mac_watch_pid" 2>/dev/null || true
          wait "$mac_watch_pid" 2>/dev/null || true
        fi
        if [ -n "$mac_parent_dead" ]; then
          local f pid
          for f in "$logs"/mac-*.watcher; do
            if [ -f "$f" ] && read -r pid <"$f"; then kill -KILL "$pid" 2>/dev/null || true; fi
          done
          for f in "$logs"/mac-*.pgid; do
            if [ -f "$f" ] && read -r pid <"$f"; then kill -KILL -- "-$pid" 2>/dev/null || true; fi
          done
        fi
        if [ -n "$mac_cleanup_pid" ]; then
          mac_abort_cleanup
          wait "$mac_cleanup_pid" 2>/dev/null || true
          mac_cleanup_pid=
        fi
        if [ -n "$mac_flock_pid" ]; then
          kill -TERM "$mac_flock_pid" 2>/dev/null || true
          wait "$mac_flock_pid" 2>/dev/null || true
        fi
        if [ -n "$mac_copy_pid" ]; then
          mac_stop_copy
          wait "$mac_copy_pid" 2>/dev/null || true
          kill -KILL -- "-$mac_copy_watchdog" 2>/dev/null || true
          wait "$mac_copy_watchdog" 2>/dev/null || true
        fi
        [ -n "$mac_dir" ] || return 0
        local left
        if mac_remove "$mac_dir"; then
          rm -f "$mac_stale" 7>&-
          left=gone
        else
          left="deferred; next lease will retry from $mac_stale"
          echo "all.sh: $CI_MAC:$mac_dir cleanup $left" >&2
        fi
        echo "$CI_MAC:$mac_dir after the mac jobs: $left" >"$logs/mac-scratch.log"
      }
      if [ -z "$CI_MAC" ]; then
        mac_rc=77
        mac_reason="CI_MAC is empty"
      else
        mac_cleanup_seconds=${CI_MAC_CLEANUP_TIMEOUT:-30}
        [[ $mac_cleanup_seconds =~ ^[1-9][0-9]?$ ]] || mac_cleanup_seconds=30
        mac_host_key=$(printf '%s' "$CI_MAC" | sha256sum)
        mac_stale="$mac_lock.stale.${mac_host_key%% *}"
        trap mac_cleanup EXIT
        trap mac_abort_cleanup USR2
        mac_honor_stop
        mac_watch_parent
        if mac_acquire; then
          mac_prepare || mac_rc=$?
          if [ "$mac_rc" -eq 0 ]; then
            mac_cap=${CI_MAC_JOBS:-$(exec 7>&-; mac_default_cap)}
          fi
        else
          mac_rc=1
          mac_reason="could not acquire the Mac phase lease"
        fi
      fi
      printf '%s\n' "$mac_dir" "$mac_rc" "$mac_reason" >"$logs/mac-preparation"
      for ((i = 0; i < mac_cap; i++)); do echo >&8; done
      [ "$mac_rc" -eq 0 ] || exit 0
      shopt -s nullglob
      while kill -0 "$$" 2>/dev/null; do
        mac_statuses=("$logs"/mac-*.status)
        [ "${#mac_statuses[@]}" -lt "$mac_total" ] || break
        sleep 1 7>&-
      done
    ) 4>&- &
    mac_holder=$!
    set +m
    exec 5<&-
  fi

  for j in "${jobs[@]}"; do
    (
      queued=0
      held=
      slot=
      q=$(date +%s)
      if [ "${j#mac-}" != "$j" ]; then
        read -r -u 8
        held=1
        {
          read -r mac_dir
          read -r mac_rc
          read -r mac_reason
        } <"$logs/mac-preparation"
      else
        read -r -n 1 -u 9 slot
      fi
      queued=$(($(date +%s) - q))
      s=$(date +%s)
      set +e
      limit=$(limit_minutes "$j")
      set -m
      (
        export RELIFT_CI_JOB="$$-$j"
        if [ -n "$slot" ]; then
          i=${letters%%"$slot"*}
          export CI_CPUSET=${slot_cpus[${#i}]}
          taskset -cp "$CI_CPUSET" "$BASHPID" >/dev/null
        fi
        job "$j"
      ) >"$logs/$j.log" 2>&1 &
      pid=$!
      echo "$pid" >"$logs/$j.pgid"
      killed=
      while kill -0 "$pid" 2>/dev/null; do
        if [ -n "$limit" ] && [ $(($(date +%s) - s)) -ge $((limit * 60)) ]; then
          kill -TERM -- "-$pid" 2>/dev/null
          sleep 3
          kill -KILL -- "-$pid" 2>/dev/null
          reap "$$-$j"
          killed=1
          break
        fi
        sleep 1
      done
      wait "$pid" 2>/dev/null
      rc=$?
      rm -f "$logs/$j.pgid"
      set +m
      set -e
      [ -z "$held" ] || echo >&8
      [ -z "$slot" ] || printf '%s' "$slot" >&9
      if [ -n "$killed" ]; then
        echo "killed after $limit minutes (the workflow's timeout-minutes)" >>"$logs/$j.log"
        rc=1
      fi
      case $rc in
        0) r=ok ;;
        77) r=SKIP ;;
        *) r=FAIL ;;
      esac
      note="$logs/$j.log"
      [ "$r" = SKIP ] && note="skipped: $(tail -n 1 "$logs/$j.log")"
      if [ "$r" = FAIL ] && missing=$(grep -m1 '^missing: ' "$logs/$j.log"); then
        note="this machine lacks a part the job needs, so the job did not check the code: $missing ($logs/$j.log)"
      fi
      [ "$queued" -eq 0 ] || note="$note (queued ${queued}s)"
      printf '%-40s %-4s %5ss  %s\n' "$j" "$r" "$(($(date +%s) - s))" "$note" >"$logs/$j.status"
    ) 4>&- &
    subs+=("$!")
    case $j in mac-*) printf '%s\n' "$!" >"$logs/$j.watcher" ;; esac
  done
  wait

  fail=0
  for j in "${jobs[@]}"; do
    cat "$logs/$j.status"
    grep -qE ' (ok|SKIP) ' "$logs/$j.status" || fail=1
    # A skipped job did not check the code: it fails the run unless
    # --allow-skip names it.
    if grep -qE ' SKIP ' "$logs/$j.status"; then
      ok_skip=
      IFS=, read -ra pats <<<"$allow_skip"
      for pat in "${pats[@]}"; do
        case $j in $pat) ok_skip=1 ;; esac
      done
      [ -n "$ok_skip" ] || { echo "all.sh: $j was skipped and is not in --allow-skip" >&2; fail=1; }
    fi
  done
  exit "$fail"
}

main "$@"; exit $?
