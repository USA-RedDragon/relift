register M3 : bits(16)
register STT2 : bits(16)
register FC1 : bits(1)
register MIXP : bits(16)
register LC : bits(16)
register LOOP1COUNT : bits(16)
register LOOP2COUNT : bits(16)
register LOOP3COUNT : bits(16)
function Paged(page, off) = page @ off
function Offset(base, off) = add_bits(base, off)
val saturatedBus : bits(2) -> bits(64)
function saturatedBus(a) = {
    let x = ReadAcc(a);
    let y = satBus(x);
    FLAGS = FLAGS[15..7] @ or_vec(FLAGS[6..6], flagBit(neq_bits(x, y))) @ FLAGS[5..0];
    y
}
val readSlot : bits(6) -> bits(16)
function readSlot(r) = match r {
    0b000110 => R7,
    0b000111 => Y0,
    0b001000 => ReadAcc(0b10)[35..32] @ FLAGS[0..0] @ FLAGS[1..1] @ FLAGS[2..2] @ FLAGS[4..4] @ FLAGS[3..3] @ FLAGS[5..5] @ or_vec(FLAGS[6..6], FLAGS[7..7]) @ FLAGS[8..8] @ M3[9..8] @ IE @ M0[0..0],
    0b001001 => ReadAcc(0b11)[35..32] @ PS0 @ 0b00 @ PAGE,
    0b001010 => STT2[1..0] @ STT2[2..2] @ 0b0 @ FLAGS[10..9] @ M0[9..7] @ M3[10..10] @ M2[5..0],
    0b001011 => productValue(0b0)[31..16],
    0b001101 => SP,
    0b001110 => MODI @ STEPI,
    0b001111 => MODJ @ STEPJ,
    0b010000 => ReadAcc(0b00)[31..16], 0b010001 => ReadAcc(0b01)[31..16],
    0b010010 => ReadAcc(0b00)[15..0], 0b010011 => ReadAcc(0b01)[15..0],
    0b010100 => EXT0, 0b010101 => EXT1, 0b010110 => EXT2, 0b010111 => EXT3,
    0b011000 => ReadAcc(0b10)[15..0], 0b011001 => ReadAcc(0b11)[15..0],
    0b011010 => ReadAcc(0b10)[15..0], 0b011011 => ReadAcc(0b11)[15..0],
    0b011100 => ReadAcc(0b10)[31..16], 0b011101 => ReadAcc(0b11)[31..16],
    0b011110 => match STT2[14..12] { 0b100 => LOOP3COUNT, 0b011 => LOOP2COUNT, 0b010 => LOOP1COUNT, _ => LC },
    0b011111 => SV,
    0b100000 => 0x0 @ FC1 @ 0b000 @ FLAGS[0..0] @ FLAGS[1..1] @ FLAGS[2..2] @ FLAGS[4..4] @ FLAGS[3..3] @ FLAGS[5..5] @ FLAGS[7..6],
    0b100001 => PE1 @ PE0 @ 0b00 @ FLAGS[10..9] @ 0b00000 @ FLAGS[8..8] @ 0x0,
    0b100010 => STT2[15..12] @ 0x0 @ PCMHI @ 0b00 @ STT2[3..0],
    0b100100 => 0b0 @ PS1 @ 0b0 @ PS0 @ M0[9..0],
    0b100101 => M1[15..12] @ 0x0 @ PAGE,
    0b100110 => M2,
    0b100111 => M3[15..13] @ 0b0 @ M3[11..8] @ IE @ M3[6..0],
    0b101000 => R6,
    _ => ReadRn(r[2..0])
}
val writeSlot : (bits(6), bits(16)) -> unit
function writeSlot(r, v) = match r {
    0b000110 => R7 = v,
    0b000111 => Y0 = v,
    0b001000 => {
        M0 = M0[15..1] @ v[0..0]; IE = v[1..1]; M3 = M3[15..10] @ v[3..2] @ M3[7..0];
        FLAGS = FLAGS[15..9] @ v[4..4] @ v[5..5] @ v[5..5] @ v[6..6] @ v[8..8] @ v[7..7] @ v[9..9] @ v[10..10] @ v[11..11];
        WriteAcc(0b10, sign_extend(v[15..12] @ ReadAcc(0b10)[31..0], 64))
    },
    0b001001 => { PAGE = v[7..0]; PS0 = v[11..10]; WriteAcc(0b11, sign_extend(v[15..12] @ ReadAcc(0b11)[31..0], 64)) },
    0b001010 => { M2 = M2[15..6] @ v[5..0]; M3 = M3[15..11] @ v[6..6] @ M3[9..0]; M0 = M0[15..10] @ v[9..7] @ M0[6..0] },
    0b001011 => { P0 = v @ P0[15..0]; PE0 = v[15..15] },
    0b001101 => SP = v,
    0b001110 => { MODI = v[15..7]; STEPI = v[6..0] },
    0b001111 => { MODJ = v[15..7]; STEPJ = v[6..0] },
    0b010100 => EXT0 = v, 0b010101 => EXT1 = v, 0b010110 => EXT2 = v, 0b010111 => EXT3 = v,
    0b011110 => {
        let n = STT2[14..12];
        LC = if eq_bits(n[2..1], 0b00) then v else LC;
        LOOP1COUNT = if eq_bits(n, 0b010) then v else LOOP1COUNT;
        LOOP2COUNT = if eq_bits(n, 0b011) then v else LOOP2COUNT;
        LOOP3COUNT = if eq_bits(n, 0b100) then v else LOOP3COUNT
    },
    0b011111 => SV = v,
    0b100000 => { FLAGS = FLAGS[15..8] @ v[1..0] @ v[2..2] @ v[4..4] @ v[3..3] @ v[5..5] @ v[6..6] @ v[7..7]; FC1 = v[11..11] },
    0b100001 => { FLAGS = FLAGS[15..9] @ v[4..4] @ FLAGS[7..0]; PE0 = v[14..14]; PE1 = v[15..15] },
    0b100010 => { PCMHI = v[7..6]; STT2 = if eq_bits(v[15..15], 0b1) then STT2 & 0x0fff else STT2 },
    0b100100 => { M0 = M0[15..10] @ v[9..5] @ 0b001 @ v[1..0]; PS0 = v[11..10]; PS1 = v[14..13] },
    0b100101 => { PAGE = v[7..0]; M1 = v[15..12] @ M1[11..0] },
    0b100110 => M2 = v,
    0b100111 => { M3 = v[15..13] @ M3[12..12] @ v[11..8] @ M3[7..7] @ v[6..0]; IE = v[7..7] },
    0b101000 => R6 = v,
    0b010000 => WriteAcc(0b00, ReadAcc(0b00)[63..32] @ v @ ReadAcc(0b00)[15..0]),
    0b010001 => WriteAcc(0b01, ReadAcc(0b01)[63..32] @ v @ ReadAcc(0b01)[15..0]),
    0b010010 => WriteAcc(0b00, ReadAcc(0b00)[63..16] @ v),
    0b010011 => WriteAcc(0b01, ReadAcc(0b01)[63..16] @ v),
    0b011010 => WriteAcc(0b10, ReadAcc(0b10)[63..16] @ v),
    0b011011 => WriteAcc(0b11, ReadAcc(0b11)[63..16] @ v),
    0b011100 => WriteAcc(0b10, ReadAcc(0b10)[63..32] @ v @ ReadAcc(0b10)[15..0]),
    0b011101 => WriteAcc(0b11, ReadAcc(0b11)[63..32] @ v @ ReadAcc(0b11)[15..0]),
    _ => WriteRn(r[2..0], v)
}
val moveRead : bits(6) -> bits(16)
function moveRead(r) = match r {
    0b010000 => saturatedBus(0b00)[31..16], 0b010001 => saturatedBus(0b01)[31..16],
    0b010010 => saturatedBus(0b00)[15..0], 0b010011 => saturatedBus(0b01)[15..0],
    0b011010 => saturatedBus(0b10)[15..0], 0b011011 => saturatedBus(0b11)[15..0],
    0b011100 => saturatedBus(0b10)[31..16], 0b011101 => saturatedBus(0b11)[31..16],
    _ => readSlot(r)
}
val moveWrite : (bits(6), bits(16)) -> unit
function moveWrite(r, v) = match r {
    0b010000 => finishAcc(0b00, sign_extend(v @ 0x0000, 64)), 0b010001 => finishAcc(0b01, sign_extend(v @ 0x0000, 64)),
    0b010010 => finishAcc(0b00, zero_extend(v, 64)), 0b010011 => finishAcc(0b01, zero_extend(v, 64)),
    0b011000 => finishAcc(0b10, sign_extend(v, 64)), 0b011001 => finishAcc(0b11, sign_extend(v, 64)),
    0b011010 => finishAcc(0b10, zero_extend(v, 64)), 0b011011 => finishAcc(0b11, zero_extend(v, 64)),
    0b011100 => finishAcc(0b10, sign_extend(v @ 0x0000, 64)), 0b011101 => finishAcc(0b11, sign_extend(v @ 0x0000, 64)),
    _ => writeSlot(r, v)
}
val BusInput : unit -> bits(16)
val BusOutput : bits(16) -> unit
union busop = { BusRead : bits(6), BusWrite : bits(6), MovRead : bits(6), MovWrite : bits(6) }
scattered mapping busenc
mapping clause busenc = BusRead(r) <-> 0b0000000000 @ r : bits(6)
mapping clause busenc = BusWrite(r) <-> 0b0000000001 @ r : bits(6)
mapping clause busenc = MovRead(r) <-> 0b0000000010 @ r : bits(6)
mapping clause busenc = MovWrite(r) <-> 0b0000000011 @ r : bits(6)
end busenc
scattered function transferBus
function clause transferBus(BusRead(r)) = BusOutput(readSlot(r))
function clause transferBus(BusWrite(r)) = writeSlot(r, BusInput())
function clause transferBus(MovRead(r)) = BusOutput(moveRead(r))
function clause transferBus(MovWrite(r)) = moveWrite(r, BusInput())
end transferBus
