#!/bin/sh
set -eu
if [ $# -ne 1 ]; then
    echo "usage: gpus/amdgpu/gen/fetch-xml.sh DIR" >&2
    exit 2
fi
zip=AMD_GPU_MR_ISA_XML_2026_08_06.zip
sha=82404f1126761b7877595b622afa7e1f311f2f41e89a3abe9aaf8ad045c082e2
mkdir -p "$1"
if ! echo "$sha  $1/$zip" | sha256sum -c --quiet - >/dev/null 2>&1; then
    curl -fsSL -o "$1/$zip.part" "https://gpuopen.com/download/$zip"
    echo "$sha  $1/$zip.part" | sha256sum -c --quiet -
    mv "$1/$zip.part" "$1/$zip"
fi
echo "$1/$zip"
