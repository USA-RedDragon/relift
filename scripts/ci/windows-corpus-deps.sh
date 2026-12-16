#!/usr/bin/env bash
# The Ubuntu packages of the two Windows corpus jobs. With "lavapipe": what
# the pinned lavapipe build needs (see lavapipe_icd in lib.sh). With
# "corpus": the Vulkan loader, the runtime libraries of the lavapipe build (LLVM 18 shared), a virtual X display with Mesa's software
# OpenGL for Wine's wined3d, and the pinned WineHQ wine-stable. Ubuntu
# 24.04's own wine 9.0 is not enough: its vkd3d fails an assertion compiling
# the corpus's HLSL, and its exception dispatch hands a __except handler a
# wrong code (the seh program differs from Windows even natively). The .deb
# files live in ~/.cache/apt-debs (APT_DEBS), which the workflow caches.
# "offline" installs that complete set without contacting either repository.
# Usage: windows-corpus-deps.sh lavapipe|corpus|offline
. "$(dirname "$0")/lib.sh"

debs="${APT_DEBS:-$HOME/.cache/apt-debs}"
launcher="$debs/wine-stable_${WINEHQ_VERSION}_amd64.deb"

# The launcher depends on a 32-bit twin apt cannot satisfy here. Unpack it
# separately, after apt has installed wine-stable-amd64 and its dependencies.
install_launcher() {
  sudo dpkg -x "$launcher" /
  /opt/wine-stable/bin/wine --version
}

case ${1:-} in
  lavapipe)
    "$ROOT/scripts/ci/apt-install.sh" llvm-dev ninja-build bison flex glslang-tools \
      python3-mako python3-yaml python3-packaging zlib1g-dev libexpat1-dev libzstd-dev libdrm-dev \
      pkg-config libvulkan-dev cmake patch xz-utils
    exit 0
    ;;
  offline)
    packages=()
    for file in "$debs"/*.deb; do
      [ "$file" = "$launcher" ] || packages+=("$file")
    done
    # Let apt order pre-dependencies. --no-download also disables local
    # file acquisition, so give it an empty source list instead.
    mkdir -p "$CI_WORK/no-sources"
    touch "$CI_WORK/no-sources/empty.list"
    sudo apt-get -o Dir::Etc::sourcelist="$CI_WORK/no-sources/empty.list" \
      -o Dir::Etc::sourceparts="$CI_WORK/no-sources" install --no-install-recommends -y "${packages[@]}"
    install_launcher
    exit 0
    ;;
  corpus) ;;
  *) echo "usage: windows-corpus-deps.sh lavapipe|corpus|offline" >&2; exit 2 ;;
esac

"$ROOT/scripts/ci/apt-install.sh" curl ca-certificates gnupg libvulkan1 ninja-build libllvm18 libdrm2 libexpat1 libzstd1 zlib1g \
  xvfb xauth libgl1 libgl1-mesa-dri libglx-mesa0 libegl1 libx11-6 libxext6 libxcomposite1 libxcursor1 \
  libxrandr2 libxi6 libxfixes3 libxinerama1 libxrender1 libunwind8

# WineHQ's apt repository, its signing key checked against a pinned hash.
key="$CI_WORK/winehq.key"
fetch "https://dl.winehq.org/wine-builds/winehq.key" "$WINEHQ_KEY_SHA256" "$key"
gpg --dearmor <"$key" | sudo tee /usr/share/keyrings/winehq.gpg >/dev/null
echo "deb [signed-by=/usr/share/keyrings/winehq.gpg arch=amd64] https://dl.winehq.org/wine-builds/ubuntu/ $(. /etc/os-release && echo "$VERSION_CODENAME") main" |
  sudo tee /etc/apt/sources.list.d/winehq.list >/dev/null
"$ROOT/scripts/ci/apt-install.sh" "wine-stable-amd64=$WINEHQ_VERSION"
if [ ! -f "$launcher" ]; then
  ci_apt_sources
  (cd "$debs" && apt-get "${APT_SOURCE_OPTS[@]}" download "wine-stable=$WINEHQ_VERSION")
fi
install_launcher
