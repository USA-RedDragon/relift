#!/bin/sh
# Run from the checkout with an absolute path to relift and a scratch directory.
set -eu
corpus=$PWD/guests/linux/guest/corpus/x86_64_syscall
guest=$PWD/guests/linux/guest/corpus/x86_64_wasi
relift=${1:?path to relift}
mkdir -p "${2:?working directory}"
cd "$2"
zig cc -target x86_64-linux-musl -fno-stack-protector -O2 -c "$corpus/freestanding.c" -o program.o
zig cc -target x86_64-linux-musl -nostdlib -static program.o -o program
"$relift" import --cache-dir "$PWD/cache" ./program
"$relift" build --target wasm32-wasip1
wasmtime command.wasm > actual
sed -n '/^raw write$/p' "$corpus/expected.x86_64.stdout" > expected
test -s expected
diff -u expected actual

# Force a direct call even under optimization. The callee supplies the exit
# status, and only the continuation after RET can issue the exit syscall.
mkdir -p call-ret
cd call-ret
cat > probe.s <<'EOF'
.globl _start
_start:
    call foo
    mov $60, %eax
    syscall
foo:
    mov $37, %edi
    ret
EOF
zig cc -target x86_64-linux-musl -nostdlib -static probe.s -o probe
"$relift" import --cache-dir "$PWD/cache" ./probe
"$relift" build --target wasm32-wasip1
status=0
wasmtime command.wasm || status=$?
test "$status" -eq 37

cd ..
mkdir -p recursion
cd recursion
zig cc -target x86_64-linux-musl -fno-stack-protector -O1 -nostdlib -static "$guest/hello.c" -o program
"$relift" import --cache-dir "$PWD/cache" ./program
"$relift" build --target wasm32-wasip1
status=0
wasmtime command.wasm > actual || status=$?
test "$status" -eq 7
printf 'hello from a lifted Linux guest\nfib(20) = 6765\n' > expected
diff -u expected actual
