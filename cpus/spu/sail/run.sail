/* Decode and execute one word (relift's driver, not part of the ISA).
Loaded last, after every file with decode clauses. */

val spu_run : option(ast) -> unit
function spu_run(x) = match x {
  Some(a) => execute(a),
  None() => throw(Error_Undefined())
}
