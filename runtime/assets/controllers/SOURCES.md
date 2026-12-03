# Controller art v4: sources (same photos as round 3)

Round 4 reuses the round-3 photos and their rectified frames (`../v3/work/<dev>/`); nothing new was downloaded.
relift ships only geometry derived from them (outlines and control positions as SVG paths), never the photos.
Ruling (Jacob, round 3): tracing an object's physical outline from a CC BY / BY-SA photo is fine. No Valve CAD,
engineering drawings or product renders were opened or used. Full-resolution originals: `dl/` (round 2, CC0/PD) and
`dl3/` (round 3); metadata, sha1 and license in each folder's `meta.jsonl` (`scripts/fetch_cc.py` refuses NC/ND).

| Drawing | Traced from | License | Author | Size used (mm) |
|---|---|---|---|---|
| xboxone.svg | [File:Black Xbox Controller.jpg](https://commons.wikimedia.org/wiki/File:Black_Xbox_Controller.jpg) | CC0 | Kjaskren | 153 x 102 |
| xbox360.svg | [File:Xbox 360 controller top (3455250267).jpg](https://commons.wikimedia.org/wiki/File:Xbox_360_controller_top_(3455250267).jpg) | CC0 | I G | 154 x 105 |
| switchpro.svg | [File:Nintendo.Swtich.Pro.Controller.Black.jpg](https://commons.wikimedia.org/wiki/File:Nintendo.Swtich.Pro.Controller.Black.jpg) | CC0 | Tim Whitehouse | 152 x 106 |
| dualsense.svg | [File:DualSense Edge Controller.jpg](https://commons.wikimedia.org/wiki/File:DualSense_Edge_Controller.jpg) | CC0 | Sonson2 | 160 x 106 |
| ds4.svg | [File:Gold PlayStation 4 Controller.jpg](https://commons.wikimedia.org/wiki/File:Gold_PlayStation_4_Controller.jpg) (true top view; replaces the mirrored half) | CC BY-SA 4.0 | TaurusEmerald | 162 x 98 |
| steam2015.svg | [File:CyberPower Syber Steam Machine I (23254677306) (cropped) (transparent).png](https://commons.wikimedia.org/wiki/File:CyberPower_Syber_Steam_Machine_I_(23254677306)_(cropped)_(transparent).png) | CC BY-SA 2.0 | Gareth Halfacree | 160 x 120 (PC Gamer spec) |
| steam2026.svg | [File:Steam-controllers.jpg](https://commons.wikimedia.org/wiki/File:Steam-controllers.jpg) (right-hand controller) | CC BY-SA 4.0 | PacoCity3124 | 159 x 111 (Valve spec) |
| steamdeck.svg | [File:JOSM on the Steam Deck.jpg](https://commons.wikimedia.org/wiki/File:JOSM_on_the_Steam_Deck.jpg) | CC BY-SA 4.0 | Riiga (wiki.openstreetmap.org/wiki/User:Riiga) | 298 x 117 (Valve spec) |
| xboxseries.svg | none traced: proportions only from two front product pictures supplied by the project owner (Xbox Series X|S controller, black and blue); outline fitted and every control measured and redrawn as primitives, no photo is shipped | - | relift | about 151 x 105 (width assumed, no published figure for the pad) |
| kbm.svg | none: ANSI 104-key layout at 19.05 mm pitch + generic mouse (round 1 geometry, restyled) | - | relift | - |

Looked at, not traced (angled or cut off): Sony DualShock 4 (black / metallic blue) "top view" (CC BY-SA 4.0, ITEagle;
actually front-on 3/4), Steam Controller (top) (24525157630) (CC BY 2.0), Steam Controller (2026) (cropped) and Steam
Controller with Puck (CC BY-SA 4.0; top cut off / steep angle), Steam Deck (front) and System 7 on the Steamdeck
(sides or top cut off).

The Xbox 360 guide ring is drawn dark, as on the real pad (its lit green state is not drawn).

Brand marks (Xbox sphere, PlayStation P/S, Steam wheel, Switch home house) are relift's own simplified drawings.

## Pipeline (scripts/)
rectify.py (silhouette: watershed, or `poly` hand outline / `mask_thr` threshold refined by `mask_hybrid` band watershed,
`close_px`, `fill_cols_above`; homography from mirror symmetry; scale to W x H) -> trace.py (edge circle fits, watershed
regions, dark blobs incl. `shape: rect` ROI, seams, `body_union`, measured `shapes` for parts too blurred to trace) ->
render3.py (v3 fill-only style) -> overlay.py (QA render, 50% overlay, IoU) -> build_page.py (mockup3.html).
restyle_kbm.py restyles the round-1 keyboard/mouse. Configs in cfg/.

## Round 4 method (scripts/ in v4)
fitbody.py (symmetric bezier fit of the body to the photo silhouette: G1 cubic spline per half, tangents horizontal on the
axis, curvature-variation penalty, minimum radius, curvature-sign schedule with the hand-set number of inflections) ->
fitopen.py (open panel edges, e.g. the DualSense trim) -> build4.py (primitives on the mirror grid, measured radii) ->
render4.py -> gate.py (inflections, IoU, id contract) -> build_page.py (mockup4.html), sheet.py (shots/sheet.png).
Fit settings and the hand-made inflection expectations per model: cfg/<dev>.json.

# v7 sources (additions to ../v3/SOURCES.md)
Brand marks are now traced from public-domain / CC0 marks, not drawn freehand. Files in refs/.
| Mark | Source | License | Used for |
|---|---|---|---|
| Xbox sphere (four-piece outline) | Wikimedia Commons File:Xbox one logo.svg (refs/Xbox_one_logo.svg) | Public domain (Commons: PD, trademarked) | xboxone, xbox360 guide |
| Steam mark | Simple Icons `steam` (refs/si_steam.svg) | CC0 1.0 | steam2015, steam2026 |
Other Commons Xbox marks checked for proportions only: Xbox logo (2013), (2019), X Box 360 logo (all PD). Xbox 2005.svg (CC BY-SA) not used.
Trademarks remain with their owners; relift ships the outline as an icon only.

## v7b
| Mark / photo | Source | License | Used for |
|---|---|---|---|
| Xbox 360-era sphere with swept X | Wikimedia Commons File:X Box 360 logo.svg (refs/X_Box_360_logo.svg; already checked in v7) | Public domain (Commons: PD, trademarked) | xbox360 guide (scripts/logo360.py flattens its sphere group) |
| Real 360 guide button photo (comparison only) | v3's File:Xbox 360 controller top (3455250267).jpg | CC0 | qa/xbox360_guide_4x*.png |
| Official Switch Pro front photo | Jacob's attachment image-52.png | proportions only, not shipped, not traced as art | switchpro body fit target, control positions, bumper extent |
