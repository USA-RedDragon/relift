#!/usr/bin/env bash
# ci_apt_sources must hand apt only Ubuntu's sources and relift's WineHQ one,
# whatever third-party lists (here Microsoft's) the runner image ships, and
# must leave the runner's own files alone.
. "$(dirname "$0")/lib.sh"
work=$(mktemp -d "$CI_WORK/apt-sources-test.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
etc=$work/etc/apt
mkdir -p "$etc/sources.list.d"
echo 'Types: deb' >"$etc/sources.list.d/ubuntu.sources"
echo 'deb https://dl.winehq.org/wine-builds/ubuntu/ noble main' >"$etc/sources.list.d/winehq.list"
echo 'deb [arch=amd64] https://packages.microsoft.com/ubuntu/24.04/prod noble main' >"$etc/sources.list.d/microsoft-prod.list"
echo 'deb https://ppa.example/other noble main' >"$etc/sources.list.d/other-ppa.list"
echo 'deb https://packages.microsoft.com/repos/azure-cli noble main' >"$etc/sources.list"
before=$(find "$etc" -type f | sort | xargs sha256sum)

ci_apt_sources "$etc" "$work/out"

[ "${APT_SOURCE_OPTS[0]}" = -o ] && [ "${APT_SOURCE_OPTS[2]}" = -o ] || { echo 'options are not -o pairs' >&2; exit 1; }
[ "${APT_SOURCE_OPTS[1]}" = "Dir::Etc::sourcelist=$work/out/sources.list" ] || { echo "bad sourcelist: ${APT_SOURCE_OPTS[1]}" >&2; exit 1; }
[ "${APT_SOURCE_OPTS[3]}" = "Dir::Etc::sourceparts=$work/out/sources.list.d" ] || { echo "bad sourceparts: ${APT_SOURCE_OPTS[3]}" >&2; exit 1; }
[ "${#APT_SOURCE_OPTS[@]}" -eq 4 ] || { echo 'unexpected extra options' >&2; exit 1; }
[ "$(ls "$work/out/sources.list.d")" = $'ubuntu.sources\nwinehq.list' ] || { echo "wrong sources kept: $(ls "$work/out/sources.list.d")" >&2; exit 1; }
[ ! -s "$work/out/sources.list" ] || { echo 'main sources.list not empty' >&2; exit 1; }
! grep -rq microsoft "$work/out" || { echo 'microsoft source leaked' >&2; exit 1; }
[ "$before" = "$(find "$etc" -type f | sort | xargs sha256sum)" ] || { echo 'runner files changed' >&2; exit 1; }

# Without winehq.list (the first apt-install of a job) only Ubuntu remains.
rm "$etc/sources.list.d/winehq.list"
ci_apt_sources "$etc" "$work/out"
[ "$(ls "$work/out/sources.list.d")" = ubuntu.sources ] || { echo 'ubuntu.sources alone expected' >&2; exit 1; }
echo ok
