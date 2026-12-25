# AVM2 fixtures

Our own ActionScript 3 sources and the ABC files `asc.jar` (the Flex SDK's
ActionScript compiler, as Ruffle ships it under `tools/asc`) built from them:

    java -jar asc.jar -import playerglobal.abc -swf Name,550,400 Name.as

`playerglobal.abc` is Ruffle's own player globals, built by Ruffle's build;
it is not committed. The corpus test reads it from `RELIFT_AVM2_CORPUS`.

- `Hello.as`: a loop, try/catch, a switch and a for-in.
- `Flow.as`: nested try/catch/finally, while and do-while, for-each, a
  fall-through switch, a rest-args closure, `in`, `delete`, `with` and a
  runtime-qualified name.
