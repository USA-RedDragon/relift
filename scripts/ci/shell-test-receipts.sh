relift_receipt_result_path=

relift_receipt_plan() {
  [[ -n ${RELIFT_TEST_RECEIPTS_DIR:-} ]] || return 0
  local suite=$1 root stem case_name i
  shift
  [[ -z $relift_receipt_result_path && $suite =~ ^[A-Za-z0-9_.-]+$ ]] || return 1
  for case_name in "$@"; do
    [[ $case_name =~ ^[A-Za-z0-9_.:-]+$ ]] || return 1
  done
  root=$(cd -- "$RELIFT_TEST_RECEIPTS_DIR" && pwd -P) || return 1
  for ((i=0; i<1024; i++)); do
    stem=$root/$suite.$BASHPID-$i
    if [[ -e $stem.plan || -L $stem.plan || -e $stem.result || -L $stem.result ]]; then
      continue
    fi
    if (set -C; if (( $# )); then printf '%s\n' "$@"; fi > "$stem.plan") 2>/dev/null; then
      (set -C; : > "$stem.result") || return 1
      relift_receipt_result_path=$stem.result
      (( $# )) || { printf '%s: no shell cases planned\n' "$suite" >&2; return 1; }
      return 0
    fi
    [[ -e $stem.plan || -L $stem.plan ]] || break
  done
  printf '%s: could not reserve a shell test receipt\n' "$suite" >&2
  return 1
}

relift_receipt_report() {
  [[ -n ${RELIFT_TEST_RECEIPTS_DIR:-} ]] || return 0
  local case_name=$1 status=$2 reason=${3:-}
  [[ -n $relift_receipt_result_path && $case_name =~ ^[A-Za-z0-9_.:-]+$ ]] || return 1
  case $status in
    pass|fail|error) ;;
    skip)
      if [[ ! $reason =~ [^[:space:]] || $reason == *$'\n'* || $reason == *$'\r'* ]]; then
        printf '%s: skip needs a reason\n' "$case_name" >&2
        return 1
      fi
      printf 'not run: %s: %s\n' "$case_name" "$reason" >&2
      ;;
    *) return 1 ;;
  esac
  printf '%s\t%s\n' "$case_name" "$status" >> "$relift_receipt_result_path"
}
