#!/usr/bin/env bash
# Run the Windows corpus job the way a hosted runner does, in a clean Ubuntu
# 24.04 container (the runner's wine, Mesa and glibc, not this host's): the
# same dependency script, toolchain and job script as the workflow. The
# container's home, cargo target and work folder live in CI_WORK between
# runs, like the caches of the workflow.
# Usage: windows-corpus-docker.sh
. "$(dirname "$0")/lib.sh"

docker info >/dev/null 2>&1 || { echo "windows-corpus-docker: docker is not available" >&2; exit 1; }
image=ubuntu:24.04
docker pull -q "$image" >/dev/null
home="$CI_WORK/windows-corpus-home"
mkdir -p "$home"
export UID_GID="$(id -u):$(id -g)"
# A git worktree's .git file names the main repository's folder: mount it
# where the file says, so git works in the container.
gitdir=$(cd "$ROOT" && git rev-parse --path-format=absolute --git-common-dir)
exec docker run --rm "${DOCKER_CPUS[@]}" --shm-size 1g \
  -v "$ROOT:/project" -v "$gitdir:$gitdir:ro" -v "$home:/home/runner" -w /project -e UID_GID \
  -e CI_WORK=/home/runner/work -e CARGO_TARGET_DIR=/home/runner/target \
  "$image" bash -euo pipefail -c '
    export DEBIAN_FRONTEND=noninteractive
    apt-get update -qq
    apt-get install -y -qq --no-install-recommends sudo curl ca-certificates git build-essential python3 >/dev/null
    userdel -r ubuntu 2>/dev/null || true
    useradd -u "${UID_GID%:*}" -o -M -d /home/runner -s /bin/bash runner
    echo "runner ALL=(ALL) NOPASSWD:ALL" >/etc/sudoers.d/runner
    exec sudo -u runner -H env HOME=/home/runner CI_WORK="$CI_WORK" CARGO_TARGET_DIR="$CARGO_TARGET_DIR" bash -euo pipefail -c "
      git config --global --add safe.directory /project
      if ! command -v rustup >/dev/null && [ ! -x \$HOME/.cargo/bin/rustup ]; then
        curl -fsSL --retry 3 https://sh.rustup.rs | sh -s -- -y --profile minimal --default-toolchain none >/dev/null
      fi
      export PATH=\$HOME/.cargo/bin:\$PATH
      cd /project
      rustup toolchain install
      scripts/ci/windows-corpus-deps.sh
      scripts/ci/install-zig.sh
      export PATH=\$CI_WORK/zig-x86_64-linux-\$(. scripts/ci/lib.sh; echo \$ZIG_VERSION):\$PATH
      scripts/ci/windows-corpus.sh
    "
  '
