// relift's entry into the Sail x86 model (sail-x86, MIT): one decode
// clause per opcode map, each running the model's decode_execute on the
// template word of cpus/x86/src/decode.rs (opcode, the byte after it, the
// legacy prefixes and the map in bits 31:30). The generator's cut gives
// scan_prefixes and fetch their values from that word and the instruction
// bytes.

val __X86Decode : bits(32) -> unit

scattered function __X86Decode

function clause __X86Decode (0b00 @ _ : bits(30)) = decode_execute()

function clause __X86Decode (0b01 @ _ : bits(30)) = decode_execute()

function clause __X86Decode (0b10 @ _ : bits(30)) = decode_execute()

function clause __X86Decode (0b11 @ _ : bits(30)) = decode_execute()

end __X86Decode

// The equality of any type, as the Sail library's generic_equality.sail
// (which the model includes and the shared frontend does not load) gives it.
val eq_anything = pure {_: "eq_anything"} : forall ('a : Type). ('a, 'a) -> bool

overload operator == = {eq_anything}

val neq_anything = pure {_: "neq_anything"} : forall ('a : Type). ('a, 'a) -> bool

overload operator != = {neq_anything}
