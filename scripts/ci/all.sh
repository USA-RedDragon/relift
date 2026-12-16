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
# starts when it does, and the wait is printed apart. Each has its own cargo
# target directory under ~/relift-ci/cache on the Mac, kept between runs like
# rust-cache, and pruned when they grow past CI_MAC_CACHE_GB (default 8)
# gigabytes in all. The mac jobs fail without starting when the Mac's home
# disk has under CI_MAC_MIN_FREE_GB (default 20) GB free, counting the cache
# above its budget as free (each job prunes it before its own check), and
# each job when under CI_MAC_JOB_MIN_FREE_GB (default 10). One lock, CI_MAC_LOCK (default ~/.cache/relift/mac.lock), is held
# for the whole mac phase, so two runs of this script never share the Mac and
# the second waits for the first.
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
  rm -f "$logs"/*.status "$logs"/*.pgid

  jobs=(lint tests-workspace-cpus tests-workspace-switch tests-workspace-core tests-workspace-handhelds tests-workspace-gc tests-workspace-gc-emitted tests-workspace-gc-wii-1 tests-workspace-gc-wii-2 tests-workspace-wiiu-1 tests-workspace-wiiu-2 tests-workspace-wiiu-3 tests-workspace-rest tests-x86 tests-gb-devices tests-gpu-xlate tests-gpu-flipperc tests-gpuapi tests-relift-1 tests-relift-2 tests-relift-e2e-slow tests-relift-e2e-gb-1 tests-relift-e2e-gb-2 tests-relift-e2e-n64 tests-relift-e2e-linux-corpus-1 tests-relift-e2e-linux-corpus-2 tests-relift-e2e-linux-corpus-3 tests-relift-e2e-linux-corpus-4 tests-relift-e2e-linux-corpus-5 tests-relift-e2e-linux-corpus-6 tests-relift-e2e-linux-dynamic tests-relift-e2e-linux-small tests-relift-e2e-mods tests-relift-e2e-tools tests-relift-e2e-tiny tests-relift-e2e-wasm tests-relift-e2e-rest tests-i386-corpus-1 tests-i386-corpus-2 tests-i386-corpus-3 tests-i386-corpus-4 tests-i386-corpus-5 tests-i386-corpus-6 tests-i386-corpus-7 tests-i386-corpus-8 tests-i386-corpus-9 tests-i386-corpus-10 tests-i386-corpus-11 tests-i386-corpus-12 tests-i386-corpus-13 tests-i386-corpus-14 tests-i386-corpus-15 tests-i386-corpus-16 tests-i386-corpus-17 tests-i386-corpus-18 tests-i386-corpus-19 tests-i386-corpus-20 tests-i386-corpus-21 tests-i386-corpus-22 tests-i386-corpus-23 tests-i386-corpus-24 tests-x64-corpus-1 tests-x64-corpus-2 tests-x64-corpus-3 tests-x64-corpus-4 tests-x64-corpus-5 tests-x64-corpus-6 tests-x64-corpus-7 tests-x64-corpus-8 i386-corpus-cold mesh-kat windows-lavapipe windows-corpus-1 windows-corpus-2 windows-corpus-3 windows-corpus-4 nds-timing-sdk ps4 docs gb-corpus-1 gb-corpus-2 gb-corpus-3 gb-corpus-gdb gb-cdev z80-sst z80-zexdoc generated workflows runtime-charter runtime-tests-default runtime-tests-pages16 runtime-tests-bits36 release-guard)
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
  jobs+=(mac-cross-n64-macos-x64 mac-cross-sms-macos-x64 mac-runtime-tests)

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
  # mac_clear_scratch: the test scratch every cache dir's target holds (test
  # programs, lifted projects and their builds) and every tree copy's work
  # folder (each mac job's CI_WORK, which mac-run.sh clears only when the same
  # job runs again) go before this run counts
  # the Mac's free space, so what an earlier run left (one whose mac jobs
  # refused to start too) never keeps this one out. It takes the mac lock the
  # mac phase holds for its whole length: no run's mac job is using it then.
  # The cargo builds stay.
  mac_clear_scratch() {
    local lock=${CI_MAC_LOCK:-$HOME/.cache/relift/mac.lock}
    mkdir -p "$(dirname "$lock")"
    (
      flock 7
      ssh -o BatchMode=yes "$CI_MAC" 'find "$HOME/relift-ci/cache" -mindepth 3 -maxdepth 3 -path "*/target/tmp" -prune -exec rm -rf {} + 2>/dev/null; find "$HOME/relift-ci" -mindepth 2 -maxdepth 2 -name work -type d -prune -exec rm -rf {} + 2>/dev/null; true'
    ) 7>"$lock"
  }
  mac_dir="relift-ci/$(basename "$ROOT")-$(printf %s "$ROOT" | sha256sum | cut -c1-8)"
  mac_skip=
  mac_refuse=
  mac_cap=1
  if [ -z "$has_mac" ]; then
    :
  elif [ -z "$CI_MAC" ]; then
    mac_skip="CI_MAC is empty"
  elif ! ssh -o BatchMode=yes -o ConnectTimeout=8 "$CI_MAC" true 2>/dev/null; then
    mac_skip="ssh $CI_MAC is unreachable"
  elif ! mac_clear_scratch; then
    mac_skip="could not clear the test scratch on $CI_MAC"
  elif mac_free=$(ssh -o BatchMode=yes "$CI_MAC" 'df -Pk "$HOME" | awk "NR==2 {print \$4}"; du -sk "$HOME/relift-ci/cache" 2>/dev/null | cut -f1' |
    awk -v budget="${CI_MAC_CACHE_GB:-8}" 'NR==1 {free=$1} NR==2 {over=$1 - budget * 1048576} END {if (over > 0) free += over; print int(free / 1048576)}') &&
    [ "${mac_free:-0}" -lt "${CI_MAC_MIN_FREE_GB:-20}" ]; then
    mac_refuse="$CI_MAC has ${mac_free:-0} GB free, under CI_MAC_MIN_FREE_GB=${CI_MAC_MIN_FREE_GB:-20}: not starting"
  elif ! ssh -o BatchMode=yes "$CI_MAC" "mkdir -p $mac_dir/src" || ! git ls-files -z | rsync -a --from0 --files-from=- "$ROOT/" "$CI_MAC:$mac_dir/src/"; then
    mac_skip="could not copy the tree to $CI_MAC"
  fi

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
    read -r cpus mem < <(ssh -o BatchMode=yes "$CI_MAC" 'sysctl -n hw.ncpu hw.memsize' | tr '\n' ' ')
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
      lint | tests-x86 | tests-gb-devices | tests-gpu-xlate | tests-gpu-flipperc | tests-gpuapi | tests-relift | mesh-kat | windows-lavapipe | windows-corpus | nds-timing-sdk | ps4 | docs | gb-cdev | z80-sst | z80-zexdoc | generated | workflows | appimage) wf=ci.yaml:$1 ;;
      mac-runtime-tests) wf=runtime.yaml:c-tests ;;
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
      grep -azq "^RELIFT_CI_JOB=$1\$" "$e" 2>/dev/null && kill -KILL "$p" 2>/dev/null
    done
    return 0
  }

  # stop_all CODE: on TERM, INT or HUP, stop every job's process group (a
  # job runs in a group of its own, with its mac ssh session), the per-job
  # watchers and the holder of the mac lock, then exit with CODE.
  stop_all() {
    trap - TERM INT HUP
    set +e
    local f g
    for f in "$logs"/*.pgid; do
      [ -f "$f" ] && g=$(cat "$f") && kill -TERM -- "-$g" 2>/dev/null
    done
    kill -TERM "${subs[@]}" $mac_holder 2>/dev/null
    sleep 2
    for f in "$logs"/*.pgid; do
      [ -f "$f" ] && g=$(cat "$f") && kill -KILL -- "-$g" 2>/dev/null
    done
    kill -KILL "${subs[@]}" $mac_holder 2>/dev/null
    reap "$$-.*"
    rm -f "$logs"/*.pgid "$tokens" "$slots"
    exit "$1"
  }

  # on_mac JOB KIND CMD: run CMD on the mac in the copied tree (see
  # mac-run.sh), with the target cache of what KIND builds.
  mac_run=$mac_dir-$$-$(date +%s)
  # The macOS e2e jobs fail a test that cannot run instead of skipping it, as the workflow's
  # RELIFT_CI=1 does for those jobs: without it a missing tool turns the job into a 1 second pass.
  on_mac() {
    local mac_ci=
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
      mac-*)
        [ -z "$mac_skip" ] || { echo "$mac_skip"; return 77; }
        [ -z "$mac_refuse" ] || { echo "$mac_refuse"; return 1; }
        case $1 in
          mac-runtime-tests) on_mac "$1" runtime "scripts/ci/runtime-tests.sh" ;;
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
          mac-release-*) on_mac "$1" "release-${1#mac-release-}" "cargo build --release --locked -p relift --target ${1#mac-release-}" ;;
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

  [ -z "$has_mac" ] || [ -n "$mac_skip" ] || mac_cap=${CI_MAC_JOBS:-$(mac_default_cap)}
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
  if [ -n "$has_mac" ] && [ -z "$mac_skip" ]; then
    mac_total=0
    for j in "${jobs[@]}"; do
      case $j in mac-*) mac_total=$((mac_total + 1)) ;; esac
    done
    (
      mkdir -p "$(dirname "$mac_lock")"
      exec 7>"$mac_lock"
      flock 7
      for ((i = 0; i < mac_cap; i++)); do echo >&8; done
      while kill -0 "$$" 2>/dev/null && [ "$(find "$logs" -name 'mac-*.status' | wc -l)" -lt "$mac_total" ]; do
        sleep 1
      done
      # Every mac job of this run has ended and the lock keeps the next run
      # out: the test scratch the jobs left in the cache's target dirs (test
      # programs, lifted projects and their builds; 6 GB after one run) goes,
      # as on a runner, and so does this run's copy of the tree. The cargo
      # builds stay. A copy that is still there afterwards is reported.
      left=$(ssh -o BatchMode=yes "$CI_MAC" 'find "$HOME/relift-ci/cache" -mindepth 3 -maxdepth 3 -path "*/target/tmp" -prune -exec rm -rf {} + 2>/dev/null; find "$HOME/relift-ci" -mindepth 2 -maxdepth 2 -name work -type d -prune -exec rm -rf {} + 2>/dev/null; '"rm -rf \"\$HOME/$mac_dir\"; [ -e \"\$HOME/$mac_dir\" ] && echo left || echo gone") || left=unreachable
      echo "$CI_MAC:$mac_dir after the mac jobs: $left" > "$logs/mac-scratch.log"
      [ "$left" = gone ] || echo "all.sh: $CI_MAC:$mac_dir was not removed ($left)" >&2
    ) &
    mac_holder=$!
  fi

  for j in "${jobs[@]}"; do
    (
      queued=0
      held=
      slot=
      q=$(date +%s)
      if [ "${j#mac-}" != "$j" ]; then
        if [ -z "$mac_skip" ]; then
          read -r -u 8
          held=1
        fi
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
    ) &
    subs+=("$!")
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
