corpus_run() (
    tmp=$(mktemp -d /tmp/relift-corpus.XXXXXXXX) || exit 125
    trap 'rm -rf -- "$tmp"' EXIT
    trap 'exit 129' HUP
    trap 'exit 130' INT
    trap 'exit 143' TERM
    if [ "$(printf '%s/sock' "$tmp" | wc -c)" -ge 108 ]; then
        printf 'corpus: pathname too long for a UNIX socket: %s/sock\n' "$tmp" >&2
        exit 125
    fi
    cd "$tmp" || exit 125
    TMPDIR=$tmp "$@"
)
