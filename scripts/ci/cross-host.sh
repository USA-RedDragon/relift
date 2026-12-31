. "$(dirname "$0")/lib.sh"
cargo build --locked -p relift --config 'profile.dev.package."*".opt-level=0'
test -x target/debug/relift
