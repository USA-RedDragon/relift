#!/bin/sh
set -eu
cd "$(dirname "$0")/../../.."
: "${GL_TEST_DIR:?set GL_TEST_DIR to a private build directory}"
W=guests/wasm
${CC:-cc} -std=gnu11 -O1 -Wall -Wextra -Werror -I"$W" "$W/tests/test_webgl.c" "$W/webgl.c" "$W/value.c" \
    -lm -lEGL -lGLESv2 -o "$GL_TEST_DIR/test_webgl"
EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=1 ${GL_RUNNER:-env} "$GL_TEST_DIR/test_webgl"
