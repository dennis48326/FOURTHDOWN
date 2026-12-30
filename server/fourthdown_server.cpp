// The meeting point for online matches: what Xbox Live did for the games (README.md here). It knows the players' names, their
// friends and records, keeps the list of open matches, passes challenges and invitations on, and brings two PCs together
// for a match. The match itself runs between the two PCs; only when they cannot reach each other its packets go through here.
// Two UDP ports, one for games of the first Xbox and one for those of the Xbox 360; one thread, no game files. Windows and Linux. What is particular to a game is in games/ (games.hpp); names, friends
// and bans are the same for all of them, records, leaderboards, matches and news are apart.
#include <algorithm>
#include <chrono>
#include <csignal>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
using Socket = SOCKET;
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
using Socket = int;
#endif
#include "blaze.hpp"
#include "discord.hpp"
#include "games.hpp"
#include "live_proto.h"

namespace fs = std::filesystem;
using u8 = uint8_t;
using u32 = uint32_t;
using u64 = uint64_t;
using Bytes = std::vector<u8>;

namespace {

constexpr u32 kMatchMagic = 0x4B354E46;    // "FN5K": the packets of a match (net_link.c), of any game, passed on when need be
constexpr u64 kXuidBase = 0x0009000000000000ull;
constexpr u32 kFirstTitle = 0x53450030;    // ESPN NFL 2K5: who does not say which game, and the records from when there was no other
constexpr u64 kSilence = 40000;            // ms without a word: gone
constexpr u64 kMatchIdle = 60000;
constexpr size_t kFriends = 100, kStats = 400, kSessionAttrs = 1000, kCallers = 50000;

struct Options {
  int port = LV_PORT, port360 = LV_PORT_360;
  std::string bind, data = "server_data", name = "FOURTHDOWN";
  size_t players = 200, accounts = 20000;
  bool closed = false, verbose = false;
  std::vector<std::string> address;        // what players may type in to link an account, in lower case; none = anything
  u64 discord = 0;                         // the app's number (discord.txt): players are who Discord says
} g_opt;

volatile std::sig_atomic_t g_stop = 0;
struct Door { Socket s; bool open = false; } g_doors[2];      // where they come in: games of the Xbox, of the Xbox 360
struct Peer : sockaddr_in { u8 door = 0; };                    // somebody's address, and where he came in: answers go out there

u64 now_ms() {
  using namespace std::chrono;
  static const auto start = steady_clock::now();
  return u64(duration_cast<milliseconds>(steady_clock::now() - start).count()) + 1000000;
}

void log(const char* format, ...) {
  char when[32], text[4096];
  const std::time_t t = std::time(nullptr);
  std::strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", std::localtime(&t));
  va_list v;
  va_start(v, format);
  std::vsnprintf(text, sizeof text, format, v);
  va_end(v);
  std::printf("%s  %s\n", when, text);
  std::fflush(stdout);
}

// Numbers nobody can guess: the system's (std::random_device is that with MSVC, libstdc++ and libc++).
void random_bytes(void* to, size_t n) {
  static std::random_device r;
  u8* p = static_cast<u8*>(to);
  for (size_t i = 0; i < n; ++i) p[i] = u8(r());
}
u64 random64() { u64 v; do random_bytes(&v, sizeof v); while (!v); return v; }

std::string hex(const void* data, size_t n) {
  static const char d[] = "0123456789abcdef";
  std::string s;
  for (size_t i = 0; i < n; ++i) { const u8 b = static_cast<const u8*>(data)[i]; s += d[b >> 4]; s += d[b & 15]; }
  return s;
}
bool unhex(const std::string& s, void* to, size_t n) {
  if (s.size() != 2 * n) return false;
  for (size_t i = 0; i < n; ++i) {
    char* end;
    const std::string two = s.substr(2 * i, 2);
    static_cast<u8*>(to)[i] = u8(std::strtoul(two.c_str(), &end, 16));
    if (*end) return false;
  }
  return true;
}

// So many a second on average, and so many at once.
struct Bucket {
  double have = -1;
  u64 at = 0;
  bool take(u64 now, double rate, double most, double cost = 1) {
    have = have < 0 ? most : std::min(most, have + double(now - at) / 1000 * rate);
    at = now;
    if (have < cost) return false;
    have -= cost;
    return true;
  }
};

// ---- What is kept ----------------------------------------------------------------------------------------

struct Stat { u8 type; u64 value; };
using Stats = std::map<std::pair<u32, uint16_t>, Stat>;      // by board and value
struct Account {
  u64 xuid = 0;
  std::string name;
  u8 verifier[32] = {};
  u64 discord = 0;                         // his number there
  std::vector<Bytes> keys;                 // with Discord: the verifiers of his PCs, the newest last
  long day = 0;                            // last here (days since 1970)
  std::set<u64> friends, asked, blocked;   // asked: requests of his that wait for an answer
  std::map<u32, Stats> stats;              // by game
  std::map<u32, Kept> kept;                // by game: what it keeps at its maker's server (blaze.hpp)
};

std::map<u64, std::unique_ptr<Account>> g_accounts;
std::map<std::string, Account*> g_names;   // in lower case
std::map<u64, Account*> g_discord;         // by Discord's number
std::map<Bytes, std::pair<Account*, Bytes>> g_keys;    // lv_who: whose key, and the key
constexpr size_t kKeys = 20;                // (each game on each PC has one)
std::set<std::string> g_banned;
u8 g_id[16];                               // this server's own number, for good
u64 g_next = 1;
bool g_dirty = false;
u64 g_saved = 0;

std::string lower(std::string s) { for (char& c : s) if (c >= 'A' && c <= 'Z') c += 32; return s; }
long today() { return long(std::time(nullptr) / 86400); }
Account* account(u64 xuid) { auto i = g_accounts.find(xuid); return i == g_accounts.end() ? nullptr : i->second.get(); }
Bytes who_is(const Bytes& verifier) { Bytes w(16); lv_who(verifier.data(), w.data()); return w; }
fs::path file(const char* name) { return fs::path(g_opt.data) / name; }
std::string hex32(u32 v) { char t[9]; std::snprintf(t, sizeof t, "%08x", v); return t; }

bool save() {
  const fs::path to = file("accounts.txt"), tmp = file("accounts.tmp");
  {
    std::ofstream f(tmp, std::ios::trunc | std::ios::binary);
    f << "fourthdown-server 2\nid " << hex(g_id, 16) << "\nnext " << g_next << "\n";
    for (const auto& [x, a] : g_accounts) {
      f << "player " << x << " " << hex(a->verifier, 32) << " " << a->day << " " << a->name << "\n";
      if (a->discord) f << "discord " << x << " " << a->discord << "\n";
      for (const Bytes& k : a->keys) f << "key " << x << " " << hex(k.data(), 32) << "\n";
      for (u64 o : a->friends) f << "friend " << x << " " << o << "\n";
      for (u64 o : a->asked) f << "asked " << x << " " << o << "\n";
      for (u64 o : a->blocked) f << "blocked " << x << " " << o << "\n";
      for (const auto& [t, all] : a->stats)
        for (const auto& [k, s] : all) f << "stat " << x << " " << hex32(t) << " " << k.first << " " << k.second << " " << int(s.type) << " " << s.value << "\n";
      for (const auto& [t, all] : a->kept)
        for (const auto& [k, v] : all) f << "kept " << x << " " << hex32(t) << " " << hex(k.data(), k.size()) << " " << hex(v.data(), v.size()) << "\n";
    }
    f << "end\n";
    f.flush();
    if (!f) { log("cannot write %s", tmp.string().c_str()); return false; }
  }
  std::error_code e;
  fs::rename(tmp, to, e);
  if (e) { log("cannot write %s: %s", to.string().c_str(), e.message().c_str()); return false; }
  g_dirty = false;
  return true;
}

// false = there is a file that cannot be read: better not to start than to write over it.
bool load() {
  std::error_code e;
  fs::create_directories(g_opt.data, e);
  const fs::path from = file("accounts.txt");
  random_bytes(g_id, 16);
  if (!fs::exists(from)) return save();
  std::ifstream f(from, std::ios::binary);
  std::string line, what;
  bool whole = false;
  if (!std::getline(f, line) || (line != "fourthdown-server 2" && line != "fourthdown-server 1")) return false;
  const bool old = line.back() == '1';      // from when NFL 2K5 was the only game
  while (std::getline(f, line)) {
    std::istringstream s(line);
    u64 x = 0, o = 0;
    s >> what;
    if (what == "end") { whole = true; break; }
    if (what == "id") { s >> what; if (!unhex(what, g_id, 16)) return false; }
    else if (what == "next") s >> g_next;
    else if (what == "player") {
      auto a = std::make_unique<Account>();
      s >> a->xuid >> what >> a->day;
      if (!s || !unhex(what, a->verifier, 32)) return false;
      s.get();
      std::getline(s, a->name);
      g_names[lower(a->name)] = a.get();
      g_accounts[a->xuid] = std::move(a);
    } else if (what == "discord") {
      s >> x >> o;
      if (Account* a = account(x); a && s) { a->discord = o; g_discord[o] = a; }
    } else if (what == "key") {
      Bytes k(32);
      s >> x >> what;
      if (!s || !unhex(what, k.data(), 32)) return false;
      if (Account* a = account(x)) { a->keys.push_back(k); g_keys[who_is(k)] = {a, k}; }
    } else if (what == "friend" || what == "asked" || what == "blocked") {
      s >> x >> o;
      if (Account* a = account(x)) (what == "friend" ? a->friends : what == "asked" ? a->asked : a->blocked).insert(o);
    } else if (what == "kept") {
      u32 title = 0;
      std::string k, v;
      s >> x >> std::hex >> title >> std::dec >> k >> v;           // (v can be nothing)
      std::string key(k.size() / 2, 0), value(v.size() / 2, 0);
      if (!title || k.empty() || !unhex(k, key.data(), key.size()) || !unhex(v, value.data(), value.size())) return false;
      if (Account* a = account(x)) a->kept[title][key] = value;
    } else if (what == "stat") {
      u32 title = kFirstTitle, board; int id, type; u64 value;
      s >> x;
      if (!old) s >> std::hex >> title >> std::dec;
      s >> board >> id >> type >> value;
      if (Account* a = account(x); a && s) a->stats[title][{board, uint16_t(id)}] = {u8(type), value};
    }
  }
  if (whole && old) {                      // the older program could not read what we write: it is kept for that
    const fs::path kept = file("accounts-before-games.txt");
    if (!fs::exists(kept)) fs::copy_file(from, kept, e);
    if (e) { log("cannot write %s: %s", kept.string().c_str(), e.message().c_str()); return false; }
    log("accounts.txt is changed to the new form, for several games; %s is how it was", kept.string().c_str());
    g_dirty = true;
  }
  return whole;
}

// ---- The games ---------------------------------------------------------------------------------------------

struct NewsFile {
  fs::path path;
  fs::file_time_type last{};
  bool here = false;
  std::string text;
};
struct Played : Game {                     // a game, and what goes on in it
  NewsFile own;
  std::string news;                        // what its players are shown
  BlazeWorld world;                        // its matches and rooms on its maker's server
  std::map<u32, std::vector<u64>> sorted;  // leaderboards; made again after a change
};
std::map<u32, Played> g_games;             // by title
void sort_again() { for (auto& [t, g] : g_games) g.sorted.clear(); }

bool load_games() {
  const auto add = [](std::istream& f, const std::string& folder, const std::string& what) {
    Played g;
    std::string why;
    g.folder = folder;
    if (!read_game(f, g, why)) { std::printf("%s cannot be used. %s\n", what.c_str(), why.c_str()); return false; }
    g_games[g.title] = std::move(g);
    return true;
  };
  std::error_code e;
  for (const BuiltInGame* b = kBuiltInGames; b->folder; ++b) {
    std::istringstream f(b->text);
    if (!add(f, b->folder, b->folder)) return false;
    for (auto& [t, g] : g_games) if (g.folder == b->folder) g.ea = blaze_config(b->ea);
    fs::create_directories(file("games") / b->folder, e);          // (a place for its news)
  }
  for (const auto& d : fs::directory_iterator(file("games"), e)) {
    const fs::path p = d.path() / "game.txt";
    std::ifstream f(p, std::ios::binary);
    if (f && !add(f, d.path().filename().string(), p.string())) return false;
    if (std::ifstream ea(d.path() / "ea.txt", std::ios::binary); ea)
      for (auto& [t, g] : g_games) if (g.folder == d.path().filename().string()) g.ea = blaze_config({std::istreambuf_iterator<char>(ea), {}});
  }
  for (auto& [t, g] : g_games) g.own.path = file("games") / g.folder / "latestnews.txt";
  return true;
}

// banned.txt in the data folder: a name a line. Read again when it changes.
bool load_banned() {
  static fs::file_time_type last;
  std::error_code e;
  const auto t = fs::last_write_time(file("banned.txt"), e);
  if (e) { const bool had = !g_banned.empty(); g_banned.clear(); last = {}; return had; }
  if (t == last) return false;
  last = t;
  g_banned.clear();
  std::ifstream f(file("banned.txt"));
  for (std::string line; std::getline(f, line);) {
    while (!line.empty() && (u8(line.back()) <= ' ')) line.pop_back();
    if (!line.empty()) g_banned.insert(lower(line));
  }
  log("banned.txt: %zu name%s", g_banned.size(), g_banned.size() == 1 ? "" : "s");
  return true;
}

// latestnews.txt: what the game shows after the sign-in and under LATEST NEWS. The one in the game's own folder (games/nfl2k5), or
// else the one in the data folder, for all games. Read again when it changes.
NewsFile g_news;
std::string plain(const std::string& in) {     // as the game's lettering has it; the file as Notepad writes it
  std::u32string u;
  if (in.size() >= 2 && u8(in[0]) == 0xFF && u8(in[1]) == 0xFE) {
    for (size_t i = 2; i + 1 < in.size(); i += 2) u += char32_t(u8(in[i]) | u8(in[i + 1]) << 8);
  } else
    for (size_t i = 0; i < in.size();) {
      const u8 b = u8(in[i]);
      const int more = b >= 0xF0 ? 3 : b >= 0xE0 ? 2 : b >= 0xC0 ? 1 : 0;
      char32_t v = more ? b & (0x3F >> more) : b;
      int k = 1;
      for (; k <= more && i + k < in.size() && (u8(in[i + k]) & 0xC0) == 0x80; ++k) v = v << 6 | (u8(in[i + k]) & 0x3F);
      if (k <= more) { v = b; k = 1; }         // (not UTF-8)
      u += v;
      i += k;
    }
  std::string out;
  for (char32_t v : u) {
    if (v == 10 || (v >= 32 && v < 127)) out += char(v);
    else if (v == 9) out += "    ";
    else if (v == 0x2018 || v == 0x2019) out += '\'';
    else if (v == 0x201C || v == 0x201D) out += '"';
    else if (v == 0x2013 || v == 0x2014) out += '-';
    else if (v == 0x2026) out += "...";
    else if (v == 0x2022) out += '*';
    else if (v == 0xA0) out += ' ';
    else if (v != 13 && v != 0xFEFF && v >= 32) out += '?';
  }
  const size_t from = out.find_first_not_of('\n'), to = out.find_last_not_of(" \n");
  return to == std::string::npos ? "" : out.substr(from, to + 1 - from);
}
bool load_news(NewsFile& n) {
  std::error_code e;
  const auto t = fs::last_write_time(n.path, e);
  if (e) {
    const bool had = n.here;
    if (had) log("%s is gone", n.path.string().c_str());
    n = {n.path};
    return had;
  }
  if (n.here && t == n.last) return false;
  std::ifstream f(n.path, std::ios::binary);
  if (!f) return false;                    // (just being written: the next second)
  std::string all(65536, 0);
  f.read(all.data(), std::streamsize(all.size()));
  all.resize(size_t(f.gcount()));
  all = plain(all);
  const bool cut = all.size() > LV_NEWS_ROOM, same = n.here && all == n.text;
  if (cut) all.resize(LV_NEWS_ROOM);
  n.here = true;
  n.last = t;
  n.text = all;
  if (!same) log("%s: %zu letters%s", n.path.string().c_str(), all.size(), cut ? ", the rest is too much for the game's page" : "");
  return !same;
}
// The games whose news have changed.
std::set<const Played*> load_news() {
  std::set<const Played*> changed;
  g_news.path = file("latestnews.txt");
  load_news(g_news);
  for (auto& [t, g] : g_games) {
    load_news(g.own);
    const std::string& now = (g.own.here ? g.own : g_news).text;
    if (now != g.news) { g.news = now; changed.insert(&g); }
  }
  return changed;
}

// discord.txt in the data folder: "id <number>" and "secret <text>", from Discord's page for the app. No file: names and keys only.
bool load_discord(std::string& secret) {
  std::ifstream f(file("discord.txt"));
  if (!f) return true;
  for (std::string line; std::getline(f, line);) {
    size_t p = 0;                          // the word, then spaces, "=" or ":", then the rest up to a space
    while (p < line.size() && !std::isalpha(u8(line[p]))) ++p;     // (Notepad's mark at the start of a file too)
    const size_t q = std::min(line.find_first_of(" \t=:", p), line.size());
    const std::string what = line.substr(p, q - p);
    p = std::min(line.find_first_not_of(" \t=:", q), line.size());
    const std::string v = line.substr(p, line.find_first_of(" \t\r", p) - p);
    if (lower(what) == "id") g_opt.discord = std::strtoull(v.c_str(), nullptr, 10);
    else if (lower(what) == "secret") secret = v;
  }
  return g_opt.discord && !secret.empty();
}

// ---- Who is here -------------------------------------------------------------------------------------------

struct Session {
  u64 id = 0;
  u32 host = 0;
  u8 key[16] = {}, open[4] = {};
  std::map<u32, Bytes> attrs;
  u8 attr_count = 0;
};
struct Client;
struct EaHost : BlazeHost {                // what a connection of his game to its maker's server needs of here
  Client& c;
  explicit EaHost(Client& of) : c(of) {}
  Kept& kept(u64 xuid) override;
  void changed(u64) override { g_dirty = true; }
  Kept* kept_of(u64 xuid) override;
  void everybody(const std::function<void(u64, const std::string&, const Kept&)>& each) override;
  const std::map<std::string, Kept>& config() override;
  void note(const std::string& text) override;
  void tell(const std::string& text) override;
  BlazeWorld& world() override;
  bool strangers(u64 other) override;
};
struct Client {
  LvPipe pipe;
  Account* a = nullptr;
  Played* game = nullptr;
  Peer at{};
  u32 id = 0, play[3] = {};
  u8 nonce[16] = {};
  LvPresence presence{};
  Session session;                         // id 0 = none
  Bucket messages, packets, bytes;         // (the last two: to others in his match)
  bool paper = false;                      // the news are to be sent
  std::set<u64> news;                      // friends whose state he has not been told yet
  bool gone = false;
  EaHost ea{*this};
  std::map<u8, std::unique_ptr<Blaze>> wires;
};
Kept& EaHost::kept(u64) { return c.a->kept[c.game->title]; }
Kept* EaHost::kept_of(u64 xuid) { Account* o = account(xuid); return o ? &o->kept[c.game->title] : nullptr; }
void EaHost::everybody(const std::function<void(u64, const std::string&, const Kept&)>& each) {
  for (const auto& [x, a] : g_accounts) if (const auto i = a->kept.find(c.game->title); i != a->kept.end()) each(x, a->name, i->second);
}
const std::map<std::string, Kept>& EaHost::config() { return c.game->ea; }
void EaHost::note(const std::string& text) { if (g_opt.verbose) log("%s: %s", c.a->name.c_str(), text.c_str()); }
void EaHost::tell(const std::string& text) { log("%s: %s", c.a->name.c_str(), text.c_str()); }
BlazeWorld& EaHost::world() { return c.game->world; }
bool EaHost::strangers(u64 other) { const Account* o = account(other); return !o || c.a->blocked.count(other) || o->blocked.count(c.a->xuid); }
struct Invite { u64 from, to, session; u32 state; const Played* game; };   // state: LV_INVITE_YES, LV_INVITE_NO, 0 = no answer yet

std::map<u32, std::unique_ptr<Client>> g_clients;
std::map<u64, Client*> g_online;           // by account
std::vector<Invite> g_invites;

struct Match {
  u8 key[16];
  u32 who[2];
  bool asked[2] = {true, false};
  Peer at[2]{};
  LvPlace own[2][3]{};
  u8 owns[2] = {}, here[2] = {};
  Bucket packets[2], bytes[2];
  u64 used, passed = 0;
};
std::vector<std::unique_ptr<Match>> g_matches;
std::map<u64, std::pair<Match*, int>> g_places;   // match sockets by their address
struct Caller { Bucket hello, names, links; u64 at = 0; };
std::map<u32, Caller> g_callers;           // by IP address
u8 g_cookie_secret[32];

u64 place(const Peer& a) { return u64(a.door) << 48 | u64(a.sin_addr.s_addr) << 16 | a.sin_port; }
std::string where(const sockaddr_in& a) {
  char t[INET_ADDRSTRLEN] = "";
  inet_ntop(AF_INET, &a.sin_addr, t, sizeof t);
  return g_opt.verbose ? std::string(" from ") + t : "";
}

void send_to(const Peer& to, const void* data, int n) {
  sendto(g_doors[to.door].s, static_cast<const char*>(data), n, 0, reinterpret_cast<const sockaddr*>(static_cast<const sockaddr_in*>(&to)), sizeof(sockaddr_in));
}
void out(void* to, const void* data, int n) { send_to(static_cast<Client*>(to)->at, data, n); }

struct Writer {
  Bytes b;
  template <class T> Writer& operator<<(const T& v) { const u8* p = reinterpret_cast<const u8*>(&v); b.insert(b.end(), p, p + sizeof v); return *this; }
  Writer& raw(const void* d, size_t n) { const u8* p = static_cast<const u8*>(d); b.insert(b.end(), p, p + n); return *this; }
};
struct Reader {
  const u8* p; int n; bool ok = true;
  template <class T> T get() { T v{}; if (n < int(sizeof v)) { ok = false; n = 0; return v; } std::memcpy(&v, p, sizeof v); p += sizeof v; n -= int(sizeof v); return v; }
  Bytes take(int k) { if (k < 0 || n < k) { ok = false; return {}; } Bytes b(p, p + k); p += k; n -= k; return b; }
};

void say(Client& c, int kind, const void* body, size_t n) {
  if (!c.gone && !lv_pipe_put(&c.pipe, kind, body, int(n))) c.gone = true;    // he has not confirmed 64 messages: not there any more
}
void say(Client& c, int kind, const Writer& w) { say(c, kind, w.b.data(), w.b.size()); }

// Room in his queue for messages that others cause: nobody can fill it up for him.
bool room(const Client& c) { return c.pipe.next - c.pipe.first < LV_WINDOW / 2; }

Client* client_of(u64 xuid) { auto i = g_online.find(xuid); return i == g_online.end() ? nullptr : i->second; }
Client* client(u32 id) { auto i = g_clients.find(id); return i == g_clients.end() || i->second->gone ? nullptr : i->second.get(); }
bool strangers(const Account& a, const Account& b) { return a.blocked.count(b.xuid) || b.blocked.count(a.xuid); }
bool same_game(const Client& a, const Client& b) { return a.game == b.game && !std::memcmp(a.play, b.play, sizeof a.play); }

// What `to` sees of `f`: friends, those who asked and were asked. Sent from tick(), when there is room.
void show(Client& to, const Account& f) { to.news.insert(f.xuid); }
void show_now(Client& to, const Account& f) {
  bool gone = false;
  LvFriendIs m{};
  const Account& me = *to.a;
  m.xuid = f.xuid;
  std::memcpy(m.name, f.name.c_str(), std::min<size_t>(15, f.name.size()));
  if (me.friends.count(f.xuid)) {
    if (const Client* c = client_of(f.xuid)) {
      m.state = LV_IS_ONLINE;
      if (c->game == to.game) {            // (what the rest means only his game knows)
        m.state |= c->presence.state & (LV_IS_PLAYING | LV_IS_VOICE | LV_IS_JOINABLE);
        m.session = c->presence.session;
        m.bytes = c->presence.bytes;
        std::memcpy(m.data, c->presence.data, std::min<size_t>(m.bytes, sizeof m.data));
      } else {
        std::memcpy(m.data, &c->game->title, 4);
        std::snprintf(reinterpret_cast<char*>(m.data + 4), sizeof m.data - 4, "%s", c->game->name.c_str());
      }
      if (!same_game(to, *c)) m.state &= ~u32(LV_IS_JOINABLE);
    }
    for (const Invite& i : g_invites) {
      if (i.game != to.game) continue;     // (he sees it when he starts that game)
      if (i.from == f.xuid && i.to == me.xuid && !i.state) { m.state |= LV_GOT_INVITE; m.session = i.session; }
      if (i.from == me.xuid && i.to == f.xuid) m.state |= i.state ? i.state : u32(LV_SENT_INVITE);
    }
  } else if (me.asked.count(f.xuid)) m.state = LV_SENT_REQUEST;
  else if (f.asked.count(me.xuid) && !me.blocked.count(f.xuid)) m.state = LV_GOT_REQUEST;
  else gone = true;
  m.gone = gone;
  say(to, LV_FRIEND_IS, &m, sizeof m);
}
void show_both(const Account& a, const Account& b) {
  if (Client* c = client_of(a.xuid)) show(*c, b);
  if (Client* c = client_of(b.xuid)) show(*c, a);
}
void show_friends(const Account& a) {
  for (u64 x : a.friends)
    if (Client* c = client_of(x)) show(*c, a);
}

void drop(Client& c, const char* why) {
  Account& a = *c.a;
  c.gone = true;
  if (client_of(a.xuid) == &c) g_online.erase(a.xuid);
  g_invites.erase(std::remove_if(g_invites.begin(), g_invites.end(), [&](const Invite& i) { return i.from == a.xuid; }), g_invites.end());
  a.day = today();
  g_dirty = true;
  show_friends(a);
  log("%s %s (%zu online)", a.name.c_str(), why, g_online.size());
}

// ---- Signing in --------------------------------------------------------------------------------------------

void cookie_for(const Peer& from, const u8 nonce[16], u64 slot, u8 out16[16]) {
  Writer w;
  u8 h[32];
  w << from.sin_addr.s_addr << from.sin_port << slot;
  w.raw(nonce, 16);
  lv_hmac(g_cookie_secret, 32, w.b.data(), w.b.size(), h);
  std::memcpy(out16, h, 16);
}
void answer(const Peer& to, int kind, const void* body, int n) {
  u8 b[256];
  LvHead h{};
  h.magic = LV_MAGIC;
  h.kind = u8(kind);
  std::memcpy(b, &h, sizeof h);
  std::memcpy(b + sizeof h, body, n);
  send_to(to, b, int(sizeof h) + n);
}
void welcome(Client& c) {
  u8 b[sizeof(LvHead) + sizeof(LvWelcome) + LV_MAC];
  LvWelcome w{};
  std::memcpy(w.nonce, c.nonce, 16);
  w.id = c.id;
  w.xuid = c.a->xuid;
  w.players = uint16_t(std::count_if(g_online.begin(), g_online.end(), [&](const auto& o) { return o.second->game == c.game; }));
  std::strncpy(w.server, g_opt.name.c_str(), sizeof w.server - 1);
  std::strncpy(w.name, c.a->name.c_str(), sizeof w.name - 1);
  send_to(c.at, b, lv_seal(&c.pipe, b, LV_WELCOME, 0, &w, sizeof w));
}

// 1 to 15 letters the game can show, none at the ends that cannot be seen.
bool good_name(const std::string& n) {
  if (n.empty() || n.size() > 15 || n.front() == ' ' || n.back() == ' ' || n.find("  ") != std::string::npos) return false;
  return std::all_of(n.begin(), n.end(), [](char c) { return c >= 32 && c < 127; });
}

void login(const Peer& from, u32 title, const LvLogin& l) {
  const u64 now = now_ms(), slot = now / 30000;
  Caller& caller = g_callers[from.sin_addr.s_addr];
  LvRefused no{};
  u8 cookie[16], older[16], proof[32], key[32];
  std::memcpy(no.nonce, l.nonce, 16);
  const auto refuse = [&](int why) { no.why = u8(why); answer(from, LV_REFUSED, &no, sizeof no); };
  cookie_for(from, l.nonce, slot, cookie);
  cookie_for(from, l.nonce, slot - 1, older);
  if (!lv_same(cookie, l.cookie, 16) && !lv_same(older, l.cookie, 16)) return;
  for (auto& [id, c] : g_clients)          // our answer was lost: again
    if (!c->gone && !std::memcmp(c->nonce, l.nonce, 16) && place(c->at) == place(from)) { welcome(*c); return; }
  if (l.version != LV_VERSION) return refuse(LV_OTHER_VERSION);
  const auto game = g_games.find(title ? title : kFirstTitle);
  if (game == g_games.end() || game->second.x360 != (from.door == 1)) return refuse(LV_OTHER_GAME);
  std::string name(l.name, strnlen(l.name, 15));
  Bytes linked;
  if (g_opt.discord) {                     // his key says who he is; the name is Discord's
    const auto k = g_keys.find(Bytes(l.who, l.who + 16));
    if (k == g_keys.end()) return refuse(LV_NEEDS_DISCORD);
    linked = k->second.second;
    name = k->second.first->name;
  }
  if (!good_name(name)) return refuse(LV_BAD_NAME);
  if (g_banned.count(lower(name))) return refuse(LV_BANNED);
  auto known = g_names.find(lower(name));
  const u8* verifier = g_opt.discord ? linked.data() : known != g_names.end() ? known->second->verifier : l.verifier;
  if (known == g_names.end() && !l.is_new) return refuse(g_opt.closed ? LV_CLOSED : LV_NO_ACCOUNT);
  lv_prove(verifier, l.nonce, l.cookie, 1, proof);
  if (!lv_same(proof, l.proof, 32)) return refuse(LV_NAME_TAKEN);
  if (known == g_names.end()) {
    if (g_opt.closed) return refuse(LV_CLOSED);
    if (g_accounts.size() >= g_opt.accounts) return refuse(LV_FULL);
    if (!caller.names.take(now, 5.0 / 3600, 5)) return refuse(LV_LATER);
  }
  Account* a = known != g_names.end() ? known->second : nullptr;
  Client* old = a ? client_of(a->xuid) : nullptr;
  if (!old && g_online.size() >= g_opt.players) return refuse(LV_FULL);
  if (!a) {
    auto n = std::make_unique<Account>();
    a = n.get();
    a->xuid = kXuidBase + g_next++;
    a->name = name;
    std::memcpy(a->verifier, l.verifier, 32);
    g_names[lower(name)] = a;
    g_accounts[a->xuid] = std::move(n);
    log("%s is new", name.c_str());
  }
  if (old) {                               // the same player on another PC, or his PC has started again
    const u8 why = LV_ELSEWHERE;
    say(*old, LV_KICK, &why, 1);
    lv_pipe_run(&old->pipe, now, 0, out, old);
    drop(*old, "signed in again");
  }
  a->day = today();
  g_dirty = true;
  auto c = std::make_unique<Client>();
  do random_bytes(&c->id, 4); while (!(c->id &= 0xFFFFFF) || g_clients.count(c->id));    // (it becomes 10.x.x.x in the game)
  c->a = a;
  c->game = &game->second;
  c->at = from;
  std::memcpy(c->nonce, l.nonce, 16);
  std::memcpy(c->play, l.play, sizeof c->play);
  lv_prove(verifier, l.nonce, l.cookie, 0, key);
  lv_pipe_open(&c->pipe, c->id, key, 1, now);
  g_online[a->xuid] = c.get();
  Client& me = *(g_clients[c->id] = std::move(c));
  log("%s signed in to %s%s (%zu online)", a->name.c_str(), me.game->name.c_str(), where(from).c_str(), g_online.size());
  welcome(me);
  me.paper = !me.game->news.empty();
  for (u64 x : a->friends) if (Account* f = account(x)) show(me, *f);
  for (u64 x : a->asked) if (Account* f = account(x)) show(me, *f);
  int asks = 0;
  for (auto& [x, f] : g_accounts) if (f->asked.count(a->xuid) && !a->blocked.count(x) && ++asks < 20) show(me, *f);
  show_friends(*a);
}

// ---- With Discord --------------------------------------------------------------------------------------------

struct Link {                              // a player who comes from Discord's page
  Peer from{};
  LvLinked is{};                           // LV_WAIT until Discord has answered
  Bytes verifier;
  u64 at = 0;
};
std::map<Bytes, Link> g_links;             // by nonce

void unlink(const Bytes& who) {
  const auto i = g_keys.find(who);
  if (i == g_keys.end()) return;
  auto& k = i->second.first->keys;
  k.erase(std::remove(k.begin(), k.end(), i->second.second), k.end());
  g_keys.erase(i);
  g_dirty = true;
}

// A Discord user name as the game can show it, and nobody else's here.
std::string free_name(const std::string& from, const Account* self) {
  std::string n;
  for (char c : from) if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '.') n += c;
    else if (c == '_') n += '-';              // (the game has no "_", Discord's names no "-")
  if (n.empty()) n = "player";
  n.resize(std::min<size_t>(n.size(), 15));
  for (int i = 1;; ++i) {
    const std::string more = i == 1 ? "" : std::to_string(i), t = n.substr(0, 15 - more.size()) + more;
    const auto k = g_names.find(lower(t));
    if (k == g_names.end() || k->second == self) return t;
  }
}

// Discord has said who he is: his account, new or not, gets this PC's key. LV_OK or why not.
int linked(Link& l, u64 discord, const std::string& user) {
  Caller& caller = g_callers[l.from.sin_addr.s_addr];
  const u64 now = now_ms();
  caller.at = now;
  const auto d = g_discord.find(discord);
  Account* a = d != g_discord.end() ? d->second : nullptr;
  if (!a)                                  // somebody from before Discord, with this key: he keeps his records
    for (auto& [x, o] : g_accounts)
      if (!o->discord && !std::memcmp(o->verifier, l.verifier.data(), 32) && (!a || o->day > a->day)) a = o.get();
  if (a && g_banned.count(lower(a->name))) return LV_BANNED;       // (under the name he had: another one there does not help)
  const std::string name = free_name(user, a);
  if (g_banned.count(lower(name))) return LV_BANNED;
  if (!a) {
    if (g_opt.closed) return LV_CLOSED;
    if (g_accounts.size() >= g_opt.accounts) return LV_FULL;
    if (!caller.names.take(now, 5.0 / 3600, 5)) return LV_LATER;
    auto n = std::make_unique<Account>();
    a = n.get();
    a->xuid = kXuidBase + g_next++;
    random_bytes(a->verifier, 32);         // (nobody's: without Discord this name is nobody's to take)
    g_accounts[a->xuid] = std::move(n);
    log("%s is new, from Discord", name.c_str());
  } else if (a->name != name) {
    log("%s is called %s now", a->name.c_str(), name.c_str());
    g_names.erase(lower(a->name));
  }
  a->name = name;
  g_names[lower(name)] = a;
  a->discord = discord;
  g_discord[discord] = a;
  a->day = today();
  const Bytes who = who_is(l.verifier);
  unlink(who);
  while (a->keys.size() >= kKeys) unlink(who_is(Bytes(a->keys.front())));
  a->keys.push_back(l.verifier);
  g_keys[who] = {a, l.verifier};
  g_dirty = true;
  std::memset(l.is.name, 0, sizeof l.is.name);
  std::memcpy(l.is.name, name.data(), name.size());
  log("%s has linked a PC%s", name.c_str(), where(l.from).c_str());
  return LV_OK;
}

void link(const Peer& from, const LvLink& q) {
  const u64 now = now_ms(), slot = now / 30000;
  const Bytes nonce(q.nonce, q.nonce + 16), who(q.who, q.who + 16);
  LvLinked is{};
  std::memcpy(is.nonce, q.nonce, 16);
  const auto say_it = [&](int why) { is.why = u8(why); answer(from, LV_LINKED, &is, sizeof is); };
  if (const auto i = g_links.find(nonce); i != g_links.end()) {    // he asks again
    if (place(i->second.from) == place(from)) answer(from, LV_LINKED, &i->second.is, sizeof i->second.is);
    return;
  }
  u8 cookie[16], older[16], proof[32];
  cookie_for(from, q.nonce, slot, cookie);
  cookie_for(from, q.nonce, slot - 1, older);
  if (!lv_same(cookie, q.cookie, 16) && !lv_same(older, q.cookie, 16)) return;
  if (q.version != LV_VERSION) return say_it(LV_OTHER_VERSION);
  if (!g_opt.discord) return say_it(LV_NO_DISCORD);
  if (q.what != LV_L_LINK) {               // who is this key? or: forget it
    const auto k = g_keys.find(who);
    if (k == g_keys.end()) return say_it(LV_NEEDS_DISCORD);
    lv_prove(k->second.second.data(), q.nonce, q.cookie, 1, proof);
    if (!lv_same(proof, q.proof, 32)) return say_it(LV_NEEDS_DISCORD);
    if (q.what == LV_L_UNLINK) {
      log("%s has unlinked a PC", k->second.first->name.c_str());
      unlink(who);
      return say_it(LV_NEEDS_DISCORD);
    }
    std::memcpy(is.name, k->second.first->name.c_str(), k->second.first->name.size());
    return say_it(g_banned.count(lower(k->second.first->name)) ? LV_BANNED : LV_OK);
  }
  if (q.host[63] || q.code[159] || !q.code[0]) return;
  if (!g_opt.address.empty() && std::find(g_opt.address.begin(), g_opt.address.end(), q.host) == g_opt.address.end()) return say_it(LV_WRONG_ADDRESS);
  Caller& caller = g_callers[from.sin_addr.s_addr];
  if (g_links.size() >= 500 || !caller.links.take(now, 20.0 / 600, 20)) return say_it(LV_LATER);
  DiscordAsk ask;
  char v[65];
  lv_code_verifier(q.seed, q.verifier, g_id, q.host, v);
  std::memcpy(ask.nonce, q.nonce, 16);
  ask.code = q.code;
  ask.verifier = v;
  if (!discord_ask(ask)) return say_it(LV_LATER);
  Link& l = g_links[nonce];
  l.from = from;
  l.verifier.assign(q.verifier, q.verifier + 32);
  l.at = now;
  is.why = LV_WAIT;
  l.is = is;
  answer(from, LV_LINKED, &l.is, sizeof l.is);
}

void link_answers() {
  for (const DiscordIs& a : discord_answers()) {
    const auto i = g_links.find(Bytes(a.nonce, a.nonce + 16));
    if (i == g_links.end()) continue;
    Link& l = i->second;
    if (!a.id) log("a Discord sign-in%s failed: %s", where(l.from).c_str(), a.why.c_str());
    l.is.why = u8(a.id ? linked(l, a.id, a.name) : LV_NO_DISCORD);
    answer(l.from, LV_LINKED, &l.is, sizeof l.is);
  }
}

// ---- What the players ask for --------------------------------------------------------------------------------

void session_put(Client& c, Reader& r) {
  const LvSessionPut p = r.get<LvSessionPut>();
  Session s;
  if (p.id && p.id != c.session.id) return;
  size_t all = 0;
  for (int i = 0; i < p.attrs && r.ok; ++i) {
    const LvAttr a = r.get<LvAttr>();
    s.attrs[a.id] = r.take(a.bytes);
  }
  if (p.id)
    for (const auto& [k, v] : c.session.attrs) s.attrs.emplace(k, v);      // a change names only what is new
  for (const auto& [k, v] : s.attrs) all += sizeof(LvAttr) + v.size();
  if (!r.ok || all > kSessionAttrs) return;
  s.attr_count = u8(s.attrs.size());
  std::memcpy(s.open, p.open, 4);
  s.host = c.id;
  s.id = p.id ? p.id : random64();
  if (p.id) {
    std::memcpy(s.key, c.session.key, 16);
  } else {
    random_bytes(s.key, 16);
    log("%s opens a match", c.a->name.c_str());
  }
  c.session = std::move(s);
  LvSessionIs is;
  is.id = c.session.id;
  std::memcpy(is.key, c.session.key, 16);
  say(c, LV_SESSION_IS, &is, sizeof is);
}

void search(Client& c, Reader& r) {
  const LvSearch q = r.get<LvSearch>();
  std::vector<LvFilter> filters;
  for (int i = 0; i < q.filters; ++i) filters.push_back(r.get<LvFilter>());
  if (!r.ok) return;
  std::vector<Client*> found;
  for (auto& [id, h] : g_clients) {
    const Session& s = h->session;
    if (h->gone || !s.id || h.get() == &c || !same_game(*h, c) || strangers(*h->a, *c.a)) continue;
    if (q.session ? s.id != q.session : !s.open[1]) continue;
    bool fits = true;
    for (const LvFilter& f : filters) {
      const auto a = s.attrs.find(f.id);
      int64_t v = 0;
      if (a == s.attrs.end() || a->second.size() != 8) { fits = false; break; }
      std::memcpy(&v, a->second.data(), 8);
      if (v != f.value) { fits = false; break; }
    }
    if (fits) found.push_back(h.get());
  }
  std::shuffle(found.begin(), found.end(), std::minstd_rand(u32(random64())));      // (no more than `most`: others next time)
  found.resize(std::min<size_t>({found.size(), q.most, 25}));
  for (Client* h : found) {
    if (!room(c)) break;
    const Session& s = h->session;
    LvFound f{};
    f.req = q.req;
    f.id = s.id;
    f.host = s.host;
    std::memcpy(f.key, s.key, 16);
    std::memcpy(f.open, s.open, 4);
    f.ping = uint16_t(std::min(60000, std::max(0, h->pipe.ping) + std::max(0, c.pipe.ping)));
    f.attrs = s.attr_count;
    Writer w;
    w << f;
    for (const auto& [id, v] : s.attrs) { w << LvAttr{id, uint16_t(v.size())}; w.raw(v.data(), v.size()); }
    say(c, LV_FOUND, w);
  }
  say(c, LV_FOUND_END, &q.req, 4);
}

void friend_do(Client& c, const LvFriendDo& d) {
  Account& me = *c.a;
  Account* o = account(d.xuid);
  if (!o || o == &me) return;
  switch (d.what) {
    case LV_F_ASK:
      if (me.friends.count(o->xuid)) break;
      me.blocked.erase(o->xuid);
      if (o->asked.count(me.xuid)) {       // he asked first: that is a yes
        o->asked.erase(me.xuid);
        me.friends.insert(o->xuid);
        o->friends.insert(me.xuid);
      } else if (!o->blocked.count(me.xuid) && me.friends.size() + me.asked.size() < kFriends && o->friends.size() < kFriends) me.asked.insert(o->xuid);
      break;
    case LV_F_YES:
      if (o->asked.erase(me.xuid)) { me.friends.insert(o->xuid); o->friends.insert(me.xuid); }
      break;
    case LV_F_BLOCK:
      if (me.blocked.size() < 500) me.blocked.insert(o->xuid);
      [[fallthrough]];
    case LV_F_NO:
      o->asked.erase(me.xuid);
      break;
    case LV_F_DROP:
      me.friends.erase(o->xuid);
      o->friends.erase(me.xuid);
      me.asked.erase(o->xuid);
      break;
    default: return;
  }
  g_dirty = true;
  show_both(me, *o);
}

void invite_do(Client& c, const LvInviteDo& d) {
  Account& me = *c.a;
  std::vector<u64> changed;
  if (d.what == LV_I_SEND) {
    Account* o = account(d.xuid);
    if (!o || !me.friends.count(d.xuid) || strangers(me, *o)) return;
    g_invites.erase(std::remove_if(g_invites.begin(), g_invites.end(), [&](const Invite& i) { return i.from == me.xuid && i.to == d.xuid; }), g_invites.end());
    if (client_of(d.xuid)) g_invites.push_back({me.xuid, d.xuid, d.session, 0, c.game});
    changed.push_back(d.xuid);
    log("%s invites %s", me.name.c_str(), o->name.c_str());
  } else if (d.what == LV_I_REVOKE) {
    for (size_t i = 0; i < g_invites.size();)
      if (g_invites[i].from == me.xuid && (!d.xuid || g_invites[i].to == d.xuid) && (!d.session || g_invites[i].session == d.session)) {
        changed.push_back(g_invites[i].to);
        g_invites.erase(g_invites.begin() + i);
      } else ++i;
  } else {
    for (Invite& i : g_invites)
      if (i.from == d.xuid && i.to == me.xuid && !i.state) { i.state = d.what == LV_I_YES ? LV_INVITE_YES : LV_INVITE_NO; changed.push_back(d.xuid); }
  }
  for (u64 x : changed) if (Account* o = account(x)) show_both(me, *o);
}

// ---- Leaderboards ------------------------------------------------------------------------------------------

// Which ones there are is the game's (game.txt). A player is in one with the first ranked match in it, sorted by value 0xFFFE of
// it: what the game sends itself, or, in one of them, a rating made here: how good he is, as in chess (rate).
int64_t value_of(const Account& a, const Game& g, u32 board, uint16_t id) {
  const auto t = a.stats.find(g.title);
  if (t == a.stats.end()) return 0;
  const auto i = t->second.find({board, id});
  if (i == t->second.end()) return 0;
  return i->second.type == 1 ? int32_t(i->second.value) : i->second.type == 2 ? int64_t(i->second.value) : 0;
}
int64_t rating(const Account& a, const Game& g, u32 board) {
  const int64_t r = value_of(a, g, board, LV_STAT_RATING);
  return board == g.rated && !r ? g.first : r;
}
int64_t matches_of(const Account& a, const Game& g, u32 board) { return value_of(a, g, g.matches_board ? g.matches_board : board, g.matches); }
const std::vector<u64>& board(Played& g, u32 which) {
  static const std::vector<u64> none;
  if (!g.boards.count(which)) return none;
  if (auto i = g.sorted.find(which); i != g.sorted.end()) return i->second;
  struct Row { int64_t rating, then, matches; const Account* a; };
  std::vector<Row> rows;
  for (const auto& [x, a] : g_accounts)
    if (const int64_t n = matches_of(*a, g, which); n > 0 && !g_banned.count(lower(a->name)))
      rows.push_back({rating(*a, g, which), g.then_board ? value_of(*a, g, g.then_board, g.then_value) : 0, n, a.get()});
  const bool least = g.least.count(which);
  std::sort(rows.begin(), rows.end(), [least](const Row& a, const Row& b) {
    if (least) if (const double x = double(a.rating) / a.matches, y = double(b.rating) / b.matches; x != y) return x < y;
    return !least && a.rating != b.rating ? a.rating > b.rating : a.then != b.then ? a.then > b.then : a.matches != b.matches ? a.matches < b.matches : a.a->xuid < b.a->xuid;
  });
  std::vector<u64> sorted;
  for (const Row& r : rows) sorted.push_back(r.a->xuid);
  return g.sorted[which] = std::move(sorted);
}
// A value as the game asks for it: one he has sent, or his rating or place.
Stat stat_of(const Account& a, Played& g, u32 which, uint16_t id) {
  if (id == LV_STAT_RANK) {
    const auto& b = board(g, which);
    const auto i = std::find(b.begin(), b.end(), a.xuid);
    return i == b.end() ? Stat{0, 0} : Stat{1, u64(i - b.begin() + 1)};
  }
  if (id == LV_STAT_RATING && g.rated && which == g.rated) return matches_of(a, g, which) > 0 ? Stat{2, u64(rating(a, g, which))} : Stat{0, 0};
  const auto t = a.stats.find(g.title);
  if (t == a.stats.end()) return {0, 0};
  const auto i = t->second.find({which, id});
  return i == t->second.end() ? Stat{0, 0} : i->second;
}
void board_get(Client& c, Reader& r) {
  const LvBoardGet q = r.get<LvBoardGet>();
  if (!r.ok || q.values > LV_ROW_VALUES || r.n != 2 * q.values) return;
  std::vector<uint16_t> ids;
  for (int i = 0; i < q.values; ++i) ids.push_back(r.get<uint16_t>());
  const auto& b = board(*c.game, q.board);
  const size_t from = q.from ? q.from - 1 : 0;
  LvBoardIs head{};
  head.req = q.req;
  head.all = u32(b.size());
  head.rows = u8(from < b.size() ? std::min<size_t>({q.rows, LV_ROWS, b.size() - from}) : 0);
  const int most = int((LV_BODY - sizeof head) / (sizeof(LvBoardRow) + ids.size() * sizeof(LvBoardValue)));
  do {
    head.count = u8(std::min(most, head.rows - head.first));
    Writer w;
    w << head;
    for (int i = 0; i < head.count; ++i) {
      const Account& a = *account(b[from + head.first + i]);
      LvBoardRow row{};
      row.xuid = a.xuid;
      std::snprintf(row.name, sizeof row.name, "%s", a.name.c_str());
      w << row;
      for (const uint16_t id : ids) { const Stat s = stat_of(a, *c.game, q.board, id); w << LvBoardValue{s.type, s.value}; }
    }
    say(c, LV_BOARD_IS, w);
    head.first += head.count;
  } while (head.first < head.rows);
}

// The rating after a ranked match. Both of them say how it went, one after the other, each for himself; both are rated by what
// they had when the match began. Without a match that was arranged here, or a second time, nothing happens.
struct Rated { double before[2]; bool said[2] = {}; double won[2] = {}; u64 at = 0; };
std::map<std::tuple<u32, u64, u64>, Rated> g_rated;          // by game, and who

void rate_begin(const Game& g, const Account& a, const Account& b) {
  if (!g.rated) return;
  const Account& x = a.xuid < b.xuid ? a : b;
  const Account& y = a.xuid < b.xuid ? b : a;
  g_rated[{g.title, x.xuid, y.xuid}] = {{double(rating(x, g, g.rated)), double(rating(y, g, g.rated))}, {}, {}, now_ms()};
}
void rate(Played& g, Account& a, const LvRate& q) {
  const auto i = g_rated.find({g.title, std::min(a.xuid, q.with), std::max(a.xuid, q.with)});
  const int me = a.xuid < q.with ? 0 : 1;
  if (i == g_rated.end() || i->second.said[me] || !(q.won >= 0 && q.won <= 1 && q.weight >= 0 && q.weight <= 1)) return;
  Rated& m = i->second;
  m.said[me] = true;
  m.won[me] = q.won;
  const double expected = 1 / (1 + std::pow(10.0, (m.before[!me] - m.before[me]) / g.width));
  const int64_t now = std::max<int64_t>(1, std::llround(double(rating(a, g, g.rated)) + g.step * q.weight * (q.won - expected)));
  log("%s %s: rating %lld, was %.0f", a.name.c_str(), q.won > 0.5 ? "has won" : "has lost", (long long)now, m.before[me]);
  if (m.said[!me] && m.won[0] + m.won[1] != 1) log("(the two do not agree who has won)");
  a.stats[g.title][{g.rated, LV_STAT_RATING}] = {2, u64(now)};
  g.sorted.clear();
  g_dirty = true;
}

void match_with(Client& c, u32 id) {
  Client* o = client(id);
  if (!o || o == &c || !same_game(c, *o) || strangers(*c.a, *o->a)) return;
  Match* m = nullptr;
  for (auto& x : g_matches)
    for (int side = 0; side < 2; ++side)
      if (x->who[side] == c.id && x->who[!side] == o->id && !(x->asked[0] && x->asked[1])) m = x.get();      // (his own first question again?)
  if (m) {
    const int side = m->who[0] == c.id ? 0 : 1;
    if (!m->asked[side]) { m->asked[side] = true; rate_begin(*c.game, *c.a, *o->a); log("%s plays %s", c.a->name.c_str(), o->a->name.c_str()); }
  } else {
    auto n = std::make_unique<Match>();
    m = n.get();
    random_bytes(m->key, 16);
    m->who[0] = c.id;
    m->who[1] = o->id;
    g_matches.push_back(std::move(n));
  }
  m->used = now_ms();
  LvMatchKey k;
  k.with = o->id;
  std::memcpy(k.key, m->key, 16);
  say(c, LV_MATCH_KEY, &k, sizeof k);
}

// A connection of his game to its maker's own server: there is none any more, blaze.cpp answers. What it says goes out as fast
// as he takes it (wires_run), and leaves room for the rest.
void wire(Client& c, Reader& r) {
  const LvWire w = r.get<LvWire>();
  if (!r.ok || c.game->ea.empty()) return;
  if (w.what == LV_W_OPEN) {
    c.wires.erase(w.wire);
    if (c.wires.size() < LV_WIRES) c.wires[w.wire] = std::make_unique<Blaze>(c.ea, c.a->xuid, c.a->name);
    return;
  }
  const auto i = c.wires.find(w.wire);
  if (i == c.wires.end()) return;
  if (w.what == LV_W_CLOSE) c.wires.erase(i);
  else if (w.what == LV_W_DATA) i->second->in(r.p, size_t(r.n));
}
void wires_run(Client& c) {
  for (auto i = c.wires.begin(); i != c.wires.end();) {
    Blaze& b = *i->second;
    b.run(now_ms());
    size_t sent = 0;
    while (sent < b.out.size() && room(c)) {
      const size_t n = std::min<size_t>(b.out.size() - sent, LV_WIRE_PART);
      Writer w;
      w << LvWire{i->first, LV_W_DATA};
      w.raw(b.out.data() + sent, n);
      say(c, LV_WIRED, w);
      sent += n;
    }
    b.out.erase(0, sent);
    if (b.out.size() > (4 << 20)) { b.out.clear(); b.over = true; }        // (he asks and does not listen)
    if (b.over && b.out.empty() && room(c)) {
      say(c, LV_WIRED, Writer() << LvWire{i->first, LV_W_CLOSE});
      i = c.wires.erase(i);
    } else ++i;
  }
}

void handle(Client& c, int kind, const u8* body, int n) {
  Reader r{body, n};
  switch (kind) {
    case LV_SESSION: return session_put(c, r);
    case LV_SESSION_END: if (r.get<u64>() == c.session.id) c.session = {}; return;
    case LV_SEARCH: return search(c, r);
    case LV_PRESENCE: {
      LvPresence p = r.get<LvPresence>();
      if (!r.ok) return;
      p.bytes = std::min<u8>(p.bytes, sizeof p.data);
      if (!std::memcmp(&p, &c.presence, sizeof p)) return;
      c.presence = p;
      return show_friends(*c.a);
    }
    case LV_FRIEND: { const LvFriendDo d = r.get<LvFriendDo>(); if (r.ok) friend_do(c, d); return; }
    case LV_INVITE: { const LvInviteDo d = r.get<LvInviteDo>(); if (r.ok) invite_do(c, d); return; }
    case LV_TELL: {
      Client* to = client(r.get<u32>());
      if (!r.ok || !to || r.n > 1024 || !room(*to) || strangers(*c.a, *to->a) || !same_game(c, *to)) return;
      Writer w;
      w << c.id;
      w.raw(r.p, r.n);
      return say(*to, LV_TOLD, w);
    }
    case LV_MATCH: { const u32 id = r.get<u32>(); if (r.ok) match_with(c, id); return; }
    case LV_STATS_PUT: {
      Stats& all = c.a->stats[c.game->title];
      while (r.n >= int(sizeof(LvStat))) {
        const LvStat s = r.get<LvStat>();
        if (s.id == LV_STAT_RANK || (s.id == LV_STAT_RATING && c.game->rated && s.board == c.game->rated)) continue;     // (ours)
        if (all.size() < kStats || all.count({s.board, s.id})) all[{s.board, s.id}] = {s.type, s.value};
      }
      c.game->sorted.clear();
      g_dirty = true;
      return;
    }
    case LV_BOARD_GET: return board_get(c, r);
    case LV_WIRE: return wire(c, r);
    case LV_RATE: { const LvRate q = r.get<LvRate>(); if (r.ok) rate(*c.game, *c.a, q); return; }
    case LV_STATS_GET: {
      const u32 req = r.get<u32>();
      const Account* a = account(r.get<u64>());
      if (!r.ok) return;
      Writer w;
      w << req;
      while (r.n >= int(sizeof(LvStat))) {
        LvStat s = r.get<LvStat>();
        const Stat v = a ? stat_of(*a, *c.game, s.board, s.id) : Stat{0, 0};
        s.type = v.type;
        s.value = v.value;
        w << s;
      }
      return say(c, LV_STATS_ARE, w);
    }
  }
}

// ---- Two match sockets that look for each other ------------------------------------------------------------

void meet(const Peer& from, const LvMeet& q) {
  if (q.side > 1) return;
  for (auto& x : g_matches) {
    Match& m = *x;
    if (!lv_same(m.key, q.key, 16)) continue;
    const int me = q.side, he = !me;
    if (m.here[me] && place(m.at[me]) != place(from)) g_places.erase(place(m.at[me]));
    m.at[me] = from;
    m.here[me] = 1;
    m.owns[me] = std::min<u8>(q.places, 3);
    std::memcpy(m.own[me], q.own, sizeof q.own);
    m.used = now_ms();
    g_places[place(from)] = {&m, me};
    LvMet a{};
    a.magic = LV_MEET_MAGIC;
    std::memcpy(a.key, m.key, 16);
    a.side = u8(he);
    if (m.here[he]) {
      a.at[a.places++] = {m.at[he].sin_addr.s_addr, m.at[he].sin_port};
      if (m.at[he].sin_addr.s_addr == from.sin_addr.s_addr)      // behind the same router: its addresses in there too
        for (int i = 0; i < m.owns[he]; ++i) a.at[a.places++] = m.own[he][i];
    }
    return send_to(from, &a, sizeof a);
  }
}

void pass_on(const Peer& from, const u8* data, int n) {
  const auto i = g_places.find(place(from));
  if (i == g_places.end()) return;
  Match& m = *i->second.first;
  const int me = i->second.second;
  const u64 now = now_ms();
  if (!m.here[!me] || !m.packets[me].take(now, 400, 800) || !m.bytes[me].take(now, 150000, 300000, n)) return;
  if (!m.passed) log("a match goes through this server");
  m.passed += n;
  m.used = now;
  send_to(m.at[!me], data, n);
}

void packet(const Peer& from, const u8* data, int n) {
  const u64 now = now_ms();
  u32 magic;
  if (n < 4) return;
  std::memcpy(&magic, data, 4);
  if (magic == kMatchMagic) return pass_on(from, data, n);
  if (magic == LV_MEET_MAGIC && n == sizeof(LvMeet)) { LvMeet q; std::memcpy(&q, data, sizeof q); return meet(from, q); }
  LvHead h;
  if (magic != LV_MAGIC || n < int(sizeof h)) return;
  std::memcpy(&h, data, sizeof h);
  if (h.kind == LV_HELLO || h.kind == LV_LOGIN || h.kind == LV_LINK) {
    if (g_callers.size() >= kCallers && !g_callers.count(from.sin_addr.s_addr)) return;     // (made-up addresses: they are forgotten after a minute)
    Caller& c = g_callers[from.sin_addr.s_addr];
    c.at = now;
    if (!c.hello.take(now, 4, 40)) return;
    if (h.kind == LV_HELLO && n == int(sizeof h + sizeof(LvHello))) {
      LvHello q;
      LvCookie a;
      std::memcpy(&q, data + sizeof h, sizeof q);
      if (q.version != LV_VERSION) {
        LvRefused no{};
        std::memcpy(no.nonce, q.nonce, 16);
        no.why = LV_OTHER_VERSION;
        return answer(from, LV_REFUSED, &no, sizeof no);
      }
      cookie_for(from, q.nonce, now / 30000, a.cookie);
      std::memcpy(a.server, g_id, 16);
      a.discord = g_opt.discord;
      answer(from, LV_COOKIE, &a, sizeof a);
    } else if (h.kind == LV_LOGIN && n == int(sizeof h + sizeof(LvLogin))) {
      LvLogin l;
      std::memcpy(&l, data + sizeof h, sizeof l);
      login(from, h.id, l);
    } else if (h.kind == LV_LINK && n == int(sizeof h + sizeof(LvLink))) {
      LvLink l;
      std::memcpy(&l, data + sizeof h, sizeof l);
      link(from, l);
    }
    return;
  }
  Client* c = client(h.id);
  if (!c) return;
  int kind, bytes, fresh;
  const u8* body;
  const int what = lv_pipe_take(&c->pipe, data, n, now, &kind, &body, &bytes, &fresh);
  if (!what) return;
  if (fresh) c->at = from;                 // (his router may have given him another port)
  if (what == 3) return drop(*c, "signed out");
  if (what == 4) {                         // for somebody in his match
    LvPeer p;
    if (kind != LV_PEER || bytes < int(sizeof p) || c->game->ea.empty()) return;
    std::memcpy(&p, body, sizeof p);
    Client* to = client_of(p.xuid);
    if (!to || to == c || to->gone || to->game != c->game || !c->game->world.together(c->a->xuid, p.xuid)) return;
    if (!c->packets.take(now, 600, 1200) || !c->bytes.take(now, 300000, 600000, bytes)) return;
    Bytes on(body, body + bytes);
    p.xuid = c->a->xuid;
    std::memcpy(on.data(), &p, sizeof p);
    u8 b[sizeof(LvHead) + LV_PEER_ROOM + LV_MAC];
    out(to, b, lv_seal(&to->pipe, b, LV_PEERED, 0, on.data(), bytes));
    return;
  }
  if (what == 2) {
    if (!c->messages.take(now, 30, 200)) { log("%s: too many messages", c->a->name.c_str()); return drop(*c, "was signed out"); }
    handle(*c, kind, body, bytes);
  }
}

// ---- Every 10 ms -------------------------------------------------------------------------------------------

void tick() {
  const u64 now = now_ms();
  static u64 second = 0;
  for (auto& [id, c] : g_clients) {
    if (c->gone) continue;
    if (c->paper && room(*c)) {
      const int parts = std::max(1, int((c->game->news.size() + LV_NEWS_PART - 1) / LV_NEWS_PART));
      for (int i = 0; i < parts; ++i) {
        std::string b{char(i), char(parts)};
        b += c->game->news.substr(size_t(i) * LV_NEWS_PART, LV_NEWS_PART);
        say(*c, LV_NEWS, b.data(), b.size());
      }
      c->paper = false;
    }
    while (!c->news.empty() && room(*c)) {
      if (const Account* f = account(*c->news.begin())) show_now(*c, *f);
      c->news.erase(c->news.begin());
    }
    wires_run(*c);
    lv_pipe_run(&c->pipe, now, 10000, out, c.get());
    if (now - c->pipe.heard > kSilence) drop(*c, "is gone");
  }
  for (auto i = g_clients.begin(); i != g_clients.end();)
    if (i->second->gone) {
      if (client_of(i->second->a->xuid) == i->second.get()) drop(*i->second, "is gone");
      i = g_clients.erase(i);
    } else ++i;
  if (g_opt.discord) link_answers();
  if (now - second < 1000) return;
  second = now;
  for (auto i = g_links.begin(); i != g_links.end();) i = now - i->second.at > 120000 ? g_links.erase(i) : std::next(i);
  for (size_t i = 0; i < g_matches.size();) {
    Match& m = *g_matches[i];
    if (now - m.used < kMatchIdle) { ++i; continue; }
    if (m.passed) log("a match is over: %llu KB went through here", (unsigned long long)(m.passed / 1024));
    for (auto p = g_places.begin(); p != g_places.end();) p = p->second.first == &m ? g_places.erase(p) : std::next(p);
    g_matches.erase(g_matches.begin() + i);
  }
  for (auto i = g_callers.begin(); i != g_callers.end();) i = now - i->second.at > (i->second.names.have < 0 && i->second.links.have < 0 ? 60000u : 3600000u) ? g_callers.erase(i) : std::next(i);
  if (const auto changed = load_news(); !changed.empty())
    for (auto& [id, c] : g_clients) if (changed.count(c->game)) c->paper = true;
  for (auto i = g_rated.begin(); i != g_rated.end();) i = now - i->second.at > 12 * 3600000u ? g_rated.erase(i) : std::next(i);
  if (load_banned()) {
    sort_again();
    for (auto& [id, c] : g_clients)
      if (!c->gone && g_banned.count(lower(c->a->name))) {
        const u8 why = LV_BANNED;
        say(*c, LV_KICK, &why, 1);
        lv_pipe_run(&c->pipe, now, 0, out, c.get());
        drop(*c, "is banned");
      }
  }
  if (g_dirty && now - g_saved > 5000) { g_saved = now; save(); }
}

// ---- Start ---------------------------------------------------------------------------------------------------

void usage() {
  std::printf(
      "fourthdown-server: the meeting point for online matches of the PC ports of Xbox games\n\n"
      "  --port <n>         UDP port (%d)\n"
      "  --port360 <n>      UDP port for games of the Xbox 360 (%d); 0 = none of them\n"
      "  --bind <address>   only this address of the PC (all)\n"
      "  --data <folder>    where the players' names, friends and records are kept (server_data)\n"
      "  --name <text>      what the server calls itself\n"
      "  --players <n>      at most so many at once (200)\n"
      "  --address <name>   the address players enter, such as play.example.com; several with commas between.\n"
      "                     With Discord, nobody can link an account through another address then\n"
      "  --closed           no new names: only players who were here before\n"
      "  --verbose          players' addresses in the log\n",
      LV_PORT, LV_PORT_360);
  std::printf("\nlatestnews.txt in the data folder is shown to the players when they sign in;\none in games/<game> there is for that game only.");
  std::printf("\nThe Discord sign-in is on when there is a discord.txt in the data folder (README.md).\n");
}

bool options(int argc, char** argv) {
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    const char* v = i + 1 < argc ? argv[i + 1] : nullptr;
    if (a == "--closed") { g_opt.closed = true; continue; }
    if (a == "--verbose") { g_opt.verbose = true; continue; }
    if (!v || (a != "--port" && a != "--port360" && a != "--bind" && a != "--data" && a != "--name" && a != "--players" && a != "--address")) return false;
    ++i;
    if (a == "--port") g_opt.port = std::atoi(v);
    else if (a == "--port360") g_opt.port360 = std::atoi(v);
    else if (a == "--bind") g_opt.bind = v;
    else if (a == "--data") g_opt.data = v;
    else if (a == "--address") {
      std::istringstream all(lower(v));
      for (std::string one; std::getline(all, one, ',');) if (!one.empty()) g_opt.address.push_back(one);
    }
    else if (a == "--name") g_opt.name = std::string(v).substr(0, 23);
    else g_opt.players = size_t(std::max(2, std::atoi(v)));
  }
  return g_opt.port > 0 && g_opt.port < 65536 && g_opt.port360 >= 0 && g_opt.port360 < 65536 && g_opt.port != g_opt.port360;
}

// 1: open; 0: another program has it; -1: --bind is no address.
int open_door(Door& d, int port) {
  d.s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  sockaddr_in at{};
  at.sin_family = AF_INET;
  at.sin_port = htons(uint16_t(port));
  if (!g_opt.bind.empty() && inet_pton(AF_INET, g_opt.bind.c_str(), &at.sin_addr) != 1) return -1;
  if (bind(d.s, reinterpret_cast<sockaddr*>(&at), sizeof at)) return 0;
  int room = 1 << 20;
  setsockopt(d.s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&room), sizeof room);
#ifdef _WIN32
  u_long on = 1;
  DWORD off = 0, ret;
  ioctlsocket(d.s, FIONBIO, &on);
  WSAIoctl(d.s, _WSAIOW(IOC_VENDOR, 12), &off, sizeof off, nullptr, 0, &ret, nullptr, nullptr);   // SIO_UDP_CONNRESET
#else
  fcntl(d.s, F_SETFL, fcntl(d.s, F_GETFL) | O_NONBLOCK);
#endif
  d.open = true;
  return 1;
}

void own_addresses() {
#ifdef _WIN32
  ULONG bytes = 32768;
  std::vector<u8> room(bytes);
  auto* all = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(room.data());
  if (GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr, all, &bytes)) return;
  for (auto* a = all; a; a = a->Next)
    if (a->OperStatus == IfOperStatusUp && a->FirstGatewayAddress)
      for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
        char t[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr)->sin_addr, t, sizeof t);
        std::printf("  in this network players enter  %s%s\n", t, g_opt.port == LV_PORT ? "" : (":" + std::to_string(g_opt.port)).c_str());
      }
#else
  ifaddrs* all;
  if (getifaddrs(&all)) return;
  for (ifaddrs* a = all; a; a = a->ifa_next)
    if (a->ifa_addr && a->ifa_addr->sa_family == AF_INET) {
      char t[INET_ADDRSTRLEN];
      inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in*>(a->ifa_addr)->sin_addr, t, sizeof t);
      if (std::strncmp(t, "127.", 4)) std::printf("  this PC's address: %s%s\n", t, g_opt.port == LV_PORT ? "" : (":" + std::to_string(g_opt.port)).c_str());
    }
  freeifaddrs(all);
#endif
}

#ifdef _WIN32
volatile LONG g_done = 0;
BOOL WINAPI on_console(DWORD) {            // Ctrl+C, or the window is closed: a moment to save
  g_stop = 1;
  for (int i = 0; i < 40 && !g_done; ++i) Sleep(100);
  return TRUE;
}
#endif

}  // namespace

int main(int argc, char** argv) {
  if (!options(argc, argv)) { usage(); return 2; }
#ifdef _WIN32
  WSADATA w;
  if (WSAStartup(MAKEWORD(2, 2), &w)) return 1;
  SetConsoleTitleA("FOURTHDOWN server");
#endif
  random_bytes(g_cookie_secret, sizeof g_cookie_secret);
  if (!load()) {
    std::printf("%s cannot be read or written. It is left as it is; move it away to start with an empty one.\n", file("accounts.txt").string().c_str());
    return 1;
  }
  if (!load_games()) return 1;
  load_banned();
  load_news();
  std::string secret;
  if (!load_discord(secret)) {
    std::printf("%s needs two lines: id <the application's number> and secret <its client secret>. Without the file the server works without Discord.\n", file("discord.txt").string().c_str());
    return 1;
  }
  if (g_opt.discord && !discord_built()) { std::printf("This program was built without libcurl, so it cannot ask Discord.\n"); return 1; }
  if (const int is = open_door(g_doors[0], g_opt.port); is < 1) {
    if (is) std::printf("--bind: %s is no address\n", g_opt.bind.c_str());
    else std::printf("UDP port %d cannot be used: another program, or another copy of this one, has it.\n", g_opt.port);
    return is ? 2 : 1;
  }
  const bool can360 = g_opt.port360 && open_door(g_doors[1], g_opt.port360) == 1;
#ifdef _WIN32
  SetConsoleCtrlHandler(on_console, TRUE);
#else
  std::signal(SIGINT, [](int) { g_stop = 1; });
  std::signal(SIGTERM, [](int) { g_stop = 1; });
#endif
  log("%s: UDP port %d, %zu known player%s%s", g_opt.name.c_str(), g_opt.port, g_accounts.size(), g_accounts.size() == 1 ? "" : "s", g_opt.closed ? ", no new ones" : "");
  if (can360) log("games of the Xbox 360: UDP port %d", g_opt.port360);
  else if (g_opt.port360) log("NO XBOX 360 GAMES: UDP port %d cannot be used, another program has it (--port360 for another one)", g_opt.port360);
  for (const auto& [t, g] : g_games) log("for %s (%s, games/%s)%s", g.name.c_str(), hex32(t).c_str(), g.folder.c_str(), g.x360 ? ", Xbox 360" : "");
  if (!g_opt.discord) {
    std::error_code e;
    log("NO DISCORD SIGN-IN: there is no discord.txt in %s", std::filesystem::absolute(g_opt.data, e).string().c_str());
    if (std::filesystem::exists(file("discord.txt.txt"), e)) log("(there is a discord.txt.txt: take the second .txt off its name)");
  }
  if (g_opt.discord) {
    discord_start(g_opt.discord, secret);
    log("players sign in with Discord (app %llu)", (unsigned long long)g_opt.discord);
    if (g_opt.address.empty()) log("no --address given: say what players enter, and nobody can sign in here through a false server");
  }
  if (g_opt.bind.empty()) own_addresses();
  std::fflush(stdout);

  u64 last = 0;
  while (!g_stop) {
#ifdef _WIN32
    WSAPOLLFD p[2];
    for (int i = 0; i < 2; ++i) p[i] = {g_doors[i].s, POLLRDNORM, 0};
    WSAPoll(p, can360 ? 2 : 1, 10);
#else
    pollfd p[2];
    for (int i = 0; i < 2; ++i) p[i] = {g_doors[i].s, POLLIN, 0};
    poll(p, can360 ? 2 : 1, 10);
#endif
    for (u8 door = 0; door < (can360 ? 2 : 1); ++door)
      for (int k = 0; k < 2000; ++k) {
        u8 b[2048];
        Peer from{};
        from.door = door;
        socklen_t size = sizeof(sockaddr_in);
        const int n = int(recvfrom(g_doors[door].s, reinterpret_cast<char*>(b), sizeof b, 0, reinterpret_cast<sockaddr*>(static_cast<sockaddr_in*>(&from)), &size));
        if (n < 0) {
#ifdef _WIN32
          if (WSAGetLastError() == WSAEMSGSIZE) continue;
#endif
          break;
        }
        packet(from, b, n);
      }
    if (const u64 t = now_ms(); t - last >= 10) { last = t; tick(); }
  }
  for (auto& [id, c] : g_clients) if (!c->gone) lv_pipe_bye(&c->pipe, out, c.get());
  const bool saved = !g_dirty || save();
  discord_stop();
  log("stopped%s", saved ? "" : "; the last changes are lost");
#ifdef _WIN32
  g_done = 1;
#endif
  return saved ? 0 : 1;
}
