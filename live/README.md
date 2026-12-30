# Our server instead of Xbox Live: the game's side, for every game

Xbox Live's library was linked into each Xbox game. What the library did is the same everywhere (signing in, friends, invitations,
finding a match, records, leaderboards), so it is answered in this folder, once. A port brings a **module**: which of its functions
are the library's, and what only that game does. The server's side of the same split is `../server/games`.

| file | |
|---|---|
| `live_xbox.inc` | the library's functions, answered by the server. Included by the module |
| `live_game.h/.c` | which game this is: title id, name, the letters in front of its settings, the player's key file |
| `live_proto.h/.c` | what game and server say to each other. The server compiles it too |
| `live_link.h/.c` | the connection to the server, a thread of its own |
| `live_discord.h/.c` | signing in with Discord, for the launcher |
| `live360.h/.c` | for games of the Xbox 360, instead of `live_xbox.inc` and `net_link` (below) |
| `net_link.h/.c` | the connection between two copies of a game: finds the other one, carries the game's packets, compares checksums |
| `live.cmake` | the files and libraries for a port's CMakeLists.txt |
| `find_functions.py` | a new module's first table, by comparing two games |

The code calls settings `NFL_...`; each game has its own letters there (`live_env`).

## A module

`../src/live.inc` is NFL 2K5's, and the example. ESPN NHL 2K5's (a port of its own, not in this repository) does without matches so far: it
is the table, the news and about twenty functions of the game.

It is included in the file with the game's replaced functions, since it needs the game's
memory at hand (the list is at the top of `live_xbox.inc`), and has:

1. The few `#define`s that `live_xbox.inc` asks for, then `#include "live_xbox.inc"`.
2. `const LiveGame live_game = {title id, name, letters, key file};`
3. The functions `live_game_...`: what two copies must have in common to play each other, whether a match is on, what to do with the
   news. A game that has no use for one leaves it empty. (Without news on a page of its own: `lv_paper` is not needed.)
4. The table, one line for each function of the library:
   - `LIVE_FUNCTION(sub_00499D20, XOnlineTaskContinue)`: this one is that one in `live_xbox.inc`;
   - `LIVE_TASK(...)`: begins something that is done at once; `LIVE_GIVES(sub_0049B5C6, 0, 1)`: only gives a value (here 0; 1 argument).
     How many arguments a function has must be right: the function takes them off the stack.
5. The game's own code where it needs a change: how it shows an error of ours (`LV_SAY_WRONG`), its challenges (`lv_tell`,
   `lv_told`), the way into a match (`lv_meet`, `lv_meeting`, then `net_link.h`).

Try every entry of the Xbox Live menu, also those that cannot work yet: a game may miss a failure and go on waiting. (NHL 2K5 did, 30 s,
when a match could not be opened.)

As with every replaced function, the generated code must keep the game's own as `<name>_gen`: declare each as
`extern void sub_XXXXXXXX_gen(void);` in the file the recompiler scans (`--exclude-manual`) and generate once more. It finds only names of
that form: write `sub_` and the address also for functions that are `xdk_...` in the table `find_functions.py` makes.

## A new game

    python live/find_functions.py <NFL's default.xbe> src/live.inc <the new default.xbe> [<its xbsymbols.txt>] > table.inc

writes the table's lines with the new game's addresses. It works when both have the library of the same XDK (NFL 2K5: 5849) or a near one;
`/* place */` marks those found by where they are instead of by their whole code: look at them. Lines with `//` were not found.

Then `live.cmake` in the port's CMakeLists.txt (how: at its top), a folder for the game in `../server/games`, and the module.
A game whose agreement before a match has another size sets `NL_AGREEMENT` for the whole program. `net_link.c` is only useful for matches
where both sides run the same game from the same pads; signing in, friends and leaderboards do not need that.

## A game of the Xbox 360

There the library was in the console, so there are no functions of the game to replace: the port hands its stand-in for the console
what `live360.h` has. That is who the player is, the friends, and a TCP port of this PC for each server of the game's maker, which our server answers
(`../server/README.md`, "Xbox 360"). Example: `src/online.cpp` in the Tiger Woods PGA TOUR 14 port (a project of its own, not in this repository), with
the SDK's side in `rex/xam/live.h`. A port takes `LIVE360_SOURCES` from `live.cmake`, has its `live_game`, and its launcher signs in with `live_discord.h`
as the others do; `l3_server` adds the 360 port to the address.

- Sign in before the game starts, and keep who the player is until it ends. A console that signs out in the middle looks to a game like another player.
- EA's games talk to EA's server over TLS, unless they are told not to. Tiger Woods 14 has a switch for that.
- Packets to another player's console go to somebody in the same match by a UDP port here that stands for his (`l3_peer_port`, `l3_peer_at`, `l3_bound`), as `LV_PEER`: through the server, without a number (they may get lost).
- Invitations: `L3Friend.session` is the session a friend invites to, `l3_invite` sends, takes back and answers. The SDK's side asks the player and tells the game.
- To begin with another game: a `game.txt` with `console 360`, then the server's `--verbose` log.
