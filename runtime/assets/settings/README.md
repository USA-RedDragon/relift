# Settings font

`0.ttf` is the open Standard fallback used for the runtime's own screens.
It is not an imported console font. See `GAME-FONT-NOTICES` and
`NotoCJK-LICENSE` here, copied from `relift/licenses/`.

To reproduce it, run
`cargo test --locked -p relift --test menu_font -- --exact shipped_font_matches_pinned_sources`.
The test runs the fallback generator from the pinned Noto Sans CJK Sans2.004
and JIS X 0213 inputs, without reusing a previously generated font. A stale
asset makes the test fail and leaves the new font at
`target/tmp/menu-font/fonts/0.ttf`. Update the asset and the SHA-256 in
`relift/src/build.rs`, then rerun `cargo test --locked -p relift --test menu_font`
to check both the bytes and the rendered menu.
