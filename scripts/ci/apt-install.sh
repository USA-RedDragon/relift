#!/usr/bin/env bash
# Install Ubuntu packages on a hosted runner with their .deb files kept in
# APT_DEBS (default ~/.cache/apt-debs), so that a CI cache of that folder
# saves the download when an Ubuntu mirror is slow; apt fetches only the
# packages that the folder does not hold at the version it picks.
# Only Ubuntu's sources and relift's own WineHQ one are read (ci_apt_sources in
# lib.sh), never the third-party lists the runner image ships.
# Usage: apt-install.sh PACKAGE...
. "$(dirname "$0")/lib.sh"
debs="${APT_DEBS:-$HOME/.cache/apt-debs}"
mkdir -p "$debs/partial"
ci_apt_sources
sudo apt-get "${APT_SOURCE_OPTS[@]}" update
sudo apt-get "${APT_SOURCE_OPTS[@]}" install --no-install-recommends -y -o "Dir::Cache::archives=$debs" "$@"
sudo chown -R "$(id -u):$(id -g)" "$debs"
