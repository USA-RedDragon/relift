set -euo pipefail
build() {
  cargo build --locked -p relift --config 'profile.dev.package."*".opt-level=0'
  test -x target/debug/relift
}
case ${1:-build} in
  build) build ;;
  pack)
    mkdir "$RUNNER_TEMP/cross-host"
    cp target/debug/relift "$RUNNER_TEMP/cross-host/"
    identity=$(bash scripts/ci/dev-stage.sh identity)
    CI_BUNDLE_WORKSPACE="$identity" bash scripts/ci/ci-bundle.sh pack "$RUNNER_TEMP/cross-host" relift
    ;;
  restore)
    if identity=$(bash scripts/ci/dev-stage.sh identity) &&
      CI_BUNDLE_WORKSPACE="$identity" bash scripts/ci/ci-bundle.sh unpack "$RUNNER_TEMP/cross-host" relift; then
      mkdir -p target/debug
      cp "$RUNNER_TEMP/cross-host/relift" target/debug/relift
      echo 'Reusing the verified cross host CLI'
    else
      echo 'No matching cross host CLI; building normally'
      build
    fi
    ;;
  *) exit 2 ;;
esac
