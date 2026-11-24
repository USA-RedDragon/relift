// relift's entry into the Sail x86 model (sail-x86, MIT): one decode
// clause per opcode map, each running the model's decode_execute on the
// template word of cpus/x86/src/decode.rs (opcode, the byte after it, the
// legacy prefixes and the map in bits 31:30). The generator's cut gives
// scan_prefixes and fetch their values from that word and the instruction
// bytes.

// The profile's CPU (cpus/x86/src/profile.rs) sets OF by RCL and RCR
// whenever the masked count is not 0, also when the count modulo the
// operand size plus one is 0 and nothing rotates; the model keeps OF then,
// one choice of the value the manuals leave undefined.
$relift patch exec_rc* OF = blend(old_OF, OF, c_nz); ==> OF = blend(old_OF, OF, is_nonzero(to_bits(6, masked)));

// BSF and BSR write the whole 64-bit register by its index, which would
// split their templates on the register fields; through the GPRRef the
// cut reads and writes the register the template's word names.
$relift patch dispatch_2byte_gpr let old : qword = GPR[reg.gpr_idx]; ==> let old : qword = read_gpr_ref(64, reg);
$relift patch dispatch_2byte_gpr GPR[reg.gpr_idx] = blend(GPR[reg.gpr_idx], kept, zf) ==> write_gpr_ref(64, reg, blend(read_gpr_ref(64, reg), kept, zf))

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

// Far CALL and far JMP through memory (FF /3, FF /5) change CS through the
// descriptor tables, which flat 32-bit user code has no use for: they raise
// #UD here, so the rest of group 5 (INC, DEC, near CALL and JMP, PUSH of
// memory) lifts.
$relift patch dispatch_group5 let (far_offset, far_selector) = read_far_pointer(far_pointer_offset_size(os), m); ==> raise_UD(); let far_offset : bits(32) = zeros(32); let far_selector : bits(16) = zeros(16);
$relift patch dispatch_group5 exec_far_call(far_selector, far_offset, os) ==> ()
$relift patch dispatch_group5 exec_far_jmp(far_selector, far_offset, os) ==> ()

// DIV with a 64-bit operand divides a 128-bit unsigned dividend, which the
// templates' 128-bit integers hold only as unsigned values: the quotient
// and the overflow check are unsigned (relift_udiv, relift_uge), which is
// the same for the narrower forms, whose dividends are below 2^64.
$relift patch exec_div let quotient = dividend / divisor; ==> let quotient = relift_udiv(dividend, divisor);
$relift patch exec_div if quotient >= pow2(os) then raise_DE(); ==> if relift_uge(quotient, pow2(os)) then raise_DE();

val relift_udiv : (int, int) -> int
val relift_uge : (int, int) -> bool

// The profile's CPU leaves a register destination of CMPXCHG alone when the
// comparison fails, also with a 32-bit operand in 64-bit mode, where the
// model writes it back and so zero-extends it (measured: 0F B1 D1 with RCX
// all ones and EAX unequal keeps RCX's high half). A memory destination is
// still written back, as both manuals have it.
$relift patch dispatch_2byte_gpr v(os, dest) = blend(dest_val, src, ZF); ==> match dest { RM_reg(_) => if ZF == 0b1 then v(os, dest) = src, RM_mem(_) => v(os, dest) = blend(dest_val, src, ZF) };
