#!/bin/sh
# Mutation controls for the 750's supervisor instructions: each mutation
# changes one rule of sail/system.sail (or power.sail) where the behaviour
# is Dolphin's, regenerates, and runs the tests that check that rule; every
# mutation must make them fail. The tree is restored after each one and
# checked at the end.
#
#   cpus/ppc/gen/mutate.sh SAIL_LIB
#
# Run from the repository root, like regen.sh (and through build-slot.sh).
set -u
if [ $# -ne 1 ]; then
    echo "usage: cpus/ppc/gen/mutate.sh SAIL_LIB" >&2
    exit 2
fi
lib=$1
set -- cpus/ppc/sail/system.sail cpus/ppc/sail/power.sail \
    cpus/ppc/src/lift/generated.rs cpus/ppc/src/decode/generated.rs
save=$(mktemp -d "${CARGO_TARGET_DIR:-target}/mutate.XXXXXX")
for f in "$@"; do cp "$f" "$save/$(echo "$f" | tr / _)"; done
sums=$(md5sum "$@")
restore() {
    for f in "$@"; do cp "$save/$(echo "$f" | tr / _)" "$f" || exit 3; done
}
trap 'restore "$@"; rm -rf "$save"' EXIT

# name|file|sed expression|test name filter
mutations='rfi mask 0x87C0FF73 (the manual)|cpus/ppc/sail/system.sail|s/let mask : bits(32) = 0x87C0FFFF/let mask : bits(32) = 0x87C0FF73/|rfi_
rfi keeps POW|cpus/ppc/sail/system.sail|s/MSR = and_vec(m, 0xFFFBFFFF)/MSR = m/|rfi_
rfi keeps the low bits of SRR0|cpus/ppc/sail/system.sail|s/and_vec(rSPR(0), 0xFFFFFFFC)/rSPR(0)/|rfi_
PVR of Gekko on every profile|cpus/ppc/sail/system.sail|s/then Pvr$/then 0x00083214/|spr_quirks
750CL SPRs on the Power Mac|cpus/ppc/sail/system.sail|s/if Paired == 0b0 \& PairedSpr(n)/if Paired == 0b1 \& PairedSpr(n)/|spr_quirks
HID1 takes the whole write|cpus/ppc/sail/system.sail|s/wSPR(56, and_vec(v, 0xF8000000))/wSPR(56, v)/|spr_quirks
HID0 keeps ICFI|cpus/ppc/sail/system.sail|s/wSPR(55, and_vec(v, 0xFFFFF7FF))/wSPR(55, v)/|spr_quirks
IABR reads back bit 0|cpus/ppc/sail/system.sail|s/and_vec(rSPR(57), 0xFFFFFFFE)/rSPR(57)/|spr_quirks
HID2 loses DMAQL|cpus/ppc/sail/power.sail|s/and_vec(HID2, 0x0F000000)/zeros(32)/|spr_quirks
dcbz_l needs no LCE|cpus/ppc/sail/system.sail|s/if HID2\[28\] == bitzero then Illegal();//|dcbz_l
dcbz_l zeroes 16 bytes|cpus/ppc/sail/system.sail|s/foreach (k from 0 to 7)/foreach (k from 0 to 3)/|dcbz_l'

fail=0
echo "$mutations" > "$save/list"
while IFS='|' read -r name file expr filter; do
    restore "$@"
    before=$(md5sum "$file")
    sed -i "$expr" "$file"
    if [ "$(md5sum "$file")" = "$before" ]; then
        echo "MUTATION NOT APPLIED: $name"
        fail=1
        continue
    fi
    if ! sh cpus/ppc/gen/regen.sh "$lib" > "$save/regen.log" 2>&1; then
        echo "caught at generation: $name"
        continue
    fi
    if cargo test --locked -q -p relift-cpu-ppc --release --test supervisor "$filter" > "$save/test.log" 2>&1; then
        echo "NOT CAUGHT: $name"
        fail=1
    elif grep -q "test result: FAILED" "$save/test.log"; then
        echo "caught: $name"
    else
        echo "NO TEST RAN: $name"
        fail=1
    fi
done < "$save/list"
restore "$@"
if [ "$(md5sum "$@")" != "$sums" ]; then
    echo "THE TREE WAS NOT RESTORED"
    exit 3
fi
exit $fail
