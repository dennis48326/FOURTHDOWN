# ESPN NFL 2K5 (Xbox) → native Windows

Static recompilation of `default.xbe` with xboxrecomp (`Q:\Claude\2K\xboxrecomp`),
Direct3D 11 for graphics and SDL3 for controllers.

## Setting up from this repository

This repository holds no game files and no code made from them. You need your own copy of the game; the C code of the
game itself (`src/recomp/gen`) is generated on your machine from its `default.xbe` and is never committed.
(Steps run from a fresh clone on 2026-12-24; the generated code came out the same as the original's.)

You need Windows, Visual Studio with the C++ desktop tools, CMake 3.20 or later, Python 3.10 or later with
`pip install capstone`, SDL3's Visual C++ development package (3.4.10 used here) and the Dear ImGui sources (1.91.9b).
The commands are for PowerShell.

1. In an empty folder, get the parts side by side:

       git clone https://github.com/dennis48326/FOURTHDOWN.git nfl2k5
       git clone https://github.com/sp00nznet/xboxrecomp.git
       git -C xboxrecomp checkout e71693bb389e604cefd2f39dc35cc18b1a8ff5c2
       git -C xboxrecomp apply ../nfl2k5/toolkit/xboxrecomp.patch
       Copy-Item -Recurse nfl2k5/analysis analysis

2. Unpack your own disc image into `game_files` beside them:

       cd xboxrecomp
       py -3 -m tools.xiso unpack <disc image>.iso -o ../game_files

3. Generate the game's code (about 10 minutes; still in xboxrecomp):

       py -3 -m tools.disasm ../game_files/default.xbe --text-only --extra-sections "D3D,DSOUND,WMADEC,XGRPH,XNET,XONLINE,XPP,PSFD_I,PSFD_B,PSFD_P,PSFD00" --seed-functions ../analysis/seed_functions.json
       py -3 -m tools.func_id ../game_files/default.xbe
       py -3 -m tools.abi_analysis ../game_files/default.xbe
       cd ..
       py -3 analysis/apply_xdk_names.py
       cd xboxrecomp
       py -3 tools/ghidra_naming/merge_names.py --names-json ../analysis/ghidra_names.json --apply
       py -3 ../analysis/prefix_crt_names.py
       py -3 -m tools.recomp ../game_files/default.xbe --all --split 250 --gen-dir ../nfl2k5/src/recomp/gen --exclude-manual ../nfl2k5/src/d3d_hle.c

4. Build (about 15 minutes the first time, letting it finish: a stopped build can leave a broken file behind; later ones only what changed):

       cd ../nfl2k5
       cmake -S . -B build -DNFL_SDL3_DIR=<SDL3 folder>/cmake -DNFL_IMGUI_DIR=<Dear ImGui folder>
       cmake --build build --config RelWithDebInfo --parallel --target nfl2k5

5. Start `build/RelWithDebInfo/nfl2k5.exe` and choose the `game_files` folder on the launcher's GAME page. A folder or
   junction named `game` next to the exe is found by itself. (The launcher can also unpack the disc image itself: see below.)

`analysis/ghidra_names.json` holds the names Ghidra gave 230 of the C runtime's functions, so Ghidra is not needed.

## Launcher

`nfl2k5.exe` opens a launcher in the game window before the game loads (`src/launcher.cpp`,
Dear ImGui over the renderer's D3D11 device; ImGui from `NFL_IMGUI_DIR`, by default SIMMY's
build). Pages: GAME (the game-files folder, checked by `default.xbe`'s certificate; sound;
whether the launcher shows at start), DISPLAY (aspect ratio, windowed / full screen, window
size), GRAPHICS (antialiasing, anisotropic filtering), CONTROLS (the keyboard map, pads
found), PLAYBOOK (own plays: see "Play designer"), ONLINE (see "Play online"). KICKOFF (or Enter / Start) starts the game. Settings: `nfl2k5.ini` next to the exe
(`game= fullscreen= window=WxH aspect=4:3|16:9|stretch resolution=auto|1..8 msaa=1|2|4|8
aniso=1|2|4|8|16 audio= ticker=0|1 launcher= playbook=<name>|<name>... playbook_teams=own|all online_name= online_port= online_quarter=<minutes> server_override=<address[:port]> online_recent=<address>|<address>...`), applied as environment variables:

- Resolution: `NFL_RENDER_SCALE=<n>|auto`. Every render target is made n times the size the
  game asked for (640x480 or 720x480); the game keeps its own coordinates (the vertex shader
  maps them with the game's size, the viewport covers the bigger target, the window clip is
  scaled), so render-to-texture, HUD and menus need nothing else. auto = the smallest n whose
  picture is at least as tall as the window shows it (1280x960: 2x, full screen 1080p: 3x,
  1440p: 3x, 4K: 5x). AUTO follows the window: when a resize or a switch to / from full
  screen calls for another multiple (held 20 frames, so dragging an edge doesn't rebuild every
  frame), every render target is remade at the new size after the frame, its picture and alpha
  drawn across (`copy_ps`), depth cleared; the switch shows no blank frame (checked with 4x
  MSAA). A fixed multiple stays as chosen. Test hook: `NFL_RESIZE_AT=<frame>:<w>x<h>|full,...`. Present averages each window pixel's footprint
  when the picture is bigger than the window (up to 4 x 4 taps). Frame rate in the match
  script: 1x 59 fps median, 4x (2880x1920) 56, 6x 42 (this machine). Self-test readers sample
  the middle of each game pixel's block; at 2x / 4x the volume TENT case (a sample exactly
  between texels) and the anisotropic cube cases (footprints measured in game pixels) differ by
  design: run the self-tests at 1x.

- Aspect: `NFL_ASPECT` (the picture in the window, black bars around it). 16:9 also sets
  `RECOMP_VIDEO_WIDESCREEN=1`, the Xbox's widescreen setting: the game then makes a 720x480
  anamorphic device and lays out its menus, HUD and camera for 16:9.
- Antialiasing: `NFL_MSAA` = multisampled render targets (colour + depth), resolved into the
  texture whenever something reads the target (render-to-texture, present, screenshots).
  Capped at what the GPU supports.
- Anisotropic: `NFL_ANISO` = at least that many taps on samplers the game sets to linear
  minify + magnify (point-sampled and single-level reads are left alone).
- Window: `NFL_WINDOW=WxH`, `NFL_FULLSCREEN=1` (borderless, the display's size). The swap
  chain follows the window's pixel size.
- Sound off: `RECOMP_MUTE=1`.

Escape in the game goes back to the launcher: the process starts itself again with
`--launcher` and ends (the runtime maps the guest at fixed addresses and cannot start twice
in one process). The game never sees Escape. A save being written at that moment would be
cut short: leave saving screens first. `--no-launcher` skips it; scripted runs (`NFL_PAD_TEST`,
`NFL_SHOT`, the self-tests) skip it and keep their own environment. Tests:
`NFL_LAUNCHER_TEST=<s>[:<page 0-3>][:quit]` (KICKOFF or QUIT by itself), `NFL_LAUNCHER_SHOT=<bmp>`,
`NFL_WINDOW_SHOT=<frame>:<bmp>[|<frame>:<bmp>..]` (the window as shown, up to 8),
`NFL_SLOW_SHOT=<ms>:<prefix>` (the first 4 frames whose GPU span passed <ms>), `NFL_PRESENT_SYNC=1`
(present waiting for vsync, as before 2026-12-22), `NFL_ESCAPE_AT=<frame>` (an Escape press).

### From a disc image

The launcher takes the disc's image itself (`src/disc_image.inc`): on the GAME page, CHOOSE DISC IMAGE (or drop the file on
the window), then UNPACK. It is unpacked once (6.3 GB) into `game` beside the exe, or ANOTHER FOLDER, and the game runs from
there; the image isn't needed any more. An `.iso` of the game partition alone and one of the whole disc both work; `.zip`,
`.7z`, `.cso` don't. Only the original North American release is accepted, as an image or as a folder: the program is made
from that one's code (`check_xbe`). Test: `NFL_LAUNCHER_IMAGE=<iso>`, as if dropped on the window.

## Layout

- `src/d3d_hle.c`: the 16 D3D entry points replaced at a high level (CreateDevice, Swap,
  BeginPush/EndPush, vblank callback, ...). The game writes NV2A commands itself; EndPush
  walks them (following jumps) through the toolkit's executor (`nv2a_pb_exec.c`).
  D3D's software methods (NO_OPERATION 6 / 7 = InsertCallback: function in 0x1D8C,
  context in 0x1D90) are called here in push-buffer order.
- XNet: `XNetGetTitleXnAddr` / `XNetGetDebugXnAddr` (sub_00484EAB / sub_00484EB6) are
  replaced in `d3d_hle.c` with XNET_GET_XNADDR_NONE, and `RECOMP_ETH_LINK=0` is the default:
  no network card is emulated, and the stack's DHCP retries held the boot for about 20 s.
- `src/launcher.cpp`, `src/play_designer.inc`, `src/play_library.hpp`, `src/play_book.inc`: the launcher, the play
  designer, the playbook files, the exchange in the game.
- `src/create_plays.inc`: CREATE PLAYS in the game's own menu.
- `src/sync_test.inc`: records and replays a match (Sync test).
- `live/`: our server instead of Xbox Live, the part that is the same for every game (`live/README.md`); `src/live.inc`: NFL 2K5's part.
- `src/netplay.inc`, `live/net_link.c`: a match between two copies of the game (Play online, Two copies).
- `src/online_page.inc`, `src/net_overlay.cpp`: the launcher's ONLINE page; the messages over the game's picture.
- `src/prof.c`: the `NFL_PROF` sampling profiler.
- `src/gfx_d3d11.c`: the executor's back end (window, render targets per colour address,
  texture cache keyed by a hash of the guest bytes + palette, cube maps, states). The
  pixel shader interprets the NV2A register combiners from a constant buffer (stages,
  final combiner, per-stage constants; the toolkit's `nv2a_combiner.c` is the reference)
  over four texture stages (2D / projective, cube, pass-through, bump-env, dot-product and
  dependent stage modes, as the toolkit's software rasteriser draws them).
- `src/input_sdl.c`: SDL3 gamepads + keyboard behind `xbox_InputGetState`, read by the
  toolkit's USB (OHCI) model, which `main.c` starts (`xbox_OhciInit`).

## Defaults set in main.c

`RECOMP_HEAP_RECLAIM=1` (the game frees and reallocates its largest block),
`RECOMP_PB_EXEC=1`, `RECOMP_AC97_READY=1` (DSOUND needs the codec ready),
`RECOMP_USB=1` (controllers), `RECOMP_CONTIG_CONSOLE=1` (contiguous memory placed as on the
console: see Memory below).

## Toolkit changes made for this title (xboxrecomp)

- `kernel_thread.c`: cooperative NtSuspendThread / NtResumeThread. Win32 SuspendThread
  stopped the game's update thread (0x359B0) while it held locks (deadlock); a resume
  that came before a worker's self-suspend was lost (device worker 0x4D810 never
  finished its first request). Threads park at kernel calls; an early resume is kept.
- `recomp_types.h` (2026-12-24): RCPSS / RSQRTSS (and packed) are the exact quotient instead of the host's approximation,
  which differs between Intel and AMD (see Sync test). `RECOMP_APPROX_RCP` = as before.
- `kernel_bridge.c`: PsCreateSystemThreadEx honours CreateSuspended; suspension
  checkpoints around every kernel call; `g_bridge_thread_esp[]` (debug).
- `nv2a_pb_exec.c`: software-method hook (`nv2a_pb_set_swmethod_hook`); inline-array
  attribute sizes from `attr_elem_bytes` (S32K is 2 bytes a component).
- `xbox_memory_layout.c`: `RECOMP_CONTIG_CONSOLE` (opt-in): contiguous blocks placed top
  down and the image's pages never handed out, as on the console.
- `kernel_bridge.c`: `g_xbox_read_data_hook` (called after every file read; debug),
  `RECOMP_READ_STACK=<4 chars>` (host stack of reads starting with those bytes),
  `RECOMP_TRACE_SECTIONS=1` (XeLoadSection / XeUnloadSection).
- `apu_dsp.c`: DirectSound-layout stereo downmix, `RECOMP_APU_BIN_TRACE`.
- `nv2a_pb_exec.c` (2026-12-21): a batch's texture levels go by the format (swizzled / DXT
  keep FORMAT's MIPMAP_LEVELS, linear has one), not by a non-zero pitch: CONTROL1's pitch
  stays from the last linear texture and the NV2A ignores it for swizzled ones, so every
  stage that followed one reached the back end with one level (the fuzzy grass below).
  Test: `tests/nv2a_ffp_backend` contract test. `RECOMP_VSH_TRACE_TEX=<w>x<h>[:<n>]`.
- `nv2a_backend.h` / `nv2a_pb_exec.c` (2026-12-22): Nv2aRenderState carries SET_CONTROL0
  (`control0`), the polygon offset (`poly_offset_fill`, `_factor`, `_bias`) and the window
  clip (`window_clip`, `window_x0..x1`, `window_y0..y1`: SET_WINDOW_CLIP_TYPE inclusive with
  region 0, max inclusive, in real surface pixels; a zero region = no clip). Line quads face
  the side SET_CULL_FACE keeps. The D3D11 back end scissors to the window clip: the match
  confines its 3D scene to 40..679 x 16..463, and drawn past it the stadium backdrop (its own
  projection) won the depth test above the stands, the smeared band at the top of the field
  (`NFL_NO_WINDOW_CLIP=1` brings it back).
- `nv2a_pb_exec.c` (2026-12-27): the near plane triangles are clipped at is SET_CLIP_MIN
  (0x0394), as on the hardware, not c[59].z. This game keeps its own values in c[59]: the
  team select's 3D helmets could leave 0.97 there, and the names, arrows and uniforms, drawn
  at depth 0, were clipped away for the whole visit (pressing A on QUICK GAME within about
  1.5 s of the main menu appearing).

## Button icons

The game shows Xbox buttons. With a Nintendo Switch or PlayStation controller it shows that controller's instead
(`src/pad_icons.c`): B A Y X, L R ZL ZR, + -, or cross, circle, square, triangle, L1 R1 L2 R2 and OPTIONS / SHARE (PS4), their
symbols (PS5), START / SELECT (PS3). An icon stands for the button in the same place: the Xbox's A is the Switch's B.

- The launcher's CONTROLS page, `button_icons=` in `nfl2k5.ini` or `NFL_BUTTON_ICONS`: `auto` (the first controller
  connected, also when it is plugged in later), `xbox`, `switch`, `ps5`, `ps4`, `ps3`.
- The game keeps its buttons on four sheets, known by their texels. The renderer draws with a copy of the sheet, as much larger
  as the game is rendered, where the buttons are drawn over from shapes in the code; no picture is stored or taken from
  anywhere. A sheet that is missing would go on showing Xbox buttons (`NFL_DUMP_TEX=<dir>` finds it).
- Not changed: the pictures of a whole controller (team select, controller setup) and the training films.

## Debug switches (this project)

`NFL_TRACE_D3D`, `NFL_SHOT=<frame>:<file.bmp>,...` (+ `NFL_SHOT_RAW=1`), `NFL_TRACE_GAMMA`,
`NFL_GAMMA_SELFTEST=1`, `NFL_PB_DUMP=<span>`,
`NFL_PEEK=<va>[:n],*<va>[:n]` (+ `NFL_STACKS=1`: spawned threads' guest stacks),
`NFL_PAD_TEST=<ms>:<button>[:<hold>],...` (this and `NFL_SHOT` take up to 16 KB), `NFL_TRACE_PAD`, `NFL_CULL=1` (face culling as the title sets it; off by default),
`NFL_NO_WINDOW_CLIP=1`, `NFL_D3D_DEBUG`,
`NFL_PICK=<frame>[-<last>/<step>]:<x>,<y>` (every draw covering that pixel: textures with address /
filter, blend, depth, cull, CONTROL0, clip range, polygon offset, the covering triangle)
(+ `NFL_PICK_DUMP=<maxverts>`: all vertices of picked draws that small),
`NFL_DUMP_DRAW=<frame>:<t0 hex>` (all vertices of draws with that stage-0 texture),
`NFL_TRACE_CLEARS=<a>-<b>` (clears in those frames, after which draw),
`NFL_CULL_STATS=<frame>` (each draw's cull state and screen winding counts),
`NFL_TRACE_DRAWS=<frame>[:<count>]` (each draw's surface, vertex count, stage textures,
coordinate ranges per stage, blend / alpha test / depth state, each stage's levels / filter),
`NFL_SKIP_TEX=<va>,...` (leave out draws whose stage-0 texture is there),
`NFL_DUMP_TEX=<dir>` (each newly decoded 2D texture's top level as a BMP),
`NFL_GPU_SYNC=1` (wait for every queued GPU command), `NFL_GPU_FRAMES=<n>` (swaps ahead, default 1),
`NFL_TEX_STATS=1` (every 600 frames: texture_view calls, cache entries scanned, ms a frame), `NFL_FRAME_LOG=1` (per frame: `[GAMEF]` game frame time / waits / vblanks a frame, `[GPUF]` GPU thread
push / clear / present / idle ms and program batches, vertices, triangles),
`NFL_ICALL_STACK=1` (host call stack at each unresolved indirect call),
`NFL_TRACE_RC` (each distinct combiner program once), `NFL_TRACE_DECODE` (each texture
decode), `NFL_TRACE_TEXSTATE` (each distinct format / size / levels / filter / CONTROL0),
`NFL_CHECK_MIPS` (mip levels against their parent), `NFL_OLD_TEX_FILTER` (trilinear,
no bias or clamps), `NFL_PROF_TOP=<n>` (profile lines, default 12), `NFL_RC_DEBUG=1..4` (draw texel 0 /
vertex colour / combiner RGB / combiner alpha). `NFL_PROF=<s>[:<period>]` samples every
thread and prints the busiest functions by name (+ `NFL_PROF_STACKS=1`: inclusive counts
from unwound stacks; `NFL_PROF_TID=<tid>`). The first picture comes at about 2 s, then
the legal screen holds 5 s (the game's own timing); pad tests that should reach the menu
press START from about 12000 ms. `RECOMP_NO_COMBINERS=1` falls
back to texel x diffuse.
A quick game to kickoff (about 55 s): `NFL_PAD_TEST=12000:START:300,15000:A:300,18000:START:300,
21000:A:300,25000:START:300,29000:A:300,33000:A:300,37000:A:300,41000:A:300,45000:A:300,49000:A:300`.
Audio: `RECOMP_AUDIO_WAV=<file>` (the exact 48 kHz stereo stream sent to the device),
`RECOMP_APU_BIN_TRACE=1` (RMS of each mixbin once a second), `RECOMP_APU_TRACE=1` (per
voice), `RECOMP_APU_RING=1` (streamed-buffer underruns), `RECOMP_MUTE=1`.
Toolkit: `RECOMP_XF_THREADS=<n>`, `RECOMP_XF_STATS=1` (batch / distinct vertex counts),
`RECOMP_VSH_BATCH_CHECK=1`, `RECOMP_TEX_HASH_MEMO=0`, `RECOMP_TEX_FAST_DECODE=0|2`,
`RECOMP_TRACE_SUSPEND`, `RECOMP_PB_EXEC_VERBOSE`, `RECOMP_WATCHDOG_SECS`,
`RECOMP_WATCH=<va>`, `RECOMP_INPUT_DIAG`, `RECOMP_USB_STATS`.
Speed (2026-12-22): `RECOMP_BACKEND_INDEXED=0`, `RECOMP_BV_DIRECT=0`, `RECOMP_FAST_ASSEMBLY=0`,
`RECOMP_XF_FIRST_ALONE=1`, `RECOMP_DELAY_WAKE=0`, `RECOMP_XF_PIPELINE=0` turn each change below off; checks
`RECOMP_INDEXED_CHECK=1`, `RECOMP_FAST_ASSEMBLY_CHECK=1`, `RECOMP_XF_PIPELINE_CHECK=1`; `RECOMP_TRACE_DELAY=1` (guest delays by
interval: calls, real ms each). `NFL_FRAME_LOG=1`'s `[GPUF]` lines now end with the GPU thread's split
(`xf` transform, `asm` assembly, `be` back end, ms). Profiler: `NFL_PROF_STACKS=gpu` (GPU thread
only) / `sleep` (samples in NtDelayExecution only), `NFL_PROF_STACK_FROM=<s>`,
`NFL_PROF_CALLERS=<fn>[,<fn>]` (each one's callers).

## The stadium's video screen (2026-12-24)

It flickered between a flat grey and a lighter one (or half a picture) on every other frame. The game hands D3D two
frame buffers (0x83878000 / 0x83710000), and Swap rotates them; the game keeps the same rotation (0x28D90) and draws
the video screen with the previous frame's buffer as its texture. The port drew every frame into the first buffer, so
half the reads found the frame being drawn and half found memory nothing had drawn into. Now `rotate_buffers`
(d3d_hle.c) does what Swap does at 0x424640, and the buffers share the one depth surface. The screen shows the last
frame, steady; frame times are unchanged. `NFL_ONE_BUFFER=1` brings the old way back.

## The window's thread and the log (2026-12-23)

Started from the launcher the game was black for ~14 s and "not responding" for as long as it ran: the launcher made the
window on WinMain's thread, but the events were polled on the GPU thread, which gets none of that window's messages.
Now WinMain's thread keeps the window and only pumps its messages; the game runs on its own thread (`run_game`,
main.c) and `pump_events` takes the events out of SDL's queue.

The black time was printing: ~4500 lines at ~3 ms each into the console window. The exe has no console any more; the
output goes to `nfl2k5.log` beside it (the designer's window: `nfl2k5_designer.log`), or where it is redirected.
Check starts from the launcher without redirecting (`Start-Process`), not only with a redirected log: that hid both.

## Live scores ticker (2026-12-25)

GAME page, LIVE SCORES TICKER (`ticker=1`, off by default; `NFL_TICKER=1`): this week's real NFL games under the picture, laid out like
the BottomLine of ESPN's broadcasts from 2014 to 2018. `src/ticker.cpp`. The picture gets a little smaller; nothing of it is covered.

- Scores: `site.api.espn.com/.../nfl/scoreboard`, the data behind espn.com/nfl/scoreboard, every 30 s while a game is on, else every
  15 minutes at most and at the next kickoff. It is not an official interface: it can change or stop, and then the ticker says so.
- Logos: ESPN's picture server, at each start. They belong to the teams and ESPN: they are not in this repository and not kept on disk.
- Games on now come first, then results, then the ones to come (kickoff in the PC's own time zone). A score that changes is shown at once.
- Test: `NFL_TICKER_FILE=<json>` in place of the address, read every 2 seconds.

## Play designer (first version, 2026-12-23)

Launcher page PLAYBOOK (`src/play_designer.inc`, data in `src/play_library.hpp`). CREATE copies a team's
playbook from the archive under a new name and opens the designer; the chosen book goes into the game at
KICKOFF. Offence: pick a formation and play, click a receiver, drag the circles on his route (it snaps to the
directions the game knows, whole yards), change / add / remove cuts. Defence: give a defender a rush (drag the
gap), a zone (drag the place; the zone id follows from it) or a receiver to cover man to man (MAN, then a number on
the field or the list). UNDO (Ctrl+Z), reset of a player or a play,
saved after every change. Books: `<exe>\playbooks\<name>.pb` = the 78768-byte playbook + 32 bytes {"NFLB",
version, CRC-32 of the original's body, team}. The disc's files are only read.
- `playbook=` lists the books in use, one per team at most (`|` between them). `playbook_teams=own` replaces only
  the books the copies were made from (found by that CRC); with `all` the other teams get the first one. The game
  reads the list and the files each time it loads a playbook (`NFL_PLAY_BOOK=ini`), so changes made while it runs
  are in the next game or practice.
- Play names: the PLAY NAME box on top of the right panel (letters, digits, space - ' / :, at most 25 as in the
  game's own; over about 20 the play card cuts the ends off). ORIGINAL NAME and RESET THIS PLAY put it back.
  A name goes into the places of the renamed plays' old names or the free end of the file; at least 79 names
  of 25 letters fit in any book, all plays with names no longer than the old ones.
- The game looks a few plays up by name (E0B80), only in the tutorials (table 004FA1D8), the reference
  screens and kick-offs; those are not in the team offences / defences the designer edits. The three books that
  are no team's (PRACTICE = the tutorials', reference, Editor) are never replaced, also not by `all`.
- Man coverage: receivers 1-5 from the left as the offence lines up (backs included), the nearest wide receiver /
  tight end / back, their best receiver, or automatic. The marks on the field are an order, not places. Picking one
  ticks "Allow double team": without it a defender whose man is taken is given another one, and corners and safeties
  choose before linebackers. Motion before the snap can make the game swap men (seen once).
- Formations: MOVE PLAYERS (under the formation list) drags the players instead of their jobs, for all plays of that
  formation. Whole feet, 48 to each side, nobody within a yard of another. Offence: the five backs and receivers, on
  the line or 3-25 feet behind it (quarterback and linemen stay: snap and blocking are made for their places); the
  gold circles of the chosen one are where he goes in motion, draggable where the original has them. A changed
  offence without seven men on the line gets a warning (all but one of the 995 original ones have seven; the game does
  not call it). Defence: all eleven; the places of their shifts move along. The game itself still moves some
  defenders before the snap to face the receivers they cover. RESET THIS PLAYER, RESET FORMATION, UNDO.
- New plays: NEW PLAY copies the shown play to the end of its formation's list ("New Play 1" ...; rename and change it
  like any other). The copy keeps the original's kind (run / pass, blocking), so start from a play of the kind wanted.
  REMOVE takes the shown play out of this formation (a new one is gone, UNDO brings it back); original plays stay under
  REMOVED at the end of the list, a click puts them back. Limits: 36 plays in a formation, 270 in a book, of which 256
  offence + defence (the game's play history keeps the number in one byte), step and name room as before. Many teams'
  books are full as they come: remove plays first (one that several formations list only makes room when it is out of
  all of them). A formation keeps three plays, a defence three front and three coverage calls.
- A book with plays added or removed gets its table laid out anew by `save` (`build_table`): offence and defence first,
  new ones after them, special teams last, plays in no list dropped (the computer coaches search the whole table);
  the three quick audibles of a formation and the ten default audibles (0x6C) follow their plays or pass to one of the same kind.
  Such a file has 548 more bytes after the 32: {"SLOT", count, per play the original's number, + 0x8000 = copied from}.
- The computer teams call new plays too. The game fills a last page of fewer than three plays by repeating them
  (also with its own books: the 8 fronts of San Francisco's 4-3).
- Runs ("run" in the list): NEW RUN adds a plain run to the formation (handoff to the deepest back, drive blocks), or
  change one of the game's. Ball carrier: drag the circle he runs to (then he turns upfield), or let him follow a
  blocker; handoff / toss / stretch / counter / draw; which back. Blockers: drive, zone, hook, pull, lead, downfield,
  dragged to their place. The hole number, the side the quarterback turns to and the play's toss flag follow by themselves.
  Resetting the carrier or the quarterback resets both (one job without the other would be no play). Locked: who has the
  ball in reverses, flea flickers, options and runs with a fake or motion first, and pass protection.
  Runs are often shared by several formations; a change shows in all of them. The game flips some calls: then the run
  goes to the other side with everybody mirrored. When a person has the ball he runs where he likes, the blocks stay.
- Not in this version: new formations, special teams, and
  routes with a block or a pause in them (drawn, locked). A front call's defenders and a coverage call's are
  edited in their own call; the other half's players are grey.
- Tests: `analysis/plays/play_library_test.cpp` (34 books: unedited save = the original bytes; random edits
  saved and read back; man, zone and rush) `play_names_test.cpp` (random names, full books) and
  `play_spots_test.cpp` (2456 random moves over the 34 books, saved, read back, reset to the original bytes),
  `play_new_test.cpp` (plays added, removed, put back; undone = the original bytes) with `new_check.py` (reads those files by the
  game's rules, apart from the library). `play_runs_test.cpp` (runs changed and made in all
  34 books: every changed job has only step sequences the game's own plays have; undone = the original bytes); six kinds of new
  run in practice, three matches of 235 s with nearly every run changed: the computer teams call them and follow them.
  `mk36.cpp` / `mkall.cpp` make a book with 36-play lists / mostly new plays: Full
  Scrimmage (last page, new route and new zone called and run) and three match runs of 230 s. `NFL_LAUNCHER_MOUSE` (launcher.h) scripts the mouse. In the game: a 15-yard in and the
  untouched routes match the play card and are run (Offense Only); "Weak Crash 1" with a right-corner rush and
  a linebacker sent to deep right match the card and are played (Full Scrimmage); the own-team rule in
  Washington at San Francisco; every man choice checked with `NFL_TRACE_MAN` in Full Scrimmage and a match;
  moved spots with `NFL_TRACE_SPOTS=1` (where everybody stands before the snap and in play, and which plays were called): line-up, motion, flipped. Pictures: `analysis/plays/designer_*.png`.

## Create plays in the game's menu (2026-12-23)

GAME MODES has a seventh row, CREATE PLAYS: the game's team list, then OFFENSE / DEFENSE, then the designer in a
window of its own while the game goes on (`src/create_plays.inc`; `nfl_designer_run` in `src/launcher.cpp`).
`NFL_NO_CREATE_PLAYS=1` leaves the menu alone.
- The window is this exe again, `--play-designer=<game's process id>`; team and side go through shared memory
  (`NflDesignerLink`), so choosing again changes over the open window. It opens on another screen when there is one
  (untested: one screen here), else in front of the game, and closes with the game. It opens the team's book in use,
  else another one of that team, else a new copy named after the team, which becomes a file and goes into use with
  the first change. `--play-designer=SF[:def]` opens it without the game.
- The game's menus are data. The menu stack (ecx everywhere) has its depth at +0x100, entry n at n x 8. A menu:
  +0 title, +4 events, +8 procedure (F3E90 rows, F3FC0 options, F40F0 list, F3DA0 custom), +0x10 rows, +0x14 list,
  +0x18 texture name, +0x28 flags (0x10 = B goes back). Rows, 0x34 bytes: type (0 opens the menu at +8, 1 replaces
  with it, 3 = end, 9 calls +0x28 (ecx stack, edx entry; edx + 4 = the row)), +4 text. Events: {number, steps} pairs;
  a step, 0x24 bytes: kind (1 calls +4 with ecx = stack, 0 = end). Events used: 2 left, 3 shown, 6 other row,
  8 every frame, 11 Start, 12 A. 6E390 opens a menu, 14D390 plays a sound, F3250 the list's chosen object.
- The rows are a copy of 501460 with one more, put in at 5015DC; the team list is a copy of "Favorite Team" (5225E8)
  that does not set the favorite; the side menu a copy of GAME MODES (5015CC). They live in the last page of the push
  buffer's block, so the game's memory is as before. Their functions have addresses in padding (1425A4..), found by
  `recomp_lookup_manual`.
- Checked in the game (16:9 and 4:3, windowed and full screen): row, list, B back, TOURNAMENT as before; a play
  renamed while the game ran is on the play card of the next scrimmage; with 32 books in use each side got its own.
  Pictures: `analysis/plays/create_plays_*.png`.

## Test a play

In the designer's window opened from the game, the strip under the field picks the other team, its formation and its
play (own offense: their front and coverage; own defense: their play, and the other half of the own call). TEST saves
the book and starts a full scrimmage with both plays called, both teams at the line and 40 seconds on the play clock,
in about half a second: from the menus or again out of a practice (paused too). It is refused in a match, a season or
any other menu, which it would throw away. After every play the game lines up for the same one again.

Meanwhile the field shows the 22 players and the ball as the game has them, with their ways since the snap, over the
drawn play. EDIT THE PLAY and LIVE VIEW change between the two.

- `src/play_test.inc`: the game's half. `pt_run` starts the scrimmage: once a frame, from event 6 of the four menu
  handlers (`recomp_lookup_manual`); menu changes from inside Swap hang. `pt_watch` writes each frame into the shared
  memory (`NflDesignerLink` in `launcher.h`, the last 64 frames). The ball is at `0xBE5B70`.
- `src/play_tester.inc`: the designer's half.
- `sub_0020A240` (which formation a play is called from) is replaced: many plays are in several formations and the game
  takes any of them; a test needs the one shown. The game's own is kept as `sub_0020A240_gen` (`d3d_hle.c` names it for
  `--exclude-manual`, as with `sub_000FDBC0`).
- Tests: `NFL_TRACE_PRACTICE=1` (states, calls, clocks), `NFL_DESIGNER_SHOTS=<first ms>:<step>:<count>:<path>%03d.bmp`.

## Sync test (2026-12-24)

Online both sides run the whole match and exchange the pads only, so the same pads must give the same match on every PC.
`src/sync_test.inc` checks that (off unless asked for):

- `NFL_SYNC_RECORD=<file>` writes every tick's pads and checksums (random numbers, play state, ball, players, clocks,
  screens, play calls, teams); `NFL_SYNC_PLAY=<file>` plays them back and compares; `NFL_SYNC_TICKS=<n>` ends it;
  `NFL_SYNC_TRACE=<a>:<b>` lists who draws random numbers, the waits and the match's settings in those ticks.
- Use an empty `RECOMP_SAVE_DIR` for each run. The start-up movies are outside the ticks: skip them in a playback with
  `NFL_PAD_TEST=6000:START:200,8000:START:200,...` (those presses do not reach the match).
- As online: fixed ticks, an agreed seed for the match's generator (`0xE5FCA0`), and loading that ends on an agreed tick
  (`0x70920` / `0x70950` / `0x70970`). The second generator (`0xB12680`) is scrambled when the match loads.

Results, a quick game of 18000 ticks (5 minutes, 10 plays), on one PC (Ryzen 9 3900X): the same in every playback, at 1x to
4x resolution, with and without antialiasing, resized, 4:3 and 16:9, three copies at a time.

- State from before the match counts: the time of day (`0xE60184`) is drawn at power-on and the weather used it.
- `rsqrtss` is an approximation and differs between Intel and AMD. Played back with other last digits, the ball is
  elsewhere during the first play and then the players, while the random numbers stay the same: the game's own check (one byte of the
  generator a tick) does not see it. It is exact now (toolkit, `recomp_types.h`).
- The C library's FMA3 versions of sin, cos... are off (`main.c`; `NFL_FMA3=1` leaves them). No difference was seen.
- Not checked: a second PC; other Windows versions (sin, cos, atan2... come from Windows' `ucrtbase.dll`); a whole match.

## Play online (2026-12-24)

Launcher page ONLINE: two PCs on one network play a match, without Xbox Live or a server.

1. One player presses HOST A MATCH and gives the other the address shown (UDP port 32000 unless changed). If Windows asks,
   the game has to be let through the firewall.
2. The other types it under JOIN; the last five addresses are kept.
3. Once connected, the game starts on both. Go on to the main menu as usual; the match begins there by itself when both are in
   it. A line over the picture says who is waited for; the pads do nothing in the main menu meanwhile. Escape cancels.

- The host sets the quarters (1 to 15 minutes) and the difficulty; everything else is the game's standard options, and the disc's
  rosters. Own settings come back after the match.
  A host with sliders of their own plays at the standard level: only the level is sent.
- Custom plays, the designer's Test button and its live view are off until the match is over.
- Refused, in words, on both sides: another version of the port (`NP_PROTOCOL` in `src/netplay.inc`: one more for every
  change that makes a match come out differently, or its packets), another `default.xbe`, other data (size and 64 pieces of each
  file of `vc_53450030`: a small change may slip through; the checksums during the match then end it). A third player
  is told that the host is playing.
- The connection opened in the launcher stays open while the game loads (`live/net_link.c`, a thread of its own). Whoever leaves
  before the match: the host waits for somebody again, the guest is told.
- Tests: `NFL_NET_FAKE=version|game|data`, `NFL_NET_SCRAMBLE=1` (one side: other settings than usual), `NFL_LAUNCHER_MOUSE`.
- The game knows the players of a match by their names; two of the same name fell out of step (one side skipped a scene before the
  other). The guest's name then gets a 2 on both sides (`np_players`).
- Known: without a saved profile the game opens its name keyboard in the main menu; the match starts over it, and it cannot
  be filled in while waiting.

## Our own server instead of Xbox Live (2026-12-24)

`fourthdown-server` (built with the game, or alone and for Linux from `server/`; its guide is `server/README.md`) answers what the
game asked Xbox Live. Launcher page ONLINE: SIGN IN WITH DISCORD (or a name, if the server wants no more), KICKOFF, then XBOX LIVE in the main menu. The menus are the
game's own, unchanged. HOST and JOIN above work without a server as before. The server is
`majesticjupiter.com` (`NFL_SERVER` in `src/launcher.h`); `server_override=<address[:port]>` in `nfl2k5.ini` uses another.

- Works: sign-in, Quick Match, OptiMatch, Create Match, the challenge, friends, invitations, the player's card, records of ranked
  matches, leaderboards, the latest news (the server's `latestnews.txt`, in ONLINE DESK), signing out and in, pausing and leaving a match, coming back to the menus afterwards.
- Empty or refused, in the game's words: messages, downloads, leagues, guests, voice.
- The game's side is in two parts: `live/` for every game (its guide, also for adding a game: `live/README.md`), `src/live.inc` for this one.
- `live/live_proto.h/.c`: the messages, their seals (HMAC-SHA-256), sending again what was lost. The game and the server share it.
- `live/live_link.h/.c`: the game's connection to the server, a thread of its own. The player's key: `nfl2k5_online.key`.
- `live/live_discord.h/.c`: the launcher's Discord sign-in: opens the browser, waits for it on 127.0.0.1:32101 and hands the one-time code to
  the server, which asks Discord (`server/discord.cpp`). Tests: `NFL_DISCORD_TEST=http://127.0.0.1:<port>` (`FOURTHDOWN_DISCORD_TEST`
  for the server) a stand-in, `NFL_DISCORD_BROWSER=<file>` the page's address into a file.
- `live/live_xbox.inc`: Xbox Live's library functions, answered from that. Which of the game's functions they are (0x499xxx to 0x4A6xxx), and
  those that only fail, is the table at the end of `src/live.inc`. A challenge accepted leads to `nl_open_met` (`net_link.c`): both PCs learn from the server where the other one is and
  try each other's addresses; after a while without an answer the match goes through the server. From there on it is the same match as
  with HOST / JOIN (`netplay.inc`).
- Leaderboards (ONLINE DESK, `sub_0049A348` / `sub_0049A357`): the game's own five, 25 players a page. What they show is in the records that
  the game sends after a ranked match anyway; the server sorts them by value 0xFFFE of each. For Passing, Rushing, Defense and Special
  Teams the game adds up points of its own in it. For NFL Overall it sends record type 0x8005 instead: who beat whom and how much it counts
  (less for the winner of a match that was cut short), which Xbox Live made a chess rating (Elo) of. Ours is made in the server (`rate`):
  start 32000 (the game's own value for somebody without one), step 640, width 8000. That is chess's 1600 / 32 / 400 times 20: a choice,
  Xbox Live's numbers are not known. A tie or a lost connection changes nothing. The player's card shows the place in NFL Overall.
- A failed "read" never shows in the menus: a record that stays 0 for everybody was one function too many among those that only fail
  (0x49A339, asked after the read is done).
- The game draws no bar for a ping of 0 ms.
- "Go to the Xbox Dashboard" (`xdk_XLaunchNewImageA` without a program) ends the game and opens the launcher, for an account on its
  ONLINE page.
- A failed message looked like a sent one after "Sending Message."; `sub_002C3330` now makes the game say that it could not be sent.
- A tie counts as a "drop" for both: the game's own rule (0x12A4E0 leaves the result empty).
- Tests: `NFL_LIVE=<address>` and `NFL_NET_NAME` (what the launcher sets), `NFL_LIVE_TRACE=1`, `NFL_NET_RELAY=1` (never direct),
  `NFL_NET_BIND=127.0.0.1`, `NFL_NET_CLOCK=20:4 NFL_NET_LEAD=7` (a short match with a winner).
- Settings: `NFL_LIVE=<address[:port]>`, `NFL_NET_NAME=<name>` (the launcher sets both). Tests: `NFL_LIVE_KEY=<file>`,
  `NFL_LIVE_TRACE=1` (records, a match's details), `NFL_LIVE_QUARTER=<minutes>` (both the same), `NFL_NET_RELAY=1` (through the server),
  `NFL_PAD_FILE=<file>`: a pad driven from outside while the game runs, a line each: `<button>[:<ms>]`, `wait:<ms>`,
  `shot:<file.bmp>`, `random:<number>` (presses anything; 0 = off), `quit`.
- The server is for several games: what is particular to this one is in `server/games/nfl2k5/game.txt`; the sign-in says which game it is
  (`live_game` in `src/live.inc`, the title id). Records, leaderboards, matches and news are apart for each game, names and friends are shared.
- The server is tested from outside with `python server/test_server.py <program>`.

## Two copies (2026-12-24)

A match between two copies of the game over UDP, started by settings (tests). The
game's own online play does the work: both run the whole match and exchange the pads. To try it on one PC:

    set RECOMP_SAVE_DIR=<folder 1>  &  set NFL_NET=host:32000            &  nfl2k5.exe --no-launcher
    set RECOMP_SAVE_DIR=<folder 2>  &  set NFL_NET=join:127.0.0.1:32000  &  nfl2k5.exe --no-launcher

Go to the main menu in both and wait: the match starts by itself.

- `live/net_link.c`: the connection (Winsock): hello, the host's offer, then packets with the host's secret number, from the
  one opponent only. Test settings, on what a side sends: `NFL_NET_DELAY=<ms>[:<up to so much more>]`,
  `NFL_NET_LOSS=<percent>`; `NFL_NET_BIND=127.0.0.1` keeps it on the PC (no firewall question).
- `src/netplay.inc`: answers the game's few Xbox Live functions while a match of ours is on (match socket `0x3D1350` ..
  `0x3D1520`, sign-in, table of players), fills in the agreement (`0xC893A0`) and starts the match as an accepted
  challenge would. Every packet's shape is checked before the game sees it (`np_sound`).
- The game compares one byte of the random numbers a tick. Our layer also compares checksums of random numbers, play state
  and score, ball, players, clocks and settings, and ends the match when they differ (`NFL_NET_KEEP=1`: goes on).
- Other test settings: `NFL_NET_PORT`, `NFL_NET_NAME`, `NFL_NET_AFTER=<ms>`, `NFL_NET_QUARTER=<minutes>` (the host's),
  `NFL_NET_LEAD=<points>`, `NFL_NET_CLOCK=<seconds>[:<quarter>]` (both the same), `NFL_NET_DUMP`, `NFL_PAD_RANDOM`
  (somebody who presses anything). `NFL_SYNC_TRACE` works here too.

What it needed besides:

- The game stood still 922 s after start-up, offline as well: the 60 Hz clock (`vblank_thread`) passed 64 bits.
- Lines of the commentators are chosen with the match's random numbers, by conditions on what they said before
  (`0xB607B0`..). After an earlier offline match one side remembered something: another number of draws, another match. The
  game resets that at start-up only (`0x83020`); it is now done before every online match.
- After the final whistle the menu takes only pads that are signed in (`0x29A570`): without an answer nobody could leave.
- After a lost connection the game goes to its title, not the main menu.
- The main menu alone for 30 s goes to the title and a computer's match (`0xAE3A28`); held while waiting for a player.

Checked on one PC, whole matches with 1-minute quarters unless noted, both sides pressing random buttons:

| Match | Ticks | Score | Result |
|---|---|---|---|
| clean | 34,685 | 3-0 | no difference, both back in the main menu |
| 60-90 ms delay each way, 2% lost (ping about 200 ms) | over 45,000 | 5-0 | no difference to the final whistle, both left the end menu |
| after an offline game on one side | 33,962 | 3-0 | no difference, both back in the main menu |
| 5-minute quarters | 121,300 | 0-0 | no difference; stopped by the test's 45 minutes in the fourth quarter |
| one side 16:9 with 149 other settings; 40-70 ms delay, 5% lost | 41,800 | 0-0 | no difference through four quarters, stopped in overtime |

The lead comes from `NFL_NET_LEAD=3`: without it random play ends 0-0 and goes on in overtime. Quitting from the pause
menu, closing the window and killing one copy all end the match for the other side, which can then play on offline. The
stage 1 recording still plays back the same (18,000 ticks). Not tried: two PCs, a real network, other settings or teams.

## Playbooks (one-route test, 2026-12-23)

`NFL_PLAY_BOOK=<file>` (`src/play_book.inc`) replaces the team playbooks the game loads, in memory only: with a
plain 78768-byte file every team's, with a designer file its own team's (`NFL_PLAY_BOOK_ALL=1`: every team's). Tools: `analysis/plays` (`arc.py` archive reader, `pb.py` parser,
`edit.py` gives a player a new route; `PIT.pb` / `PIT_edit.pb`; pictures `route_test_*.png`).

Archive `vc_53450030/0..F`: u32 count (4323), 0, 16 parts, then u32 part sizes in sectors at 0x0C, then at
0x9C {CRC-32 of the upper-case UTF-16 name, bytes, first 2048-byte sector over all parts}. Playbooks are
`<team>-pb.iff`, plus GEN, WCO, Editor (the manager's starting book) and reference.

Playbook (stored pointers = target - field address + 1): 0x50 name pool, 0x54 formations (max 50),
0x58 plays (max 270), 0x5C packages, 0x60 steps used (room for about 3500).
- Formation, 0xB4 bytes at 0x154: name, +4 flags (bit 20: may be flipped), +8 the receiver buttons A B X Y L ->
  player, from +0x1A eleven 14-byte spots: a byte (not decoded), a byte whose high half is the partner whose place he
  takes when flipped (11 = none), then x and depth as three s16 each, centimetres; + x is the offence's left.
  The three are NOT hash marks: 0 = the line-up (and all play art), 1 / 2 = where he goes in motion to the left /
  right, for a defence the shifts; the same as 0 when he has none. The game keeps each player's current one in bits
  6-7 of [player + 0x20] + 0x420 (set at 0028A1BC); reader 00190520, placed on the field by 00190E00.
- Formation play list, 0x50 bytes at 0x247C: 36 u16 (low 9 bits = play, 0x1FF empty).
- Play, 0x60 bytes at 0x341C: name, flags, eleven {u32 assignment (low 4 bits = number of steps), steps}.
  Step lists are shared between plays: a changed route needs its own list after the last used step.
- Step, 8 bytes at 0x9AFC: opcode, flags (4 first after the stance, 2 last), 0, 0, u32. 0x01 stance.
  0x12 run (reader 002B60A0, play art 00182110): top byte = 64 + feet, low 4 bits = direction, in or out from
  the player's side of the ball: 0 up, 1 / 2 / 3 = 30 / 45 / 60 degrees in, 4 in, 5 out, 6 = 45 out, 7 comeback,
  8 curl, 9 swing (feet + = the offence's left), 10 / 11 stop and turn out / in. Bits 20-23 speed (15 normal).
  Per-opcode functions: 005210A0 + 20 x (opcode - 2) = {flags, read, write, art, other}.
  Runs: quarterback 0x01, 0x03 (takes the snap), [0x04 drops back], 0x13 hands off: bits 0-3 to whom, 4-7 how (0 handoff,
  1 toss, 2 reverse, 3 shovel, 4 draw, 5 counter, 6 toss counter, 7 sprint, 8 stretch). Carrier 0x01, 0x16 takes it (bits
  28-31 hole 1 far left .. 8 far right, 4-9 tenths of a second he waits, 0-3 side), 0x15 runs to a place (24-31 feet left +
  0x80, 16-23 feet upfield + 0x40, 14-15 from the ball / himself / the block of player 4-7, his step 10-13).
  0x11 block: bits 0-4 kind + 10 x variant (0 drive, 28 zone, 5 hook, 12 pull, 14 lead, 13 downfield, 1 pass protection), 5
  = the place counts from himself, 6-11 tenths he waits, 14-15 turns his man left / right / neither, place as in 0x15.
  Play flags bit 25 = toss. The kinds' names are read off the plays' names and what they do, the game has none.

Test: "50 Z Quick Out-n-Up", left receiver -> up 5, in 7, up 15 yards. The play-call art shows it and the
receiver runs it, in Offense Only practice and in a match (Arizona, first and 10). New plays: see "Play designer".

Defence (one-defender test, 2026-12-23). A defender has a stance step (0x1B, or 0x01 for "see the front
play") and one job step; his assignment word carries the kind and must match it:
- 0x0B rush (word ..B11022): 02 00 00 <lane>, or 01 00 00 80 as in "Weak Crash 3". Bits 27-31 = the gap,
  17 places from table 00520FE8: 0 = 22.5 feet right, 8 the centre, 16 left (17 = none).
- 0x0D zone (..B102A2): u16 zone id (bits 8-11 the area: 4 hook, 5 / 6 flat left / right, 8 deep middle, 9 / 10 deep outside
  left / right, 11 deep half; bits 0-7 two more fields, taken from the game's own books), depth byte = 64 +
  feet, side byte = 128 + feet from the middle, + = the offence's left (reader 002B54E0).
- 0x0E man (..B108A2). Bits 16-19 = who (handed out before the snap by the routine around 001A1F20, picker 0019EDD0,
  receiver table BE4C10 sorted across the field): 0 the game matches him up, 1-5 the offence's slot 6-10 (not in any
  book), 6-10 the receivers in order (6 = the offence's far right, 10 = far left; mirrored with the play), 11 / 12 /
  13 the nearest free back / tight end / wide receiver, 14 the best one (chosen first). Then safeties and corners
  (three rounds: position 18, the backs, the rest). Bit 28 = may be the second man on a receiver. Bit 0 press, bits
  4-11 = 64 + feet off him, 12-15 probably the side he plays on; 24-27 other than 0: the coach's own matchups are
  not looked at; the rest only in calls that join man and zone. `NFL_TRACE_MAN=1` prints who has whom (zone defenders
  too: the receiver they watch), `2` also the distances during the play.
A coverage call is played with a front call ("Base", "Razor Left"): linemen with 0x01 steps take theirs
from the front. `edit.py`: `set_job`, `rush`, `zone`.

Test: 3-4 "2 Soft", left cornerback (player 9; originally a short outside zone).
- `PIT_blitz.pb` (rush copied from "Weak Crash 3"): art shows the rush arrow; practice and a match (Denver):
  he leaves his receiver and rushes. No sack was his.
- `PIT_zone.pb` (new values: 25 yards deep, middle; no original play has that depth): art and practice show
  the drop to deep middle. Not shown in a match (the one try was a running play).
Pictures: `analysis/plays/defender_test_*.png`.

## Memory

The game sizes its memory arena at boot as the largest contiguous block it can get (it
probes down from 64 MB in 4 KB steps at 0x206C3, then keeps all but 2 MB); its main heap
(0xB04E24) is what is left of that arena after the boot pools. Match setup (0x84EB0) then
takes the largest free block minus 128 KB, at most 1.5 MB, for two heaps (0x12573B: 1.31 MB,
then the rest at 0xBB74B0, where the commentary director, a 73,680-byte DRCT resource, is
loaded). Nothing the game loads differs from its data; the arena was what came out small:
- the boot device (640x480) was never freed: the game releases it just before the probe,
  and D3D's final Release frees the push buffer and surfaces (`d3d_hle.c`, 3.4 MB);
- the second device (720x480) brings its own frame buffers (BufferSurfaces /
  DepthStencilSurface, from the top of the arena); the HLE allocated 2.7 MB more;
- the toolkit placed contiguous blocks bottom up with a reserve at 15-16 MB, so the arena
  could not start below 16 MB: 1.2 MB less than the console's space between the image and
  the top. `RECOMP_CONTIG_CONSOLE=1` places blocks as the console does.

Before, the main heap had 1.40 MB free at match setup, the second heap got nothing, the
DRCT buffer was NULL and its load never completed: loading stopped before kickoff. Now
2.6 MB are free and the match loads. The kernel's own pages are not modelled, so the arena
is a little larger than a console's. The HLE's push-buffer ring is 1 MB (the game asks for
64 KB), inside the 2 MB the game leaves free.

## Status (2026-12-20)

Boots, plays the intro movies and title screen, Start / A reach the front-end menu
(textured 3D studio, readable text, button icons); left alone, the attract demo plays
real gameplay. About 58 fps in the menu (280 draws a frame). Nothing on the open list.

Display gamma (2026-12-20): the game calls `D3DDevice_SetGammaRamp(2, ramp)` every frame,
always with the same ramp (32 -> 14, 64 -> 49, 128 -> 118, 224 -> 221, 255 -> 255: darker
shadows). The HLE kept it but nothing used it. The present blit now looks each displayed
8-bit value up in that ramp per channel, as the console does at scan-out (a 256 x 1 texture,
uploaded when the ramp changes; a filtered value between two levels lerps between their
entries). Flag 2 (immediate) and 0 (next vblank) both take effect at the next present.
`NFL_SHOT` files are written with the ramp applied (what the viewer sees); `NFL_SHOT_RAW=1`
keeps the target as drawn. `NFL_GAMMA_SELFTEST=1` runs the blit on every 8-bit value with a
non-linear ramp and checks all 768 outputs (`[GAMMATEST] all ok`). `NFL_TRACE_GAMMA` prints
each SetGammaRamp. The old open item "gamma, the MMIO register at 0xFD68084C" was a mislabel:
only sub_00033DF0 writes 0xFD68084C (a 24-bit colour, then 0, from sub_00029560 around a
timed wait), sub_00029560 has no caller in the recompiled code, and no run wrote it
(`NFL_TRACE_D3D` reports a change). Its meaning is not known (xemu does not model it), so it
stays plain memory.

Audio (checked 2026-12-20 from captures): the APU's voice processor plays everything the
game sends. Intro movie: 5.1 (mixbins 0-5). Menu music starts once a profile is made and
plays steadily on bins 0/1: no gaps, no repeats, peak -15.6 dBFS. Menu clicks are on bins 0/1 too.
The attract demo is the same. Nothing is routed past bin 5, so the GP/EP effect stubs
(reverb, I3DL2) cost nothing audible here. Between the title and the end of the name
entry only the button clicks sound; the music starts the moment the name is confirmed (not
checked against a real Xbox). The toolkit's
stereo downmix used to send even bins left and odd bins right, which put the movie's centre
dialogue on the left only. It now follows the DirectSound layout (centre and backs at -3 dB,
LFE dropped; test `tests/apu_mixdown`, arm `apu_mixdown_layout`). Custom soundtracks
(TDATA\FFFE0000\MUSIC\ST.DB) are absent: the game falls back to its own music.

A match (quick game, pad sequence in Debug switches) loads and plays (2026-12-20). Match
audio, 60 s captured: commentary on the centre bin (now heard on both sides), crowd and
stadium on bins 0/1, an effect send (bin 11) carrying the commentary at about the same
level; no gaps or clicks, about -22 dBFS average, -11 dBFS peaks.

Dot-product stage modes (2026-12-20): every dot-product and dependent stage mode, in
the D3D11 shader and the toolkit's software rasteriser alike. Added: DOT_ZW (10),
DOT_STR_3D (13), DOT_RFLCT_SPEC_CONST (18), DPNDNT_AR / _GB (15 / 16) and the HILO_1 dot
mapping; DOT_ST, DOT_RFLCT_DIFF / _SPEC, DOT_STR_CUBE and DOT_PRODUCT were in the shader
already and are now in the software path. Rules from xemu's psh.c where it has them; it
leaves out DOT_ZW and DOT_RFLCT_SPEC_CONST, which follow D3D's definitions of the
instructions they implement:
- DOT_ZW = texm3x2depth: the pixel's depth = the previous stage's dot / this one's, 1 when
  the divisor is 0, kept in 0..1; it replaces the depth for both the test and the write.
  Such draws use a second pixel-shader entry point (`ps_main_zw`, writing SV_Depth), so
  every other draw keeps the early depth test. The software path shades those pixels
  before their depth test.
- DOT_RFLCT_SPEC_CONST = texm3x3spec: like DOT_RFLCT_SPEC (2 n (n.e) / (n.n) - e), with the
  eye vector a constant. On the Xbox that constant is SET_EYE_VECTOR (0x181C, three
  floats). The game's XDK `SetPixelShaderConstant` (0x431336 in the recompiled code) sends
  c0's x, y, z there whenever it writes register 0. Kept in `Nv2aCombiner.eye_vec`.
- DOT_STR_3D reads a volume texture at (dot1, dot2, dot3) (see "Volume textures"); given
  a 2D texture, both paths read it at (dot1, dot2), as xemu does. The reflect / cube
  modes read a 2D texture at s, t when stage 3's texture isn't a cube, as CUBEMAP stages
  already did.
- BRDF (8), stages 2-3: xemu draws zero and nothing checks it on hardware; from NVIDIA's patent
  US6664963 and the XDK's description (as Cxbx quotes it). The two stages before give spherical
  coordinates, the eye (stage - 2) then the light (stage - 1), each texel as two 16-bit numbers over
  65535: elevation = alpha:red (the high half), azimuth = green:blue (the low half), as HILO_1 splits
  a texel and Cxbx reads V16U16 (the patent doesn't say which half is which). The stage reads its
  volume at (eye elevation, light elevation, eye azimuth - light azimuth); the last lies on -1..1 and
  a wrapping P mode makes it an angle. ASSUMED sign: the XDK's dPhi = eye - light; the patent's
  Equation 8 writes light - eye. A 2D texture is read at the two elevations. Tests: toolkit
  `tests/nv2a_volume` and `NFL_BUMP_SELFTEST=1` (the sign is what they pin, not proven).
The game uses none of them in anything reached so far, so tests check them: toolkit
`tests/nv2a_dot_modes` (12 cases on the software path, including DOT_ZW against a depth
buffer) and the same cases through this back end under `NFL_BUMP_SELFTEST=1` (now 17
cases, bump-env included). Both pass.

Volume textures (2026-12-20): FORMAT's DIMENSIONALITY 3, depth 2^BASE_SIZE_P (bits 28-31),
the third axis wrapped by SET_TEXTURE_ADDRESS bits 16-19. The game sends none from the title
to a match (the toolkit prints "first volume texture" once if one arrives), so tests check them.
Layout, from xemu: swizzled volumes interleave x, y and z bits in turn while each axis has
bits left (swizzle.c); DXT volumes store slices in groups of four, each 4x4 position's blocks
for the group's slices one after another, the last group shallower (s3tc.c
s3tc_decompress_3d); linear volumes don't exist on the NV2A (read as pitch x height slices).
Mip levels halve width, height and depth (at least 1), each level its slices one after
another: D3D's rule; xemu marks 3D mipmaps FIXME and keeps the base depth, so this part is
not confirmed. PROJECT3D reads (s, t, r) / q; DOT_STR_3D reads (dot1, dot2, dot3); PROJECT2D
on a volume is read at r = 0 (an assumption: not seen). Toolkit: `Nv2aTexture.volume / depth /
addr_p`, `nv2a_backend_texture_level_offset` counts slices, `nv2a_backend_decode_texture`
writes slices one after another; the software rasteriser reads them nearest or with eight
taps (TENT), and picks mip levels (2026-12-20; 2D textures too since, see below): LOD =
log2 of the pixel's coordinate gradient in level-0 texels (r counted, as GL's rho for 3D) +
FILTER's bias, clamped by CONTROL0's MIN / MAX_LOD_CLAMP as this back end's sampler reads them;
LOD <= 0 magnifies at level 0, MIN 3 / 4 take the nearest level, 5 / 6 blend two, 0 / 1 / 2 / 7
stay at level 0. Coordinates made by earlier stages (DOT_STR_3D, BRDF) have no gradient: LOD 0
before the clamps. The rounding of the nearest level (floor(LOD + 0.5)) is D3D's, not checked
on hardware; the volume mip layout itself is the assumption above. This back end uploads every level to a Texture3D (its
own 64-entry cache) bound at t9-t12, AddressW from the P mode. Tests: toolkit
`tests/nv2a_volume` (16 checks: slices, q, wrap / clamp, TENT across slices, DXT1 4 + 2
slice groups, DOT_STR_3D, decoder, level offsets; with BRDF and 8 mip-level cases, 25) and, under `NFL_BUMP_SELFTEST=1`, 19
volume cases through D3D11 (with 8 DXT1 slices and a level-1 read). All pass.

Rasteriser 2D mip levels (2026-12-20): the toolkit's software rasteriser read every 2D texture at
level 0 (this back end already used all levels). Now swizzled / DXT textures with more than one
level are read at the level the volume rule above picks (shared code: LOD from the gradient in
level-0 texels, FILTER bias, CONTROL0 clamps, MIN nearest / blended / level 0), in all three of its
2D samplers: screen-space batches (the triangle's constant gradient), the perspective path without
combiners and the combiner stages (uv one pixel right and down, computed only for textures with
levels). Cube maps (CUBEMAP stages, since 2026-12-20) take the gradient on the face the pixel's
direction selects: the neighbours' directions projected onto that face (one pointing away counts as
a whole face), as GPUs take cube derivatives; each face is its whole mip chain, 128-byte aligned.
Dot-product reads (DOT_ST, DOT_STR_3D, DOT_RFLCT_DIFF, DOT_RFLCT_SPEC(_CONST), DOT_STR_CUBE), BRDF,
bump-env (BUMPENVMAP(_LUM)) and the dependent reads (DPNDNT_AR / _GB) (since 2026-12-20) make their
coordinate or direction from earlier stages' texels, so when their texture has levels the rasteriser
runs those stages again at the pixel one right and one down (every stage's coordinate there) and
takes the difference (DOT_ST / bump-env / dependent in s, t; DOT_STR_3D / BRDF in s, t, r, or s, t on a 2D
texture; the cube modes on the chosen face): the forward difference GPUs take in a pixel
quad; how the NV2A takes it for texture-shader lookups is not documented (unconfirmed).
Every texture-shader read now has a gradient;
the RECOMP_TEX_ANISO taps on 2D textures (since 2026-12-21, on all three samplers and the dependent
reads) and cube maps follow the tap count, places, weights and level blend measured on this machine's
GPU (`aniso_plan`; the NV2A's own rule is undocumented), taken over the pixel's 2 x 2 block.
Volumes get no such taps, because that GPU takes none on them (measured 2026-12-21): one trilinear
tap at the level of the footprint's length, only the blend of two levels sharpened (`rc_texel3`;
toolkit `tests/nv2a_volume`, 24 levels, 14 tap layouts and a 2 x 2 block row against its readings, at 8x and 16x). On cube maps the taps are laid
out on the pixel's face and unfolded past its edges: d texels past an edge is d texels into the next face, as measured
(`rc_cube_aniso`), and a 2 x 2 pixel block across a face's edge reads one tap,
at the level of the step over the edge, or straight through the cube between opposite faces);
linear textures have one level. Single-level textures
read as before. RECOMP_TEX_NO_MIPS=1 restores level 0. Bilinear cube reads filter each face on
its own (expected of the NV2A, a Direct3D 8-class GPU; not confirmed); RECOMP_TEX_CUBE_SEAMLESS=1
(opt-in, since 2026-12-20) takes texels past a face's edge from the neighbouring face (a texel past
two edges, where three faces meet, = the average of the three corner texels), as the
game's D3D11 renderer does (TextureCube sampling is always seamless on Direct3D 10+ hardware);
it covers every bilinear cube read, the RECOMP_TEX_ANISO cube taps included.
`NFL_BUMP_SELFTEST=1` checks that: a TENT read 1/8 texel inside +Z's edge takes 37.5% from +X
(blue 100, 160 if the face were filtered alone), and reports the GPU's corner rule (2026-12-20,
this machine: the three-texel average, as the rasteriser's). It also checks the anisotropic sampler
(CONTROL0 LOG_MAX_ANISO): the edge read again, and a 4-texel footprint centred a texel inside +Z,
whose taps reach +X (blue ~120; the plain sampler, run as a control, 160). The game draws through D3D11, not this back end,
so it isn't affected; toolkit `tests/nv2a_mip2d` (10 cases x 3 paths, 7 cube, 13 dot-product, 3 bump-env, 5 BRDF and 4 dependent cases,
8 anisotropic cases on each of the 3 paths + 53 cube ones, 24 tap layouts, 12 of them skewed, against the GPU's readings, and 16 more for a 16x sampler (the same 24 and 5 single-level ones on each 2D sampler) and 40 dot-product cube ones (reflections included) at an edge, seamless cube filtering on and off,
+ the switch) checks it.

Bump-env stage modes (2026-12-20): BUMPENVMAP (6) and BUMPENVMAP_LUM (7), in both the
D3D11 shader and the toolkit's software rasteriser, from xemu's psh.c: (du, dv) = the input
stage's blue and green as signed bytes (two's complement / 127; input = stage 0 for stage 1,
SET_SHADER_OTHER_STAGE_INPUT for 2 and 3), times the stage's 2x2 matrix, added to the stage's
own coordinate (no divide by q; texel units for a linear texture); mode 7 then scales RGB by
scale x red + offset. New registers per stage (stage 0's unused): SET_TEXTURE_SET_BUMP_ENV_MAT
0x1B28 (sent 00, 01, 11, 10), _SCALE 0x1B38, _OFFSET 0x1B3C, kept in `Nv2aCombiner.bump_*`.
The game never draws these modes in the title, menus, attract demo or a match (stage programs
seen: modes 1, 3, 11, 12, 17 only), so they are checked by tests: toolkit
`tests/nv2a_bump_env` (software path, 5 cases) and `NFL_BUMP_SELFTEST=1` (the same cases
through this back end, read back; prints `[BUMPTEST] all ok` and exits). Both agree to one
level. Not done: xemu's signed-texture (snorm) inputs, which differ from these by at most 1/254.

The 30 fps of a match starts where the game sets its vblanks-a-frame value (0xA6A9AC) to 2:
`NFL_TRACE_D3D` prints it every 300 vblanks ("game's vblanks a frame").

Texture mip levels (2026-12-20): swizzled and DXT textures upload every level FORMAT's
MIPMAP_LEVELS names (packed one after another, each half the last, at least one texel or
one 4x4 block: `nv2a_backend_texture_level_offset`; cube faces keep their levels inside
the face stride). Texture hashes cover all levels. Samplers follow SET_TEXTURE_FILTER
and the new SET_TEXTURE_CONTROL0 (toolkit `Nv2aTexture.control0`): MIN 1-7 = box / tent
with LOD0, nearest-level or blended mips, MAG box / tent (convolution read as tent),
LOD bias = the low 13 bits as signed 5.8 (the XDK's D3D at 0x42F5D0 stores
trunc(bias x 256 + 0.5)), MIN/MAX_LOD_CLAMP 4.8 from CONTROL0, LOG_MAX_ANISO.
The game: 26 mipmapped textures (uniform P8s 4-6 levels, one cube map, field and
stadium A8R8G8B8 512x256), all TENT_TENT_LOD with MAG tent and bias -1.0, CONTROL0
4003FFC0. Check: every level is within 1-10 (of 255) of the 2x2 average of the one
above (`NFL_CHECK_MIPS=1`). Frame rate unchanged.

Match frame rate (2026-12-20): a steady 30 fps, every 120 frames in exactly 4.00 s
(was 7-10 fps). 30 is the game's own rate: before gameplay it sets its vblanks-per-frame
value (0xA6A9AC, setter 0x27880, called with 2 from 0x119BF, 0x1304F, 0x122B8F; the menus
run with 1, 60 fps) and its loop waits on the countdown the vblank callback (0x26EE0)
decrements. A match frame now takes about 20 ms of its 33 ms; the game thread sleeps the
rest. Changes, in xboxrecomp's executor unless noted:
- `gfx_d3d11.c`: the texture cache key includes the palette for P8 textures. One P8
  texture drawn with several team palettes re-decoded every draw (1000-3400 decodes per
  120 frames; now about 100).
- vertices transformed once per distinct index in a batch (about 80 of 170), shared by
  the primitives (no copies), and their backend vertices cached;
- vertex programs run 16 vertices at a time (`nv2a_vsh_run_batch`, instruction-major,
  inputs the program reads only), on a pool of spinning workers that claim 16-vertex
  chunks (`RECOMP_XF_THREADS`, default cores / 4, at most 6);
- texture hashes remembered within a push span (`nv2a_pb_exec_span`, from EndPush) and
  hashed in four lanes; swizzled textures decoded whole from per-row / per-column Morton
  tables (16-bit formats through a 64K table);
- triangles: early backend path, clip distances without copies;
- kernel: the unregistered main thread skips the suspend table search at checkpoints.
Checks: `RECOMP_VSH_BATCH_CHECK=1` (33.5M vertices identical to the one-vertex
interpreter), `RECOMP_TEX_FAST_DECODE=2` (1024 textures identical to texel-by-texel).

Players (fixed 2026-12-20): uniforms are bump-mapped with cube-map lighting (texture
stages DOT_PRODUCT / DOT_RFLCT_DIFF / DOT_RFLCT_SPEC, i.e. texm3x3 with diffuse and
specular cubes; the normal map is a P8 texture read with MINUS1_TO_1_D3D); their vertex
colour is zero by design. They were black because the pixel shader replaced every
combiner result with texel x diffuse (a misplaced `else` after the `NFL_RC_DEBUG`
lines) and because the dot-product modes read zero. `gfx_d3d11.c` now runs those
modes (xemu psh.c rules; SET_DOT_RGBMAPPING / SET_SHADER_OTHER_STAGE_INPUT are
recorded in the toolkit's Nv2aCombiner). The executor's CPU rasteriser draws them
too since 2026-12-20 (see "Dot-product stage modes"). The game picks video mode 8 (PAL-60,
720x480) because the toolkit's EEPROM video flags carry the 60 Hz bit, which XAPI reports
as PAL-60; on an NTSC console it would pick mode 2 (NTSC 720x480, same buffer sizes).
A USB completion now and then calls a stale routine (an unresolved call to 0x39480,
0x7496E or 0x74964 from 0x4DFCBE, the URB completion, in the timer DPC): a URB completed after its
memory was reused. It was there before the memory work, once or twice a run; harmless so far.

Play-test (2026-12-21, about 2.5 minutes of a quick game by `NFL_PAD_TEST`: kickoff, play
calling, snaps, a punt, the pause menu): pictures, play clock and sound as expected. Two
routines the recompiler had missed were called 194 times during the match, each call doing
nothing: 0x1ABF30 (a callback that 0x212B17 / 0x212C1B pass in ecx to 0x214B90, after the
padding that ends 0x1ABF00) and 0x2F5690 (code after 0x2F5620's jump table, which had been
taken for a function at 0x2F5680). Both are now in `analysis/seed_functions.json` (0x2F5680
marked not a function); the same run now has no unresolved calls but the USB pair above.
Match frame-rate limit (2026-12-21, NFL_PROF + NFL_PROF_STACKS over a kickoff and the plays
after it): a match switches between the game's 30 fps mode (vblanks a frame 2: kickoff, replays,
coin toss; holds 30) and 60 fps mode (1: live play, play calling), which runs 42-52 fps. In those
stretches the game thread (the one running 0x30A10 / 0x38CD0) never sleeps: it runs the game and
also the whole push buffer, synchronously inside the game's kick (0x34130 -> 0x33D30 -> run_span).
Of its time: push buffer 76% (vertex programs 33%, of which the thread runs about 24% itself and
the five xf workers about 8% each, spinning the rest; clipping / back-end vertices 14%; D3D11
submission 15%; method decoding ~10%), game code ~24%. At 47 fps that is about 16 ms of a
21 ms frame in GPU work, so the GPU emulation on the game thread is the limit, not D3D11 or the
host GPU. The worker spin (2 ms) costs CPU but not frame time (24 logical CPUs here).

GPU thread (2026-12-21): `d3d_hle.c` now queues each EndPush span, Clear, SetGammaRamp and Swap to
one host thread that owns the executor and all of Direct3D 11 (and the SDL window, whose events must
be read on the thread that made it; CreateDevice's renderer set-up runs there and is waited for). The
game goes on with its next frame meanwhile, as with the console's GPU. What it must not overwrite is
guarded by its own fence, as on the console (0x334E0 queues the software-method callback 0x33410,
which now runs on the GPU thread with its own guest stack and TIB; the main loop 0x33660 sleeps on it).
The command ring is reused only once everything queued has run (BeginPush drains before it wraps);
CreateDevice and Release drain first. Swap waits until at most `NFL_GPU_FRAMES` (default 1) swaps are
queued and not shown. `NFL_GPU_SYNC=1` waits for every command (the old order of events).
Measured over the same scripted match, the game's 60 fps stretches: 48.9 / 50.5 fps synchronous,
56.0 / 57.7 asynchronous (most 2 s samples a flat 60; the dips are mode switches and scene loads);
30 fps stretches unchanged. Early menu frames identical; later ones differ only in animation phase.
A 4-minute run had no stalls or walk errors.

Remaining dips (2026-12-21, `NFL_FRAME_LOG=1`): the game never waits in Swap or the queue; a slow
frame is one whose push (the game pushes once a frame) takes the GPU thread over 16.7 ms, and the
game then waits on its own fence. GPU time follows vertex count (correlation 0.97, about 1.6 ms per
10k vertices): normal match frames 92k vertices / 720 batches / 14.7 ms, slow ones 128k / 1070 /
19.2 ms. Those are the full-field game camera with all 22 players and the sidelines in view. In
slow stretches the GPU thread is 95% busy: vertex programs 42% (the batches average about 120
vertices; the pool helps: 1 thread 25.0 ms on frames over 100k vertices, the default 6 16.5 ms,
12 17.9 ms), clipping and triangle set-up 17%, D3D11 submission 18% (texture_view / hash_bytes, the
per-draw texture checks, about half of it), method decoding and fetching the rest. Run-to-run
spread is large (20 to 62 slow frames in 2.5 minutes of the same script).

Goal posts (2026-12-21, reported against xemu): the goal posts are 4-point line strips, and the
executor dropped every line batch (it only built triangles); a match sends about 9,000 LINES and
1,900 LINE_STRIP batches per 2 million (`RECOMP_PRIM_STATS=1`). Lines now reach the back end as
thin parallelograms at the game's SET_LINE_WIDTH (1.0 px here), clipped at the near plane like
triangles. Kickoff view checked: uprights and crossbar where xemu has them.

Texture checks (2026-12-21, `RECOMP_TEX_HASH_STATS=1`, `NFL_TEX_STATS=1`): in match frames
texture_view runs about 1,250 times for 1.2-1.35 ms; the cache scan is under 0.2 ms of that, the
rest is hashing about 13.7 MB of texture bytes a frame (87% of hash requests are served by the
per-push memo; 80% of the bytes are in textures of 64 KB or more). Textures of 64 KB or more are
now hashed as 16 KB blocks on the transform pool (idle by then; the value does not depend on the
threads, `RECOMP_TEX_HASH_THREADS=0`), and the texture cache has a key index in front of its scan.
Hashing 1.1-1.3 -> 0.6 ms a frame (about 11 -> 23 GB/s), texture_view 1.4-1.6 -> 0.8 ms; menu frames
identical. With the transform overlap, frames over 100k vertices now take 15.5 ms of GPU-thread
time (was 17.3-17.6 before both), 14 and 20 slow frames in two 2.5-minute runs.

Transform overlap (2026-12-21, toolkit `RECOMP_XF_OVERLAP`, on by default): the executor now hands
a batch's vertices to the pool and assembles triangles at once, waiting per 16-vertex chunk only
when a triangle reaches one not yet done (and taking chunks itself meanwhile). Frames are
identical with it off (menu shots compared; 134M vertex reads checked, none early). Gain is
small: frames over 100k vertices 17.4 -> 16.7-17.1 ms of GPU-thread time, slow frames per run
76-81 -> 11-110 (noise is as large as the effect). Smaller thresholds (16, 4) measured the same.
A first version hung: the job number was stored after the job was published, so a quick worker
marked a chunk done with the previous number (fixed; the waiting path counts chunks, so it never
showed there). What remains on heavy frames is the GPU thread's own serial work: clipping, D3D11
submission and command decoding (about 10 ms between them).

Fuzzy grass (2026-12-21, reported against xemu): the field is a clean base pass, then a
shading pass (texture shader 2D + cube; colour from the cube, alpha = stage 0's alpha; blend ONE,
SRC_ALPHA) whose stage-0 texture is a 512 x 256 P8 noise map with 6 mip levels and uniformly
random alpha, over the field twice (coordinates -0.998 .. 0.998). The back end got it with one
level (see the toolkit change above), so the field was multiplied by a fresh random alpha at
almost every pixel: heavy speckle. With its levels the alpha averages to about 0.49 and the
kickoff field reads (45.7, 60.9, 27.2), xemu's (45.2, 60.0, 27.2), with the same faint grain.
Every other stage texture that followed a linear one had lost its levels too.

Gap check (2026-12-21): `analysis/scan_gaps.py` lists 52 uncovered gaps whose address appears
in the XBE (`analysis/gaps.txt`); `analysis/gap_classify.py` / `gap_refs2.py` show how each is
referenced, `analysis/imm_targets.py` lists immediates (push / mov) pointing into code at no known
function start. Fourteen more seeds came out of it:
- 0x4A790 and 0x1AC010: callbacks passed in ecx (0x4A950 / 0x4AA20; 0x212B75 to 0x214B90);
- 0x3D7780 and 0x41BB7F: thread start routines pushed for CreateThread; the decoder had run them
  into the function before, which ends in a call to ExitThread (0x16EBF);
- the C runtime's x87 case routines for sinh / cosh / tanh / exp (0x375908 .. 0x375F8E): the
  dispatcher 0x375E7C jumps through the byte-packed tables at 0xAF114A .. 0xAF11E6, so before this
  every exp() (the game calls it at 0x384583) would have gone nowhere.
The other gaps are switch tables, data in the library sections, constants, or code nothing points
to (0x163B70's switch, 0x26A050, small accessors). None of the new functions was called in the
play-test (unknown when they run). Not checked: player shadows (none seen; whether
the Xbox draws them in play is not known here).

Faster match frames (2026-12-22, 16:9, 1920x1080 window, 3x, MSAA 8, AF 16; the scripted match;
`NFL_FRAME_LOG=1`). Host GPU settings cost little (1x / no MSAA 49.2 fps median, 3x + MSAA 8 + AF 16
45.6 in the same conditions); the limit was the GPU-emulation thread on heavy frames (over 90k vertices:
about 1,130 batches, 134k vertices, 56k triangles), 19.2 ms = transform 7.1 + assembly 6.2 + D3D11
3.0 + decoding 2.9. Changes, each checked bit for bit where it applies:
- Indexed batches (toolkit `nv2a_backend.h`: `Nv2aBatch.indices / index_count`, `Nv2aBackend.caps`
  with `NV2A_BACKEND_INDEXED`; this back end draws with DrawIndexed from a second dynamic buffer):
  each distinct vertex goes to the back end once instead of once per triangle corner (140 bytes
  copied and converted per corner before). Back ends without the flag still get triangle lists; the
  debug switches that read draws as lists get them expanded. 640M corners compared, none differ.
- Back-end vertices made by the transform workers (direct mode): beside each transformed vertex
  the worker writes its back-end vertex and whether it is inside both clip planes; assembly then
  only tests three flags and the area. 460M corners compared, none differ.
- A tight assembly loop for the triangle primitives in that mode (`raster_batch_fast`): the
  per-triangle checks fixed for the batch (surface format, room in the buffers) made once.
  4.6M batches compared with the full path, none differ.
- The batch's first vertex runs in the 16-wide batched program run when the program is already
  decoded (it ran alone before); the batched interpreter reads registers in place instead of
  copying them (its memmove was 4% of the thread). 134M vertices compared, none differ.
- A depth clear no longer refills the 5 MB software depth buffer when it already holds that value
  (with a back end nothing draws into it); the `[GPU] draw #` line prints only with
  `RECOMP_PB_EXEC_VERBOSE`.
- Guest sleeps of 2 ms or less (not alertable) end early when the GPU reaches a push-buffer
  callback or a vblank comes (`xbox_WakeDelayedThreads`): the main loop polls both with Sleep(1),
  about 9 times a frame, and each took 1.35 ms (0.93 now). Its effect on the frame rate is within
  the run-to-run spread; it is kept because it only shortens the game's own polling.
GPU-thread time on heavy frames: 146.5 -> 116 ns a vertex (the old exe and the new, same script),
19.2 -> 15.8 ms a heavy frame (xf 6.2, assembly 4.3, D3D11 2.7, rest 2.6). The game's 60 fps
stretches: median 17.5-17.8 ms (56-57 fps) with 50-54% of frames over 17.5 ms before, 16.7 ms
(60 fps) with 13% after. Runs of the same script differ by about 1 fps in the median (the plays
differ), so the per-vertex cost is the steadier measure. More transform threads did not help (10:
worse). What is left on heavy frames: the small batches' transform (about 670 a frame, under 48
distinct vertices, on the GPU thread: 3 ms), D3D11 submission and texture checks (2.7 ms), and
command decoding.

Small batches on the workers (2026-12-22, toolkit `nv2a_pb_exec.c` "Batches on the workers",
`nv2a_vsh_interp.c` `nv2a_vsh_run_batch_snap`). Handing a small batch to the pool while the GPU
thread waited for it gained nothing (`RECOMP_XF_OVERLAP_MIN=16`: same; `=1`: 124 ns a vertex, worse),
so the GPU thread no longer waits: a batch of 48 distinct vertices or fewer (triangle types, indexed
back end) becomes a job holding its deduplicated indices, attribute layout, a copy of the constants,
a shared copy of the decoded program and the whole draw state. The workers take jobs between pool jobs
and transform, convert, assemble and clip into the job's own buffers while the GPU thread decodes the
next batches. Jobs are drawn in order, before anything else reaches the back end or the title can see
GPU progress: every other draw, clears, flips and present syncs, software methods, semaphores, reports,
and the end of each GPU command (`d3d_hle.c` calls `nv2a_pb_exec_drain`). 2.4M jobs compared with the
old path, none differ. Same exe and script, off / on (`RECOMP_XF_PIPELINE=0`): heavy frames 119.1 ->
103.3 ns a vertex, 15.9 -> 14.3 ms; frames over 17.5 ms 26% -> 15% (another run: 107.1 ns, 13.2 ms,
13%). The GPU thread is no longer what makes frames late: on frames over 17.5 ms its median span is
10-11 ms, below that of frames on time (11-12 ms); most late frames are 17.5-18.2 ms (vblank timing),
a few 23-34 ms.

Long frames (2026-12-22, `NFL_FRAME_LOG=1`; `[VBI]` lines give the game's frame interval when it
changes). Most 33 ms frames are the game's own: it shows the coin toss, player intro cards and the
play-calling screen at 30 fps, two vblanks a frame (0xA6A9AC; a push / pop pair at 0x64620 / 0x64650
holds the interval while a match runs and 0x64B30 sets its minimum, 2 for those screens and 1 when the
play starts). What the port adds:
- 30 fps screens over 33 ms: the play-calling screen draws about 484k vertices and 240k triangles a
  frame (971 big batches), 37 ms on the GPU thread (assembly 14.9, transform 11.5, D3D11 4.5): 37-47 ms
  frames there.
- Single 33 ms frames in play: a present that blocked 19-23 ms on the window's vsync (the compositor
  on the 59.95 Hz monitor) holds the GPU thread past the game's callback, and the game misses its
  vblank. 8 to 45 a run with the same script (it depends on the desktop); none with `NFL_PRESENT_SYNC=0`.
- The first 1-3 frames of each play (one 30-36 ms GPU frame as the scene starts) and the heaviest
  play frames (125-160k vertices, 19-21 ms).

Fixes (2026-12-22):
- Presents no longer wait for vsync (`gfx_d3d11.c` `gfx_present`; `NFL_PRESENT_SYNC=1` restores it). The
  game paces itself on its own 60 Hz vblank; the flip-model swap chain has no tearing flag, so the
  compositor still shows whole frames.
- Big batches go through the worker pipeline too (toolkit `nv2a_pb_exec.c` "Batches on the workers"):
  up to `RECOMP_XF_PIPELINE_MAX` distinct vertices (default 4096), one worker each, triangles assembled
  there. Job buffers grow as needed.
- The vertex program is decoded when `nv2a_vsh_parallel_ok` asks, not at its first run
  (`nv2a_vsh_interp.c`): the first batch after every program change used to be refused by the pipeline
  and the pool (a quarter of a match's batches). Inline-data batches still take the old path.
- 3.6M jobs compared with the old path, none differ; tests pass. Same script and settings (the game
  picks other matchups and scenes each run): play frames' GPU span 13.9 -> 7.6-8.0 ms, 150-250k vertex
  frames 16.6 -> 11.3-12.5 ms (94 -> 62-72 ns a vertex). 60 fps frames over 20 ms, a run: 63 with the
  vsync wait, 21 without it, 7-9 with the pipeline changes too; of those, 6 are the frame where the game
  itself switches from 30 back to 60 fps, 1-2 the next three frames, 0-1 elsewhere in play. What is left over 36 ms: the first
  frame of a new scene (43-53 ms, 100-150k vertices, a handful a run). The 450k-vertex play-calling
  preview was not drawn in the later runs; by its time a vertex it should take about 25 ms (was 35-37).

New-scene hitches (2026-12-22). The first frame of a scene brings 50-100 new textures (2-3 million
texels), and `[TEXF]` lines (`NFL_FRAME_LOG=1`, frames whose texture misses pass 3 ms) showed most of
its 43-53 ms was decoding a few of them a texel at a time: DXT1 (each texel decoded its block's colours
again) and linear X8R8G8B8, about 25 ns a texel, where swizzled textures took under 1.
- `nv2a_pb_exec.c` `decode_dxt_fast` (DXT1 / 3 / 5, once a block) and `decode_linear_fast` (A8R8G8B8,
  X8R8G8B8, YUY2 / UYVY: the movies' frames were 7.7 ms each). `RECOMP_TEX_FAST_DECODE=0` turns the fast
  decoders off, `=2` compares each texture with the old path: no difference but in textures the game
  rewrote between the two ("rewritten while compared"). Test: `tests/nv2a_tex_decode`.
- `gfx_d3d11.c`: a new texture is created with its texels (was create, then upload); the texel hash
  runs in four lanes.
- 14 runs: the slowest first frame of a scene 19-27 ms, usually 20-22. 30 fps scenes have 33 ms. The
  450-487k vertex screens came up again in three of them: 21 ms at most (35-41 before the pipeline
  changes above).
The slow pre-game scenes left over here are below.

### The slow pre-game scenes (fixed)

Pre-game scenes ran at 40-50 fps at 3x / 8x MSAA / 16x with 4 ms of work on the GPU thread and the rest
in Present. It was the graphics card (RTX 2080 SUPER: 100% busy, 2010 MHz, 130 W), and not the options:
17-18 million shaded pixels took 24.6 ms, 22.4 without MSAA; at 1x there was no problem. Every pixel ran
`ps_main`, one shader that interprets the combiner registers (texture modes, combiner words, a register
file indexed at run time), about 1.3 ns a pixel for a plain textured quad.
- `ps_spec.inc`: the same HLSL compiled once more for each combiner setup, with the registers as
  constants. A match uses about 19 setups, 25 ms each to compile (50 at most), on a worker thread;
  `ps_main` draws until a shader is ready. `nfl2k5_shaders.bin` beside the exe keeps them for the next
  start (safe to delete; made again when the HLSL changes). `NFL_PS_SPEC=0`: `ps_main` only.
- Same script, 80 s, off / on: 60 fps frames over 20 ms 361 / 5-6, presents blocked over 20 ms 180 / 0,
  mean card power 73 / 30-32 W. The one 180-200 ms
  frame a run where a scene loads is below.
- `NFL_PS_SPEC=3` draws everything with both and compares: 420 frames of three matches, 416 identical,
  4 with differences of at most 2 of 255. Self-tests pass with `NFL_PS_SPEC=0`, 1 and 2.

`NFL_GPU_TIME=1` prints the card's own time a frame (`[GPUT]`); `=<ms>` also lists the dearest draws of
frames over that (`[GPUD]`), `NFL_GPU_SHOT=<prefix>` saves their pictures (`gpu_time.inc`). Clocks in
nvidia-smi: a run's first 3-4 s (start-up) are not in the frame log's times.

### The scene load frame (190 -> 85 ms)

One frame a run, where the game goes from menus to the pre-game scene, took 180-200 ms. The game's thread
was busy all through it, 63% in `sub_000FDBC0`: it fills two 128 x 128 x 6 lighting cube maps (diffuse,
specular), a direction, dot products and a power function per light at each of 98,304 directions, then a
general SetPixel. The game's own work, all in one frame; recompiled it took 115-150 ms.
- `light_cube.inc`: that function by hand (6-9 ms). Doubles, rounded to float where the original stores
  one (the x87 is at 53 bits here, control word 023F), the title's own approximate log2 / exp2, and texel
  addresses from its own function. Texture formats, sizes or precision it doesn't know go to the original,
  kept as `sub_000FDBC0_gen` (`d3d_hle.c` names it, so `--exclude-manual` keeps the pair on a new lift).
- `NFL_CUBE=2` runs both and compares: 3 matches (2 and 3 lights), 196,608 texels each, 0 differ.
  `NFL_CUBE=0`: the original only.
- Same script, 62 s, off / on: 186 / 82-85 ms. The rest is the game setting up the scene, spread over
  dozens of functions (the busiest 8%): not changed.

`NFL_PROF_HITCH=<ms>` (with `NFL_PROF=2 NFL_PROF_STACKS=1`): reports only the samples of a frame that took
longer than that (after the first 600). The profiler stretches some frames itself: use 66 or more.
Copies started in the same instant can clash over the shared cache partition image, and one leaves at
once ("title is exiting"): start them 2 s apart.

### The freeze (fixed)

One run stopped producing frames after swap 4208 (95 s, in play): the main thread took and released
DirectSound's critical section without end. Cause and fix:
- The game stops a sound (`sub_0003CAF0`) and then loops on GetStatus, with no sleep, until the voice
  has gone idle. DirectSound's idle-voice interrupt (`sub_0044C32C`) ignores every voice while its
  "list busy" count (CMcpxAPU +0x84) is not zero.
- That count is moved by plain adds on the main thread (Stop `sub_0044FEA5`, Play `sub_004502B0`) and in
  DirectSound's DPC (`sub_0044C1FF`). Both are at DISPATCH_LEVEL, so on the console's one CPU they never
  overlap. Here they ran on two threads: one add was lost, the count stayed at 1, and no voice was ever
  reported idle again.
- Shown by stretching the gap in those adds to 2 ms: updates were lost in both runs, and one froze with
  the original's signature (same stack address, same kernel calls; the memory dump has the count at 1
  and the voice idle at the head of its list). With the gate, same stretch: 3 runs, 0 lost.
- Fix: `main.c` turns on the toolkit's one-CPU gate (`RECOMP_DISPATCH_GATE=1`; `=0` turns it off): one
  thread or DPC at DISPATCH_LEVEL at a time. Frame times are the same with and without it (side by side:
  p50 16.9 / 16.9 ms, p99 33.8 / 34.4). The toolkit warns that another game sometimes stalled at its first
  movie with it: not here in 8 starts
  left to play their movies (75-90 s each). Soak with it: 9 play runs of 185 s, 0 freezes.

`NFL_PROF_STALL=<s>` (with `NFL_PROF=2 NFL_PROF_STACKS=1`): nothing until no frame has been swapped for
<s> seconds, then every thread's stacks once, and the process ends (exit code 3). It also
prints the sound chip's state as `[APU-STATE]` lines (voice lists, and voices active or locked but in no
list). `NFL_PROF_STALL_DUMP=<file>` adds a dump: 64 MB of guest memory, then 128 KB of sound registers.
