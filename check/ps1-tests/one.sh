#!/bin/sh
# one.sh NAME: builds lift/NAME with the runtime and runs it (see run.sh).
n=$1
RT=$PWD/runtime; B=$PWD/rtb
INC="-I$RT/core/include -I$RT/core -I$RT/cpus/r3000a/include -I$RT/cpus/r3000a -I$RT/guests/ps1 -I$RT/guests/ps1/run -I$RT/guests/ps1/run/include"
L="$B/librelift_core.a $B/librelift_ps1_run.a $B/librelift_ps1.a $B/librelift_r3000a.a"
LD=$(cat ldlibs.txt)
for f in lift/$n/*.c; do
    o=obj/$n.$(basename "$f").o
    [ "$o" -nt "$f" ] || clang -std=c11 -O1 -D_GNU_SOURCE -Wno-unused-label $INC -Ilift/$n -c "$f" -o "$o" || { echo "build failed: $n" > out/$n.err; exit 0; }
done
clang obj/harness.o obj/$n.*.o $L $L $LD -lpthread -lm -ldl -o bin/$n || { echo "link failed: $n" > out/$n.err; exit 0; }
RELIFT_PS1_FRAME_LIMIT=$FRAMES RELIFT_PS1_TIME_LIMIT=$WALL RELIFT_PS1_VRAM_OUT=out/$n.vram \
    timeout $((WALL + 20)) bin/$n lift/$n/prog.exe $DISC > out/$n.out 2> out/$n.err < /dev/null
echo "exit $?" >> out/$n.err
