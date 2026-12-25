# fourthdown-server

The meeting point for online matches: it takes the place of Xbox Live for the PC port of ESPN NFL 2K5. The game's own
XBOX LIVE menus work with it as they were: sign-in, Quick Match, OptiMatch, Create Match, friends, invitations, records.

It introduces two players to each other. The match itself runs directly between their PCs; only when two routers do not
allow that, the server passes its packets on (about 6 KB/s for each player). It has no game files and needs none.

## Start it

    fourthdown-server.exe

It prints the address that players in your own network enter. Ctrl+C stops it. If Windows asks, let it through the
firewall. The players' names and records are in the folder `server_data`, made where you start it.

Each player opens the launcher's ONLINE page, types a name and the server's address, presses KICKOFF and chooses XBOX LIVE in
the main menu. The first time makes the account. There is no password: the PC keeps a secret in `nfl2k5_online.key`,
next to the game. Whoever moves to another PC takes that file along; without it the name is lost to them. It is as good as a
password, so nobody else should get it.

| Option | |
|---|---|
| `--port <n>` | UDP port, 32100 if not given. Players then enter `address:port` |
| `--data <folder>` | where names, friends and records are kept |
| `--name <text>` | what the server calls itself |
| `--players <n>` | at most so many at once (200) |
| `--closed` | no new names: only those who were here before |
| `--bind <address>` | only this address of the PC |
| `--verbose` | players' internet addresses in the log |

To keep somebody out, write the name on a line of `banned.txt` in the data folder. It works at once, without a restart.

Only friends: let everybody sign in once, then start the server with `--closed`.

## Where to run it

**A PC at home (a mini-PC).** In the router, forward UDP port 32100 to that PC. Players outside enter your internet address,
those inside the PC's own address. Two things can get in the way:

- Some internet providers share one address between customers ("CGNAT"). Then nobody can reach a server at home,
  whatever the router says. Compare the address in the router's status page with the one a "what is my IP" page shows: they must be
  the same.
- Home addresses change now and then. A free dynamic DNS name solves that.

If the server and a player are in the same home and the opponent is elsewhere, the player should enter the server's *outside*
address, if the router allows that. Otherwise the server sees only an inside address, which is no use to the opponent, and
the match usually has to go through the server.

**A small cloud server.** The cheapest size is enough. Open UDP port 32100 in its firewall. Best with a name of your own (such as
`play.example.com`), so that a move changes nothing for the players.

On Linux (needs cmake and a C++17 compiler; only the folders `server` and `src` are used):

    cmake -S server -B server/build && cmake --build server/build
    ./server/build/fourthdown-server --data /var/lib/fourthdown

As a service, `/etc/systemd/system/fourthdown.service`:

    [Unit]
    Description=FOURTHDOWN server
    After=network-online.target

    [Service]
    ExecStart=/opt/fourthdown/fourthdown-server --data /var/lib/fourthdown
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
- Voice, leagues, leaderboards, messages, news, downloads and guest players: the menus say that there is nothing, or that it failed.
- Check results. Each PC reports its own player's record, as on the Xbox. Somebody who changes their game can report anything.
- Hide players from each other: opponents see each other's internet address.

## Safety

- Nobody can sign in under a taken name without its key. The key never leaves the player's PC; the server keeps
  only a number made from it, which is of no use on another server.
- Every packet after the sign-in carries a seal (HMAC-SHA-256) and a running number. Forged and repeated ones do nothing.
- The contents are not encrypted.
- Limits: questions before the sign-in, new names (5 an hour from one address), messages, match packets, friends and records.

`python test_server.py <the program>` checks all of this from outside in about a minute, with a client written apart from the
server's code.
