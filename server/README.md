# fourthdown-server

The meeting point for online matches: it takes the place of Xbox Live for the PC port of ESPN NFL 2K5, and can do so for ports of
other games of the Xbox and the Xbox 360 at the same time ([Games](#games), [Xbox 360](#xbox-360)). The game's own
XBOX LIVE menus work with it as they were: sign-in, Quick Match, OptiMatch, Create Match, friends, invitations, records.

It introduces two players to each other. The match itself runs directly between their PCs; only when two routers do not
allow that, the server passes its packets on (about 6 KB/s for each player). It has no game files and needs none.

## Start it

    fourthdown-server.exe

It prints the address that players in your own network enter. Ctrl+C stops it. If Windows asks, let it through the
firewall. The players' names and records are in the folder `server_data`, made where you start it.

The game's server is built in: `majesticjupiter.com` (`NFL_SERVER` in `src/launcher.h`). For another one, close the game and add a line
`server_override=<address[:port]>` to `nfl2k5.ini` next to it. That also helps in the server's own home, where many routers do not
let the outside name through: give the server PC's own address there.

Each player opens the launcher's ONLINE page, presses KICKOFF and chooses XBOX LIVE in the main menu.
Who a player is, the server can find out in two ways:

- **With Discord** (below): the player presses SIGN IN WITH DISCORD on the ONLINE page, once on each PC. Best for a server open to anybody.
- **Without:** the player types a name, and the first one to use it has it. There is no password: the PC keeps a secret in
  `nfl2k5_online.key`, next to the game. Without that file the name is lost to him. Fine among friends.

In both cases the key file is as good as a password: nobody else should get it.

| Option | |
|---|---|
| `--port <n>` | UDP port, 32100 if not given. Players then enter `address:port` |
| `--port360 <n>` | UDP port for games of the Xbox 360, 32360 if not given. 0: none of them. In `server_override=` the port has to be there then |
| `--data <folder>` | where names, friends and records are kept |
| `--name <text>` | what the server calls itself |
| `--players <n>` | at most so many at once (200) |
| `--address <name>` | what players enter as the server's address, such as `play.example.com`; several with commas between. For Discord |
| `--closed` | no new players: only those who were here before |
| `--bind <address>` | only this address of the PC |
| `--verbose` | players' internet addresses in the log |

To keep somebody out, write the name on a line of `banned.txt` in the data folder. It works at once, without a restart.

Only friends: let everybody sign in once, then start the server with `--closed`.

## Games

As on Xbox Live, a player is the same in every game: one name, one key or Discord account, one list of friends, one ban. Each game has its own
records, leaderboards, open matches and news. A player can be signed in to one game at a time. Friends in another game are
shown as online there; an invitation waits until the friend is in the game it is for.

A game says at the sign-in which one it is, by the number the Xbox gave it (the title id in its `default.xbe`). Games the server does
not know are refused. It knows:

- those in `server/games` here: a folder with a `game.txt` for each, built into the program. For now ESPN NFL 2K5 (`nfl2k5`),
  ESPN NHL 2K5 (`nhl2k5`; no matches there yet), ESPN NBA 2K5 (`nba2k5`) and, for the Xbox 360, Tiger Woods PGA TOUR 14 (`tw14`)
  and NHL 11 (`nhl11`).
- those in `games` in the data folder, in the same form: `server_data/games/<any name>/game.txt`. That needs no new server, only a
  restart. One with the number of a built-in game takes its place.

What `game.txt` can say (a line each, `#` for remarks; `server/games/nfl2k5/game.txt` is an example):

| | |
|---|---|
| `title 53450030` | the game's number, needed |
| `name ESPN NFL 2K5` | its name, needed |
| `console 360` | a game of the Xbox 360: it comes in at the other port. Without this line, or with `console xbox`: the first Xbox |
| `board 1 NFL Overall` | a leaderboard: the game's number for it, and a name for people. It is sorted by value 0xFFFE |
| `matches 1` | the value of each board that counts ranked matches (1 if not given). `matches 1 1`: value 1 of board 1 counts them for all boards |
| `least 3` | board 3 has something of which less is better (goals against): the fewest a match come first |
| `then 1 2` | among equals, more of board 1's value 2 comes first |
| `rating 1 32000 640 8000` | board 1 goes by a rating made by the server: the first one, the step, the width. In chess they are 1600, 32 and 400 |

A game that needs more than that needs code: so far none does.

The game's own side of it, for a port that is to use this server: `live/README.md`.

## Xbox 360

Games of the Xbox 360 use the same program, players, friends, Discord sign-in and bans, but come in at a UDP port of their own: 32360. **It has
to be forwarded in the router too** (or opened in the firewall), like 32100. A game at the wrong port is told that the server is not for it. If another
program has the port, the server says so when it starts and goes on without these games.

Many of these games used Xbox Live only to know who the player is, and had the rest at their maker's own server. For EA's games `blaze.cpp`
answers in its place ("Blaze" is what EA's server was called): the sign-in, the player's settings, which it keeps here, rooms with chat, matches and the search for one (`blaze_games.cpp`), statistics
and leaderboards from the matches' results (`blaze_stats.cpp`), and empty lists for the rest. What it does not know it says, and the game shows that it is not available. The game's words with it go through the player's
connection to this server; no other port is needed. What EA's server told a game when it started is in `ea.txt` next to its `game.txt`; the
rooms (`[rooms <view>]`) and what a match is when two who search do not care (`[any]`) are there too.

Statistics and leaderboards are in `ea.txt` as well: which report of the game counts (`[report <name>]`), what is kept of it (`[stat <name>]`), the pages it
is shown on (`[group <name>]`) and the leaderboards (`[boards]`, `[folder <name>]`, `[board <name>]`). The head of `blaze_stats.cpp` says what can be in each;
Tiger Woods is the example, and NHL 11 for a game of 2010. A change needs a restart, and counts for matches from then on.

More in `ea.txt`, for NHL 11: `[texts]` (EA's texts by name), `[new player]` (settings of who has saved none), `[OSDK_ROSTER]` (the rosters' version), `[matches]`
(`teams = list`: team sizes as a list; `removed = each`: when a match ends, each player hears that he is out of it himself; without that every later match failed),
`[columns]` and `[card]` (leaderboard columns, and what is shown beside a player's name). The points and levels there are our own rules, EA's are not known.

- Only ranked matches count, each once for a player, from what his own game reports. Who won comes from comparing the scores of all who stayed.
- Who leaves a ranked match before its end has lost it, and it counts as not finished; in the games of 2010 also when the other one's game tells of it first. If that leaves one player, he has won. The menus count matches and open lobbies as games, and as "in-game" those who play.
- An invitation goes to a friend who is in the same game; accepted, it brings him into the match of the one who invites, whether it is private or not.

The packets of such a match go through this server, unlike those of the first Xbox's games; at most 300 KB a second from each player.
They are passed on only between players of the same match.

With `--verbose` the log has every question of a game to its maker's server: that is where to begin for one more game, or for more of this one.

**From an older server:** the new one changes `accounts.txt` to a form with the games in it, once, and keeps the old file as
`accounts-before-games.txt`. The records so far are ESPN NFL 2K5's. To go back to the older program, put that file in the place of
`accounts.txt`; what happened since is lost then. Older versions of the game work with this server, and this version of the game
with an older server.

What a game of the Xbox 360 keeps here is in `accounts.txt` as lines that begin with `kept`. A server from before does not know them: take these lines out
to go back to one.

## The latest news

Write what players should read into `latestnews.txt` in the data folder, with Notepad for example. They find it in the game under
XBOX LIVE, ONLINE DESK, LATEST NEWS. Changes reach everybody within a second or two, also those who are online, without a restart. Without
the file, or when it is empty, the game says that there is no news.

That file is for all games. For news of one game only, put a `latestnews.txt` into its folder: `server_data/games/nfl2k5`. It is shown
instead of the common one.

- At most 2400 letters; the game shows about 98 lines and breaks long ones by itself.
- Plain English letters, digits and signs: the game's lettering has no others (they become `?`).

## Leaderboards

In both games under XBOX LIVE, ONLINE DESK, LEADERBOARDS. NFL 2K5: NFL Overall, Passing, Rushing, Defense, Special Teams. NHL 2K5: Overall, Offense,
Defense (empty until matches work there). There is nothing to set up. A player is in them after the first ranked match; matches from before this version count too.

- Overall goes by a rating, as in chess: beating a stronger player brings more than beating a weaker one. Everybody starts with the
  same, and matches count for it from this version on; among equal ratings, the one with more wins is first.
- In NFL 2K5 the others go by yards or by the game's own points for the matches so far; in NHL 2K5 Offense goes by goals, Defense by the
  fewest goals against a match.
- Both need this version: with an older server the page stays empty, and an older game does not send how a match changes the rating.
- Names in `banned.txt` are not in them. If the server is restarted during a match, that match does not change the ratings.

## The Discord sign-in

Once, by whoever runs the server:

1. Open <https://discord.com/developers/applications>, sign in, press **New Application** and give it a name (players see it when
   they sign in).
2. On its **OAuth2** page, under **Redirects**, add exactly `http://127.0.0.1:32101/discord` and save. (That is each player's own PC.
   It is right, whatever the server's address is.)
3. On the same page copy the **Client ID**, and make and copy the **Client Secret**.
4. Make a text file `discord.txt` in the data folder (`server_data`):

       id 123456789012345678
       secret the-client-secret

5. Start the server with the address that players enter: `fourthdown-server.exe --address play.example.com`. It then says "players
   sign in with Discord". Your own PC at home has to enter that name too when it signs in; or add its address: `--address play.example.com,192.168.1.20`.

If it says "NO DISCORD SIGN-IN" instead, the file is not where it looks; the line names the folder. Without `--data` that is `server_data` in the
folder the server is *started* in. Windows hides endings: `discord.txt` may really be `discord.txt.txt`.

The client secret is the server's password at Discord. Keep it out of messages, screenshots and repositories. If somebody has seen it, make a new
one on the same page. No bot, no website, no certificate and no open web port are needed.

What the players see: the button opens Discord in their browser, they agree, and the ONLINE page shows their Discord name. From then on
the game signs in by itself. The server never sees a Discord password or e-mail address; it keeps the account's number, its
user name and the keys of its PCs (twenty at most, one for each game on each PC; the oldest goes first).

- The name in the game is the Discord user name, cut to 15 letters, with "-" for "_" (the game's lettering has none). If two are the same then,
  the second gets a number. A new user name is taken over at the next SIGN IN WITH DISCORD.
- A new PC or a lost key: sign in again. Name, friends and records are still there.
- SIGN OUT takes this PC's key off the account.
- A ban covers the Discord account, with all its PCs and later names.
- Players from before keep everything, if they sign in with Discord on the PC that has their key.
- While Discord is down nobody can link a PC; those who are linked play as usual.

## Where to run it

**A PC at home (a mini-PC).** In the router, forward the UDP ports 32100 and 32360 to that PC. Players outside enter your internet address,
those inside the PC's own address. Two things can get in the way:

- Some internet providers share one address between customers ("CGNAT"). Then nobody can reach a server at home,
  whatever the router says. Compare the address in the router's status page with the one a "what is my IP" page shows: they must be
  the same.
- Home addresses change now and then. A free dynamic DNS name solves that.

If the server and a player are in the same home and the opponent is elsewhere, the player should enter the server's *outside*
address, if the router allows that. Otherwise the server sees only an inside address, which is no use to the opponent, and
the match usually has to go through the server.

**A small cloud server.** The cheapest size is enough. Open the UDP ports 32100 and 32360 in its firewall. Best with a name of your own (such as
`play.example.com`), so that a move changes nothing for the players. If the name is with Cloudflare, set it to "DNS only": its
proxy passes web pages on, not this.

On Linux (needs cmake, a C++17 compiler and, for Discord, libcurl (`libcurl4-openssl-dev`); only the folders `server` and `src` are used):

    cmake -S server -B server/build && cmake --build server/build
    ./server/build/fourthdown-server --data /var/lib/fourthdown

As a service, `/etc/systemd/system/fourthdown.service`:

    [Unit]
    Description=FOURTHDOWN server
    After=network-online.target

    [Service]
    ExecStart=/opt/fourthdown/fourthdown-server --data /var/lib/fourthdown --address play.example.com
    DynamicUser=yes
    StateDirectory=fourthdown
    Restart=on-failure

    [Install]
    WantedBy=multi-user.target

The Linux build has not been tried yet.

Keep a copy of `accounts.txt` from the data folder now and then. The server writes a new file and then swaps it in, and does not
start with a damaged one instead of writing over it.

## What it does not do

- Keep a result for later: if the server is off at the moment a ranked match ends, that match is not recorded.
- Change the game's rule for a tie: it is counted as a "drop" for both players.
- Voice, leagues, messages, downloads and guest players: the menus say that there is nothing, or that it failed.
- Check results. Each PC reports its own player's record, as on the Xbox. Somebody who changes their game can report anything.
- Hide players from each other: opponents see each other's internet address.

## Safety

- Nobody can sign in under a taken name without its key. The key never leaves the player's PC; the server keeps
  only a number made from it, which is of no use on another server.
- Every packet after the sign-in carries a seal (HMAC-SHA-256) and a running number. Forged and repeated ones do nothing.
- A code from Discord works once, and only for the key, the server and the address it was made for (PKCE). With `--address` a false server cannot
  use one to get into somebody's account here.
- The contents are not encrypted. Once, when a PC is linked or a name is new, that includes the number made from its key: somebody
  who listens in on the way at that very moment could sign in as that player here. Better not from a public Wi-Fi.
- Limits: questions before the sign-in, new names (5 an hour from one address), messages, match packets, friends and records.

`python test_server.py <the program>` checks all of this from outside in about a minute, with a client written apart from the
server's code.
