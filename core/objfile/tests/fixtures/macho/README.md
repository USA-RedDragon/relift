# Mach-O fixtures

`hello` is `hello.c` built on a Mac (macOS 26.4.1, Apple clang) with
`clang -O2 -arch arm64 -arch x86_64 -o hello hello.c`: a fat file with an
x86_64 and an arm64 slice. The facts `tests/macho.rs` checks were read with
`dyld_info -fixups -function_starts -exports`, `nm` and `otool -l` on the Mac.
