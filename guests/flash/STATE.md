# Flash

SWF movies are read and walked into their code units (AVM1 action blocks, ABC files), embedded SWFs and imports, over Ruffle's swf crate. AVM2 bytecode is verified and lifted ahead of time through a Sail model: every method of Ruffle's playerglobal lifts, with object operations calling runtime primitives that are not built yet, so nothing runs.
