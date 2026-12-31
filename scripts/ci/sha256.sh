ci_sha256() {
  if command -v sha256sum >/dev/null; then
    sha256sum "$@"
  elif command -v shasum >/dev/null; then
    shasum -a 256 "$@"
  else
    echo 'SHA-256 requires sha256sum or shasum' >&2
    return 127
  fi
}
