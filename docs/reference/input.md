# Input ports and bindings

A relift binary lists its input ports in the `input` section of its
self-description. Each port has an id, a controller kind and controls; each
control has an id, a kind (`button`, `trigger` or `axis`), an optional label
and default bindings.

## Native ports

| Platform | Ports |
| --- | --- |
| Switch | `p1` to `p8` (Pro Controller layout) and `touch` |
| GB, GBC, GBA | `p1` |
| NDS | `p1` and `touch` |

Android builds of Switch, GB, GBC and GBA games also have the port
`touchpad`, the on-screen controller (below).

The tables live in `core/input/src/native.rs`. The C tables the runtime reads
are generated from them (`runtime/guests/switch/ports_gen.c`,
`runtime/guests/gb/ports_gen.c`, `runtime/guests/nds/run/ports_gen.c`); a test fails when they are stale, and
`RELIFT_BLESS=1 cargo test -p relift-input` rewrites them. Joy-Con layouts
(pair, left and right sideways) are subsets of the Pro Controller controls.
Motion is not declared yet.

## Nintendo DS

`p1` holds the DS's buttons with the GBA pad's bindings plus X (`gamepad:north`,
`key:s`) and Y (`gamepad:west`, `key:a`), Swap screens (`gamepad:right_stick`,
`key:tab`; a tap of the controller's Screens button) and Cycle screen layout
(`gamepad:left_stick`, `key:grave`; a long press of the Screens button). Cycling
steps `video.nds_layout` through stacked, side by side, large top, large bottom,
top only and bottom only (auto counts as stacked), saves the choice as the
setting, and names the new layout over the picture for about a second. The program reads the ports once per
frame. The pen is down while a pointer or finger rests on the bottom screen's
image, wherever the picture draws it, rotated or scaled, in any screen layout
(`video.nds_layout`) and on either display (`video.nds_displays`): the program
maps the point back to the screen's pixel. A press over the top screen or the
margins touches nothing. With the on-screen controller (below) in use, fingers
no shape took touch the screen and a finger on a button never does. Without a
pointer or finger over a window, the pen goes to `touch.x` and `touch.y`
(0 to 1 across the bottom screen) while `touch.press` holds, which an input
script can hold, for example
`RELIFT_INPUT_SCRIPT=120:touch.press,120:touch.x=0.5,120:touch.y=0.5`. The lid
stays open.

### Screens

| Setting | Values | Default |
| --- | --- | --- |
| `video.nds_layout` | `auto`, `stacked`, `side_by_side`, `large_top`, `large_bottom`, `top_only`, `bottom_only` | `auto` |
| `video.nds_displays` | `auto`, `swapped`, `top_both`, `bottom_both`, `single` | `auto` |
| `video.nds_integer_scale` | `true`, `false` | `false` |
| `video.nds_lcd_response` | `true`, `false` | `true` |

`auto` stacks the screens in a tall window, and otherwise picks stacked or side
by side by whichever fills the window better (while the on-screen controller
shows, the room it leaves: a wide phone gets side by side). `large_top` and
`large_bottom` draw that screen at twice the size with the other one small
beside it (a wide window) or below it (a tall one); `top_only` and `bottom_only` show one screen. Swap screens exchanges the
screens' places: in a single-screen layout it shows the other screen, in a large
and small layout it makes the large one small, and with two displays it
exchanges the displays' screens. The layout follows the window's size, so
rotating the device redraws it at once.

On a device with a second display (a dual-screen handheld, a foldable, a phone
with a connected display), `auto` shows the top screen on the first display and
the bottom screen on the second. `swapped` reverses them, `top_both` and
`bottom_both` show one screen on both, and `single` uses only the first
display with `video.nds_layout`. Each display keeps its own size, orientation
and scaling; a touch on the second display's image is the pen. On Android the
second display is a Presentation of the app's activity; no setting of the
device changes.

Some games draw a shape on every other frame to make it look half transparent;
the console's slow LCD blends the two frames, so it looks steady there but
flickers on a fast panel. `video.nds_lcd_response` does that blending: a pixel
that returns to the color it had two frames ago, after a frame of another color,
shows as the mean of the two. A pixel that moves or changes for good is shown as
drawn, so motion does not smear. Off: every frame is shown as drawn.

## Switch keyboard defaults

Player 1 binds the keyboard next to the pad, so a player with no pad
connected can play. The other players have no keys. With no gamepad attached, the window host connects
pad 1 with no buttons, and the keys drive it through these bindings:

| Control | Keys | Control | Keys |
| --- | --- | --- | --- |
| Left stick | `w` `a` `s` `d` | D-pad | arrow keys |
| A | `l`, `space` | B | `k`, `escape` |
| X | `i` | Y | `j` |
| L | `q` | R | `e` |
| ZL | `z` | ZR | `c` |
| Plus | `enter` | Minus | `backspace` |
| Left stick press | `left_shift` | Right stick press | `right_shift` |

The right stick has no key; player 1's right stick also reads the mouse's look
(`mouse:look_x`, `mouse:look_y`, see Mouse). Rebind keys with `bind.p1.<control>`, such as
`bind.p1.a=gamepad:east,key:f`, or give `p2` and up their own keys. A pad and the keyboard work together: a control follows whichever
input is held hardest.

## Switch mouse and Joy-Con mouse

A Switch game can read a mouse two ways. The classic mouse is a USB mouse
(nn::hid::GetMouseState). On Switch 2 the game can also read a Joy-Con 2
used as a mouse: its sensor tracks the surface the Joy-Con lies on
(nn::hid Nmouse). The host mouse plays both, the way a PC game uses a
mouse:

- With `input.mouse.capture` enabled, clicking in the window after the
  game activates either mouse captures the host mouse. The cursor is hidden
  and motion is relative, with no window edge. That click is not passed to
  the game.
- Escape, switching to another window, or closing the window releases the
  capture. When the last active Switch mouse stops (for example, when the
  game finalizes the Joy-Con mouse), the host releases capture unless a
  generic relative mouse reader still needs it.
- The classic mouse starts at the center of a 1280 × 720 range. Its position
  is clamped to the range; the reported deltas are the original relative
  counts. Both devices expose left, right, middle, back and forward buttons
  and both wheel axes.
- While captured, the Joy-Con mouse lies on its surface. The game reads
  that as mouse mode. Clicks also press that Joy-Con's own buttons (left
  click R, right click ZR; L and ZL for the left Joy-Con), as on the
  console. That Joy-Con's motion sensor reads it lying on its rail at
  rest.
- Released, the Joy-Con mouse is lifted and the pad works as before.
- Games that read no Joy-Con mouse are not affected.

| Setting | Values | Default |
| --- | --- | --- |
| `input.joycon_mouse` | `auto` (the right Joy-Con, or the left one when the game takes its mouse only from the left), `right`, `left`, `off` | `auto` |
| `input.joycon_mouse_speed` | pointer units per mouse count, 0.1 to 10 | `1` |

## Extra ports and controls

`relift.toml` or a mod adds ports or controls:

```toml
[input.port.dial]
kind = "Rotary dial"
label = "Dial"

[input.port.dial.control.turn]
kind = "axis"
default = "mouse:left"

[input.port.p1.control.turbo]
label = "Turbo"
default = "key:t"
```

A table for a new port needs a `kind`. A table for an existing port can only
add controls. Extra ports and controls are marked in the self-description
(`origin` is `game` or `mod:<name>`, and the port has `extra = true`).

## Bindings

A binding is a comma-separated list of up to eight alternatives, such as
`gamepad:south`, `gamepad2:left_x-`, `key:z`, `mouse:left`, or `mouse:look_x`.
Names come from `runtime/core/include/relift/input_names.h`. A bare
`gamepad` is the pad of the control's port (`pN` reads pad N, any other
port reads pad 1; `gamepadN` names a pad). A `+` or `-` suffix keeps one
half of a range.

The key binding setting type is `bind.<port id>.<control id>`; its value is
the list. A launcher passes it like any setting; the runtime applies it with
`rl_ports_apply_setting`.

In Controls, pressing a key or button replaces the selected row's whole list
immediately. A gamepad button moves from any other row for that player,
leaving the other row's remaining inputs intact. To assign several inputs to
one control, set the comma-separated list in `settings.json`.

## On-screen controller

On a touch screen (Android) the runtime draws a controller over the game
picture: the port `touchpad`, listed in the self-description with
`origin = "host"`. Its controls are the `p1` controls it draws, each bound by
default to its own shape (`bind.touchpad.a = "touch:a"`), so it can be
rebound like any port. Each frame its values merge into `p1`: a `p1` control
reads pressed when its own bindings or the `touchpad` control of the same id
say so (axes take the larger magnitude). Builds for other hosts show it only
with `input.touch_pad.show = always`; the port is declared only when it can
show.

| Setting | Values | Default |
| --- | --- | --- |
| `input.touch_pad.show` | `auto` (only while no gamepad is connected; keyboard and mouse do not count), `always`, `never` | `auto` |
| `input.touch_pad.opacity` | 20 to 100 (percent) | 45 |
| `input.touch_pad.size` | 70 to 150 (percent) | 100 |
| `input.touch_pad.haptics` | `true`, `false`: a short tick on a press or a d-pad direction change | `true` |

When a gamepad connects the controller releases what it holds, fades out in
150 ms and a toast says so; it fades back in when the last one disconnects.
Up to 10 fingers: a finger belongs to the first shape it lands on until it
lifts. The d-pad has eight zones and follows a sliding finger; a finger slides
between face buttons; sticks are fixed with a 10% dead zone. On Switch the
landscape picture keeps its full size with the controller over its corners, and
a finger no shape takes is the `touch` port's.

The controller is a translucent overlay (`input.touch_pad.opacity`, 45% by
default): it never changes the picture's size or place, which are as if it
were not there (the largest that fits the view, a whole multiple only where the
guest's setting says so, and in a tall view at the top, so the controls take
the empty space below it). The Game Boy, Game Boy Color, Game Boy Advance and
DS layouts are written in dp and fitted to the view. Every orientation has a
left column (L, the d-pad, Select) and a right column (R, the face buttons,
Start) of one width on one center line each. Menu, Screens (DS) and Hide are a
column between the d-pad and the face buttons in portrait and a row at the top
center in landscape. One factor shrinks the whole layout, to at most 70%,
until every two controls are 8 dp apart and inside the safe area; the size
setting scales it as a whole. Each control's touch area is its shape grown by
up to 12 dp into free space, keeping 4 dp to its neighbors, so areas never
overlap; the four face buttons share one disc split by the nearest button, and
the d-pad keeps its square. A touch inside a control's area is the control; a
touch elsewhere is the game's (on the DS, the pen when it is on the bottom
screen's image). Hide leaves a clean picture with all of it open to the pen.
Labels share one size.

On the DS the Screens button swaps the two screens on a tap and, held for half
a second, steps `video.nds_layout` through stacked, side by side, large top,
large bottom, top only and bottom only, saving the choice and naming it over
the picture for about a second.

The Hide button hides every other control and stays faintly visible as Show;
the hidden state is not saved. The Menu tab and the system back gesture open
the pause sheet: Resume, Edit controls, Settings (the settings above)
and Leave game. While a sheet or the editor is open the game is paused.

The editor moves and resizes each group and changes the spacing between a
group's buttons (0.60 to 1.80 times the distance between centers). Holding a
button detaches it to move and resize it alone; Attach puts it back. D-pads
and stick bases are not detachable. Reset returns the guest and orientation to
the built-in layout. Controls that meet or leave the safe area get a red
dashed box while editing; nothing is blocked. Places are saved, per guest and
orientation, as:

```
input.touch_pad.layout.<guest>.<orientation>.<group> = "x,y,scale,spacing"
input.touch_pad.layout.<guest>.<orientation>.control.<control> = "x,y,scale"
```

with x and y the center as a fraction of the screen. The runtime writes
setting changes back into the settings file a launcher passed with
`--relift-settings`, or the per-user `settings.json`, keeping the other
entries.

## Controllers

| Setting | Values | Default |
| --- | --- | --- |
| `input.left_stick_dead_zone` | 0 to 50: how far in percent the left stick moves from center before the game sees it, the stick read as a pair (a circle, so it never snaps to an axis); 0 leaves it as the controller reports it. The game's own dead zone still follows | `0` |
| `input.right_stick_dead_zone` | 0 to 50: the same for the right stick | `0` |
| `input.measure_dead_zones` | A button: press it, move both sticks all the way around for 3 seconds, then let go for 2 seconds; each stick's dead zone is set 2 points past the farthest point it rested at | |
| `input.pad_background` | `true`, `false`: on SDL window paths that receive background joystick events, allow controller input while the game window is unfocused; this does not enable background keyboard or mouse input | `false` |

### Opening the menu

| Setting | Values | Default |
| --- | --- | --- |
| `menu.shortcut` | `f1`, `f1_insert`, `f1_insert_escape`, `f12`: the keys that open and close relift's menu while the game runs (F1; Insert too; Esc too as a PC game's pause menu, which inside the menu still goes back; or F12 alone, leaving F1, Insert and Esc to the game) | `f1`; `f12` for a guest with a full keyboard of its own (the MSX1) |
| `menu.pad_button` | `home`, `none`, `paddle_left`, `paddle_right`: the controller button that opens and closes the menu (a back button of a pad that has them); `none` leaves every button to the game | `home` |
| `input.menu` | Additional bindings that open and close the pause sheet in an SDL game window. Separate alternatives with commas and join up to four simultaneous inputs with `&`, such as `gamepad:left_shoulder&gamepad:right_paddle1`. Unnumbered pad inputs in a chord must be held on the same controller. Append `@250ms` or `@1s` to fire once after a hold (1 ms to 60 s). | Empty |

F1, a controller's Guide/Home button or a PlayStation touchpad click opens the menu by default. On SDL, when Steam Input owns a controller's Guide button, hold Back and Start on that controller for one second to open the pause sheet instead. The automatic hold applies only with `menu.pad_button = "home"` and no explicit `input.menu`; ordinary Back and Start presses still reach the game. `input.menu` adds alternatives to the standard menu shortcuts; a configured binding toggles the pause sheet once, whether the sheet is open or closed.

To add Back and Start pressed together, put this in the project's `relift.toml`:

```toml
[defaults.input]
menu = "gamepad:back&gamepad:start"
```

To require both buttons to be held for one second instead:

```toml
[defaults.input]
menu = "gamepad:back&gamepad:start@1s"
```

A player's setting overrides the project's default. Resetting the setting returns to the project's default, or to no additional binding if the project declares none.

## Mouse

By default the mouse only clicks (`mouse:left` and the other buttons bind like
keys). `input.mouse.mode` lets it turn a camera:

| Setting | Values | Default |
| --- | --- | --- |
| `input.mouse.mode` | `off` (no mouse look), `stick` (the mouse feeds the look inputs below), `delta` (a program reads the motion itself, see Reading input; the look inputs see what it gives back, and all motion while it has not asked for 150 ms) | `off` |
| `input.mouse.sensitivity` | 0.1 to 5.0 in steps of 0.1 | 1.0 |
| `input.mouse.invert_x` | `true`, `false`: moving right turns left | `false` |
| `input.mouse.invert_y` | `true`, `false`: moving up looks down | `false` |
| `input.mouse.capture` | `true`, `false`: a click holds the mouse, see below | `true` |

The look inputs are `mouse:look_x` (right positive) and `mouse:look_y` (up
positive), each -1 to 1 like a stick axis, so `bind.p1.rstick_x =
"gamepad:right_x,mouse:look_x"` makes the mouse the right stick. Player 1's
right stick on Switch has these bindings by default; `off` keeps them at rest.
In `stick` mode every count of motion adds to a held deflection, `sensitivity`
times 0.03 a count, so at 1 a steady 100 to 700 counts a second reads 0.2 to
about 0.9 and about 1000 reads full. A small motion is lifted to 0.2 so it
clears a game's dead zone. The deflection decays on a fixed 10 ms tick, by
at least 20% and by up to 30% of its square, so the camera settles in about
0.1 s after the mouse stops, whatever the mouse's report rate and the game's
frame rate.

While a binding reads the look (in `stick` mode) or a program has asked for the
motion in the last second (in `delta` mode), a click in the window hides the
cursor and holds the mouse (relative mode on SDL hosts; desktop windows only).
Escape lets it go and is not passed on; so does leaving the window. While it
is held, <kbd>-</kbd> and <kbd>=</kbd> lower and raise `input.mouse.sensitivity`
by about a quarter a press and save it. The mouse's buttons still work when it
is not held. With `input.mouse.capture` off the mouse is never held, so the
look stays at rest.

## Button prompts

`relift_input_family()` tells a program which controller's buttons to draw:
the gamepad in use, as its host reports it (Xbox, PlayStation 4 (also 3),
PlayStation 5, Switch (Pro Controller and Joy-Con), Steam (Steam Deck and
Steam Controller); an unrecognised standard gamepad is Xbox), and the
keyboard when no gamepad is connected. `input.prompts` forces one:

| Setting | Values | Default |
| --- | --- | --- |
| `input.prompts` | `auto`, `keyboard`, `xbox`, `playstation4`, `playstation5`, `switch`, `steam` | `auto` |

`relift_input_family_serial()` changes whenever the answer does, so a program
redraws its prompts only then. The runtime draws no prompts itself: the
program says which glyph a button gets.

`relift_input_prompt(port, control, &prompt)` says which input to draw for a
control: its first gamepad binding (a button or a stick axis and direction), or
with the keyboard family its first key, else its first mouse button, so the
prompt follows rebinding. The `rl_prompt` has the kind, the value (a
`relift/input.h` button, a USB HID usage or a mouse button) and the half of a
range.

## Reading input

Overrides include `relift/override.h` and call `relift_input(port, control)`,
which returns a float (button 0 or 1, trigger 0 to 1, axis -1 to 1). For a
control read every frame, keep the result of `rl_ports_find` and call
`rl_ports_read`. The Switch hid service reads the native ports, so a
rebinding changes what the guest sees.

With `input.mouse.mode = delta`, `relift_mouse_delta(&x, &y)` returns the
mouse's motion since the previous call, x right and y up, in counts times
`input.mouse.sensitivity` with the inversion settings applied, and false (with
zeroes) while no window holds the mouse. Calling it is what makes a click
capture the mouse. Motion a frame does not use (a menu, an aiming mode) goes
back to the stick with `relift_mouse_give_back(x, y)`; the look inputs then
see it as in `stick` mode.

A program that drives a game's own menus with the mouse (hover a button to
focus it, click it, scroll a list) points at the game's picture:
`relift_pointer(&x, &y, &buttons, &pressed, &wheel)` gives the pointer's place
over the picture as the window shows it, 0 to 1 across it from its top left
corner (letterbox bars excluded, so window size and shape do not matter), the
buttons held and those pressed since the previous call (bits of
`rl_input_pointer_button`: 1 left, 2 right, 4 middle) and the wheel's notches
since the previous call (away from the player positive). It returns false with
zeroes while the pointer is off the picture or the runtime's own pause sheet or
text entry is open. Calling it says the program points this frame: while any
program called it in the last 150 ms the window lets the mouse go, shows the
cursor and does not capture the mouse on a click; once the calls stop, a click
captures the mouse again for the camera as before. `relift_picture_size(&w,
&h)` gives the picture's size in its own pixels, to map the 0 to 1 onto a
layout of the game's own units. `relift_wheel()` takes the wheel's notches
alone and leaves the mouse as it is (a carousel turned while the mouse turns
the camera). Clicks and notches count only while a program reads them, so a
click made before a menu opened is never a press in it. `relift_input_family()` and `relift_input_family_serial()`
are described under Button prompts.

## Input script

For runs with nobody at the controls (headless checks, reproducing a bug),
`RELIFT_INPUT_SCRIPT` holds port controls at given guest frames. It is a
debugging tool, not a setting. Steps are comma separated:

```
<frame>[+<frames>]:<port>.<control>[=<value>]
```

A step holds the control at the value (default 1; -1 to 1 for an axis) from
guest frame `frame` for `frames` frames (default 6). A step
`<frame>:set:<key>=<value>` instead sets a setting at that frame, as a
settings screen would while the game runs (`600:set:mod.flight=true`): a live
setting or bundled mod takes it at the next frame boundary. While a step holds a
control, its value replaces what the control's bindings read; other controls
keep reading the host. The guest layer counts frames, and it counts the
guest's own clock, never host presents, so a run that presents slowly under
load reaches the same scene at the same frame number. With pacing on, Switch
and Switch 2 count VI vsyncs: frame 0 is when the vsync clock starts at boot,
and the count rises by one every 1/60 s of the guest's timeline, so 3600 is a
minute in. A step is applied before the game can see its vsync, so a press
that starts at frame N is visible from vsync N on. In unpaced mode, each guest
present advances the script by its guest swap interval (at least one tick),
not by host wall time. The GBA, DS and N64
guests count the console's own video frames; the GB and Master System runners
have their own `--input` that counts the same. Frames that pass while the
blocking shader warm-up screen holds the game back are not counted, so a
long warm-up does not spend a script's presses. The runtime logs each step as it starts.

A step can count presents instead: `p<N>` starts on the first input update
at or after present count `N`, and `+p<M>` holds it until `M` more presents
have occurred. For example, `p300+p120:p1.plus` holds Plus from present
300 through 419 and releases it at 420, even if the script frame has not
advanced. Without a `p` prefix, the start and duration still count script
frames. You can mix the forms (`9000+p60:p1.a`). A followed file can keep
streaming later steps while a present-based step waits to start.

```sh
RELIFT_INPUT_SCRIPT='3600:p1.a,3900:p1.a,4200+60:p1.lstick_y=1' ./my-program
```

Steps on the port `mouse` drive the pointer a game's own menus read
(`relift_pointer`, for mods) in place of the host's, so a run with no
window can click in them. `mouse.x` and `mouse.y` (0 to 1 across the picture,
from its top left corner) put the pointer there, and it stays until another
step moves it. `mouse.left`, `mouse.right`, `mouse.middle`, `mouse.back` and
`mouse.forward` hold that button for the step's frames and press it once
when the step starts. `mouse.wheel=<-1 to 1>` turns the wheel by that many
notches once (`mouse.wheel=-1` toward the player). With no window the
picture counts as 1920 by 1080 pixels.

Steps on the port `key` hold a keyboard key of the host for their frames
(`600+10:key.j`, names as in a `key:` binding), as if pressed on the host:
every binding that reads the key sees it, including a mod's own key
bindings, so a run with no window can test them.

```sh
RELIFT_INPUT_SCRIPT='5000:mouse.x=0.3,5000:mouse.y=0.6,5010:mouse.left,5100:mouse.wheel=-1' ./my-program
```

### Record input and play it back

`debug.input_record=<file>` (`RELIFT_INPUT_RECORD`) records what every port
control read each guest frame, from the first frame the input script counts,
as an input script: a control away from rest becomes a step
`<frame>+<frames>:<port>.<control>=<value>` (axes to 3 decimals), written when
it changes. `RELIFT_INPUT_SCRIPT=@<file>` plays the recording back, frame for
frame, and a recording can be edited as any script. A followed file is read
only 600 frames ahead, so an hour-long recording plays in bounded memory.

A program adds notes to the recording with `relift_record_note(tag, fmt, ...)`:
lines `#<frame> <tag> <text>`, the state a replay must reach at that frame (a
game's player position, its camera). While a recording plays,
`relift_record_expected(tag, ...)` hands back the newest note of the tag that
the replay has reached, once, so a mod can compare the game with the recording
and correct a replay that drifted. Other lines starting with `#` are comments.

`rl_ports_set_script` sets a script from code (tests).

`RELIFT_INPUT_SCRIPT=@<path>` follows a file instead: at each guest frame the
runtime adds the steps appended to the file since the last frame, separated
by commas or newlines. A program that watches the game (for example frames
from `RELIFT_VK_CAPTURE`) can steer it by appending steps; a step whose frame
has already passed starts at once. `rl_ports_follow_script` does the same
from code.
