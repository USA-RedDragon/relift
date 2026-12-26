/*!
AltiVec's data stream touch instructions, as the MPC7400 and MPC7410 have
them: relift's own Sail, written from the AltiVec Technology Programming
Environments Manual (rev. 3, chapter 5 and the instruction pages of
`dst`, `dstst` and `dss`) and the MPC7410/MPC7400 RISC Microprocessor
User's Manual (Rev. 1, 2002, 5.3.2.2). Part of relift, MIT licensed.

`dst` and `dstst` (with T set, `dstt` and `dststt`) start prefetching a
stream of blocks into the data cache, and `dss` (with A set, `dssall`)
stops one or all streams. They are hints: they change no architected
state and raise no exception the program can see (a stream that touches
an unmapped page stops without an interrupt). relift models no cache, so
each lifts to nothing. Only the G4 profile decodes them
(`Profile::has_data_streams`).
*/

union clause ast = Dst : (bits(1), bits(2), bits(5), bits(5))
function clause decode (0b011111 @ T : bits(1) @ 0b00 @ STRM : bits(2) @ RA : bits(5) @ RB : bits(5) @ 0b0101010110 @ 0b0) = Some(Dst(T, STRM, RA, RB))
function clause execute (Dst(T, STRM, RA, RB)) = ()

union clause ast = Dstst : (bits(1), bits(2), bits(5), bits(5))
function clause decode (0b011111 @ T : bits(1) @ 0b00 @ STRM : bits(2) @ RA : bits(5) @ RB : bits(5) @ 0b0101110110 @ 0b0) = Some(Dstst(T, STRM, RA, RB))
function clause execute (Dstst(T, STRM, RA, RB)) = ()

union clause ast = Dss : (bits(1), bits(2))
function clause decode (0b011111 @ A : bits(1) @ 0b00 @ STRM : bits(2) @ 0b0000000000 @ 0b1100110110 @ 0b0) = Some(Dss(A, STRM))
function clause execute (Dss(A, STRM)) = ()
