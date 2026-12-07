# go.sh V: import, build, run the built game twice on a blank save; keep the saves after each
v=$1; cd $PWD
rm -f relift.toml sv$v.sav
./relift import sv$v.nds >/dev/null
./relift build --dev --runtime-dir $PWD/runtime > build.log 2>&1; tail -2 build.log
B=$(sed -n 's/^ *output: //p' build.log)
case $v in FL) n=262144;; *) n=8192;; esac
head -c $n /dev/zero | tr '\0' '\377' > sv$v.sav
for r in 1 2; do $B --headless --max-ticks 400000000 --save $PWD/sv$v.sav 2>&1 | tee run$r.raw | grep -a -E '^(status|first|second|head|data|wrap|wrap2|cross|prot|unprot|chip|done)' > l_$v.$r.out; cp sv$v.sav l_$v.$r.sav; done
