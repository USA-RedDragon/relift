set -euo pipefail
. "$(dirname "$0")/lib.sh"
dir=${1:?profiler directory required}
mkdir -p "$dir"
pin=scripts/ci/native-tool-pins.json
url=$(jq -er '.profdata.hosts["linux-x64"].url' "$pin")
sum=$(jq -er '.profdata.hosts["linux-x64"].sha256' "$pin")
fetch "$url" "$sum" "$CI_WORK/llvm-$sum.tar.xz"
python3 -I scripts/ci/release_manifest.py pack-profdata "$CI_WORK/llvm-$sum.tar.xz" "$dir"
tar -xzf "$dir/profdata-linux-x64.tar.gz" -C "$dir"
test -s "$dir/libclang_rt.profile.a"
"$dir/llvm-profdata" --version
