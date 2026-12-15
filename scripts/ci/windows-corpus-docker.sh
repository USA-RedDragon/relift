#!/usr/bin/env bash
# Run one of the Windows corpus jobs the way a hosted runner does, in a clean
# Ubuntu 24.04 container (the runner's wine, Mesa and glibc, not this host's),
# with the same dependency and job scripts as the workflow.
#   lavapipe  windows-lavapipe: build the pinned lavapipe into CI_WORK
#   corpus    windows-corpus: lift and run every program; needs RELIFT (the
#             relift binary the cross job builds, as an artifact there; a
#             path under $ROOT) and the lavapipe build in CI_WORK
# The container's home and CI_WORK are WINDOWS_CORPUS_HOME (default
# $CI_WORK/windows-corpus-home): a new folder is a cold run, lavapipe's folder
# plus relift is what the corpus job gets from its artifacts.
#   all       both, one after the other (all.sh runs the corpus job so)
# PART/PARTS (such as 1/2) as the second argument runs only that part of the corpus, as the workflow's matrix does.
# Usage: [RELIFT=path] [WINDOWS_CORPUS_HOME=dir] windows-corpus-docker.sh lavapipe|corpus|all [PART/PARTS]
. "$(dirname "$0")/lib.sh"

stage=${1:?usage: windows-corpus-docker.sh lavapipe|corpus|all [PART/PARTS]}
part=${2:-}
case $stage in lavapipe | corpus | all) ;; *) echo "windows-corpus-docker: unknown stage $stage" >&2; exit 2 ;; esac
docker info >/dev/null 2>&1 || { echo "windows-corpus-docker: docker is not available" >&2; exit 1; }
image=ubuntu:24.04
docker pull -q "$image" >/dev/null
home=${WINDOWS_CORPUS_HOME:-$CI_WORK/windows-corpus-home}
# Each matrix part replaces Zig and the Wine prefix, and apt locks its
# archive directory. Give each its own runner home, not just its own prefix.
if [ -n "$part" ]; then
  [[ $part =~ ^[0-9]+/[0-9]+$ ]] || { echo "invalid corpus part: $part" >&2; exit 2; }
  shared=$home/work
  home=${home%/}-part-${part//\//-}
  # Copy the completed lavapipe artifact at its original container path.
  # A cold shard builds its own if windows-lavapipe hasn't finished yet.
  lvp=$(CI_WORK="$shared" lavapipe_dir)
  dest=$home/work/${lvp##*/}
  if [ -s "$lvp/lvp_icd.json" ] && [ ! -f "$dest/lvp_icd.json" ]; then
    mkdir -p "$dest"
    cp -a "$lvp/lib" "$dest/"
    cp "$lvp/lvp_icd.json" "$dest/"
  fi
fi
mkdir -p "$home"
# Without RELIFT the cross image builds it here, outside the container (as
# the cross job does in the workflow).
if [ "$stage" != lavapipe ] && [ -z "${RELIFT:-}" ]; then
  "$ROOT/scripts/ci/cross-image.sh" x86_64-unknown-linux-gnu
  RELIFT="$ROOT/target/cross/x86_64-unknown-linux-gnu/x86_64-unknown-linux-gnu/release/relift"
fi
relift_in=
if [ -n "${RELIFT:-}" ]; then
  case $RELIFT in "$ROOT"/*) relift_in=/project/${RELIFT#"$ROOT"/} ;; *) echo "windows-corpus-docker: RELIFT must be under $ROOT" >&2; exit 2 ;; esac
fi
export UID_GID="$(id -u):$(id -g)" STAGE=$stage RELIFT_IN=$relift_in PART=$part
# A git worktree's .git file names the main repository's folder: mount it
# where the file says, so git works in the container.
gitdir=$(cd "$ROOT" && git rev-parse --path-format=absolute --git-common-dir)
exec docker run --rm "${DOCKER_CPUS[@]}" --shm-size 1g \
  -v "$ROOT:/project" -v "$gitdir:$gitdir:ro" -v "$home:/home/runner" -w /project \
  -e UID_GID -e STAGE -e RELIFT_IN -e PART -e CI_WORK=/home/runner/work \
  "$image" bash -euo pipefail -c '
    export DEBIAN_FRONTEND=noninteractive
    apt-get update -qq
    apt-get install -y -qq --no-install-recommends sudo curl ca-certificates git build-essential python3 >/dev/null
    userdel -r ubuntu 2>/dev/null || true
    useradd -u "${UID_GID%:*}" -o -M -d /home/runner -s /bin/bash runner
    echo "runner ALL=(ALL) NOPASSWD:ALL" >/etc/sudoers.d/runner
    exec sudo -u runner -H env HOME=/home/runner CI_WORK="$CI_WORK" STAGE="$STAGE" RELIFT_IN="$RELIFT_IN" PART="$PART" bash -euo pipefail -c "
      git config --global --add safe.directory /project
      cd /project
      # A corpus run in a work dir without the lavapipe build (no windows-lavapipe run before it) builds it.
      if [ \$STAGE != corpus ] || [ ! -f \"\$(. scripts/ci/lib.sh; lavapipe_dir)/lvp_icd.json\" ]; then
        scripts/ci/windows-corpus-deps.sh lavapipe
        scripts/ci/windows-lavapipe.sh
      fi
      if [ \$STAGE != lavapipe ]; then
        scripts/ci/windows-corpus-deps.sh corpus
        scripts/ci/install-zig.sh
        export PATH=\$CI_WORK/zig-x86_64-linux-\$(. scripts/ci/lib.sh; echo \$ZIG_VERSION):\$PATH
        RELIFT=\$RELIFT_IN scripts/ci/windows-corpus.sh \$PART
      fi
    "
  '
