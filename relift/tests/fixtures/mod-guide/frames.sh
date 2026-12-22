set -eu
export RELIFT_AUDIO=null
exe=$1
"$exe" --headless --no-save --no-audio --frames 12 --relift-set mod.grid=false --png off.png
"$exe" --headless --no-save --no-audio --frames 12 --relift-set mod.grid=true --png on.png
