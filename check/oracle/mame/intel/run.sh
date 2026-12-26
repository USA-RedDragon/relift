set -eu
root=$PWD
hostname
for p in sdl2 SDL2_ttf alsa fontconfig x11; do pkg-config --exists $p && echo "have $p" || { echo "missing $p"; miss=1; }; done
[ -z "${miss:-}" ] || exit 3
mkdir -p results/intel work/cfg work/nvram
cache="$HOME/.cache/relift-mame-intel"
if [ -x "$cache/inteloracle" ]; then
  echo "using cached $cache/inteloracle"
  bin="$cache/inteloracle"
else
  cd mame-src
  make -j8 SOURCES=src/mame/pc/ibmpc.cpp,src/mame/pacific/mrflea.cpp SUBTARGET=inteloracle REGENIE=1 NOWERROR=1 OSD=sdl NO_USE_PORTAUDIO=1 NO_USE_PIPEWIRE=1 USE_QTDEBUG=0 TOOLS=0 SYMBOLS=0 OPTIMIZE=2 > "$root/results/intel/build.log" 2>&1 || { tail -40 "$root/results/intel/build.log"; exit 1; }
  cd "$root"
  mkdir -p "$cache"
  cp mame-src/inteloracle "$cache/inteloracle"
  bin=mame-src/inteloracle
fi
ls -la "$bin"
for m in ibm5160 mrflea; do
  "$bin" -listroms $m -rompath work/roms > work/listroms-$m.txt 2>&1 || true
  python3 -I - "$m" <<'EOF'
import os, re, sys
machine = sys.argv[1]
cur = None
count = 0
for line in open(f"work/listroms-{machine}.txt", errors="replace"):
    m = re.match(r'ROMs required for (?:driver|device) "([^"]+)"', line)
    if m:
        cur = m.group(1)
        continue
    m = re.match(r'^(\S.*?)\s+(\d+)\s+(?:CRC|NO GOOD|BAD)', line)
    if m and cur:
        dirs = [cur]
        if cur == "ibm5160":
            dirs.append("ibm5150")
        for d in dirs:
            os.makedirs(f"work/roms/{d}", exist_ok=True)
            with open(f"work/roms/{d}/{m.group(1)}", "wb") as f:
                f.write(bytes(int(m.group(2))))
        count += 1
print(machine, "zero roms", count)
EOF
done
python3 -I oracle/intel/gen_scenarios.py xt > work/scenario-xt.txt
python3 -I oracle/intel/gen_scenarios.py ppi > work/scenario-ppi.txt
python3 -I oracle/intel/gen_scenarios.py probe > work/scenario-probe.txt
python3 -I oracle/intel/gen_scenarios.py irq > work/scenario-irq.txt
cp work/scenario-xt.txt work/scenario-ppi.txt work/scenario-irq.txt results/intel/
run() {
  ORACLE_KIND="$1" ORACLE_SCENARIO="work/scenario-$1.txt" ORACLE_OUT="results/intel/$1.txt" SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
    timeout 900 "$bin" "$2" -rompath work/roms -autoboot_script oracle/intel/intel_oracle.lua -video none -sound none \
    -nothrottle -skip_gameinfo -nomouse -cfg_directory work/cfg -nvram_directory work/nvram \
    -homepath work -noreadconfig > "results/intel/$1.log" 2>&1 || echo "mame rc=$? for $1"
  echo "== $1"; grep '^#' "results/intel/$1.txt" | head -40 || true; wc -l "results/intel/$1.txt" || true; tail -8 "results/intel/$1.log"
}
run xt ibm5160
run irq ibm5160
run probe ibm5160
run ppi mrflea
cp work/listroms-ibm5160.txt work/listroms-mrflea.txt results/intel/
rm -rf work mame-src/build
