/*!
The ECMAScript side of the Flash virtual machines, shared by AVM2 (and AVM1
later): the values the bytecodes compute on and, as the semantics land, the
arithmetic ECMA-262 3rd edition defines on them (ToNumber on the number tags,
ToInt32 and ToUint32, `+` on numbers, `%` as fmod, comparisons with NaN, the
int and uint wrap). It names no instruction, frame or format, so another
bytecode model loads the same file by path. Part of relift, MIT licensed; our
own work, written from ECMA-262 3rd edition (December 1999) and the ActionScript
Virtual Machine 2 Overview (Adobe, May 2007).

For now it holds only the value type: the decode of AVM2 needs nothing else.
A value is two 64-bit words, a tag and a payload; the tags are the
discriminants of Ruffle's `Value`, so the runtime converts without a table.
*/

/** An ECMAScript value: its tag and its payload (an int, a uint, the bits of a double, or a handle). */
struct Value = {
    tag : bits(8),
    bits : bits(64)
}
