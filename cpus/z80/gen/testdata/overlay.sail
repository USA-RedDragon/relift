register ZB : bits(8)

val execute_FIXTURE_NOP : unit -> unit

function execute_FIXTURE_NOP () = Done(5)

function clause __DecodeZ80 (0x00) = execute_FIXTURE_NOP()

function clause __DecodeZ80_ED (0x77) = execute_FIXTURE_NOP()

val __DecodeZ80_DD : bits(8) -> unit

scattered function __DecodeZ80_DD

function clause __DecodeZ80_DD (0x09) = execute_FIXTURE_NOP()

end __DecodeZ80_DD

function MemAddr (a) = xor_vec(a, 0x00 @ ZB)

function FetchAddr (pc) = pc
