register ZB : bits(8)

type addr = bits(24)

val MemFetch : (addr, int) -> bits(8)

val MemRead : (addr, int) -> bits(8)

val MemWrite : (addr, bits(8), int) -> unit

val MemAddr : bits(16) -> addr

val FetchAddr : bits(16) -> addr

val execute_FIXTURE_NOP : unit -> unit

function execute_FIXTURE_NOP () = Done(5)

function clause __DecodeZ80 (0x00) = execute_FIXTURE_NOP()

function clause __DecodeZ80_ED (0x77) = execute_FIXTURE_NOP()

val __DecodeZ80_DD : bits(8) -> unit

scattered function __DecodeZ80_DD

function clause __DecodeZ80_DD (0x09) = execute_FIXTURE_NOP()

end __DecodeZ80_DD

function MemAddr (a) = ZB @ a

function FetchAddr (pc) = ZeroExtend(pc, 24)
