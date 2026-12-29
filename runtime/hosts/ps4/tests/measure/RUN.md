# Unordered compare: one offline measurement body

Does Sea Islands `U` mean either operand is NaN (chapter 6), or either operand is **not** NaN (the printed expression on 12-109)? This measures the result bit only, not invalid-operation flags, trap enables or the upper half of a wave. A signaling NaN is passed as bits, without host floating-point conversion.

From this directory `python3 -B build.py ../../sdk OUTPUT unordered` makes one unsigned ET_DYN body in a fresh directory. Its only entry is `relift_test_main(const char *outdir)`. The console operator supplies a fresh trusted directory to the existing test host. Require previous control success, entry return 0, `unordered-status.txt` (115 bytes, eight pending/saved pairs and ok) and `unordered-results.txt` (7506 bytes). Do not retry in place. Follow README.md on a stop, especially mapping retention on timeout. No other group or application is needed.

On the saved pair run `python3 -B check_readings.py unordered DIRECTORY`. A failed check, `other`, mixed readings for a form or absent entry result settles nothing. The eight groups in order are F32 CMP, F32 CMPX, F64 CMP, F64 CMPX, each short then long. Each starts with EQ(1,1) = 1. Read `finding` for the next seven results. For (1,2), (q,1), (1,q), (s,1), (1,s), (q,q), (s,q), the chapter 6 vector is `0 1 1 1 1 1 1`; the printed 12-109 vector is `1 1 1 1 1 0 0`. The middle four alone cannot discriminate. `both` indicates those rows. Report the full vector per form, not a vote. Do not infer signaling from the result.

## Exact words (hex)

One active lane. `x,y` are `3f800000 40000000 7fc12345 7f812345` for 1,2,q,s on F32 and `3ff00000 40000000 7ff81234 7ff01234` as high halves on F64, low halves zero. Group `g` starts with `7e0202ff (61420000+g) e0700020 80000100 bf8c0000`. Each row `i` uses `7e000280 7e0202ff x 7e040280 7e0602ff y`, the following pair, then `bf800004 befe0481 7e00026a (e0700000+4*i) 80000000 bf8c0000`. EXEC is restored to lane 0 before copying VCC_LO. End with `7e0202ff (62430000+g) e0700024 80000100 bf8c0000 bf810000`.

|g|EQ control|U|
|---|---|---|
|0|`7c040701 bf800000`|`7c100701 bf800000`|
|1|`d004006a 00020701`|`d010006a 00020701`|
|2|`7c240701 bf800000`|`7c300701 bf800000`|
|3|`d024006a 00020701`|`d030006a 00020701`|
|4|`7c440500 bf800000`|`7c500500 bf800000`|
|5|`d044006a 00020500`|`d050006a 00020500`|
|6|`7c640500 bf800000`|`7c700500 bf800000`|
|7|`d064006a 00020500`|`d070006a 00020500`|
