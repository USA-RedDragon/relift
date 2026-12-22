# Mod API examples

These synthetic projects supply the C examples in the
[mod API reference](../../docs/reference/mod-api.md). Each project uses the
headers that `relift mods check` selects for its guest. No import, cartridge,
or dump is required. The Switch manifest and lock contain synthetic module
and site identifiers, not fingerprints to use with `mods verify`.

From the repository root, set `relift` on `PATH` and run:

```sh
sh check/mod-api/check.sh
```

The script defaults to `relift` on `PATH`; pass an absolute path to a different
CLI if needed. The check compiles but does not run the examples.
