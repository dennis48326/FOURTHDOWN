// The part of blaze.hpp that is about other players: matches and those who look for one, and rooms to meet in.
// EA's server ran a program for each match that passed its packets on. Here the players' own games are the match (a mesh; the first
// one is the host), and their packets go through this server (LV_PEER in live_proto.h).
#include "blaze.hpp"

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <sstream>

namespace {
enum { kGames = 4, kCensus = 10, kMessaging = 15, kRooms = 21, kUserSessions = 0x7802 };
constexpr int64_t kGameCounts = 0x21239231, kPlayerCounts = 0xF654DDCF;        // EA's numbers for these two structures
constexpr uint64_t kCountEvery = 5000, kTalkTime = 10000;                      // ms
constexpr int kTalkMost = 15;                                                  // messages in that time
enum { kPreGame = 130, kInGame = 131, kConnecting = 2, kConnected = 4 };              // of a match; of a player
enum { kLost = 1, kLeft = 6 };                                                        // why somebody is out
enum { kMesh = 130, kLanguage = 0x656E5553 };
enum { kOpenToList = 1, kOpenToSearch = 2, kRanked = 0x20 };                                          // a match's settings
enum { kNoGame = 1, kFull = 4, kNotIn = 5 };                                          // errors: the game shows the same box for all
constexpr size_t kGamesEach = 4, kRoomsEach = 4, kLists = 8, kAttrs = 100;
constexpr int kMostPlayers = 32;
constexpr char kExact[] = "OSDK_matchExact";

using Texts = std::map<std::string, std::string>;
void take(Texts& to, const Field& f) {
  for (const auto& [k, v] : f.in) if (k.size() < 100 && v.s.size() < 1000 && (to.count(k) || to.size() < kAttrs)) to[k] = v.s;
}
Texts texts(const Field& f) { Texts t; take(t, f); return t; }
Field address(const Field& q) { return q["PNET"].kind == Field::Union ? q["PNET"] : q["HNET"].in.empty() ? Field{} : q["HNET"].in[0].second; }
std::string error_words(const char* what, int64_t id) { return std::string(what) + " " + std::to_string(id); }
}

BlazeGame::Player* BlazeGame::player(uint64_t xuid) {
  for (Player& p : players) if (p.xuid == xuid) return &p;
  return nullptr;
}
bool BlazeWorld::together(uint64_t a, uint64_t b) const {
  for (const auto& [id, g] : games) {
    int n = 0;
    for (const auto& p : g.players) n += p.xuid == a || p.xuid == b;
    if (n == 2) return true;
  }
  return false;
}

// ---- What a match is, in the game's words ------------------------------------------------------------------------

namespace {
Tdf about_player(const BlazeGame& g, const BlazeGame::Player& p) {
  const int64_t x = int64_t(p.xuid);
  Tdf t;
  if (!p.own.empty()) t.data("BLOB", p.own);
  t.num("EXID", x).num("GID", g.id).num("LOC", kLanguage).str("NAME", p.name).field("PATT", p.attrs).num("PID", x);
  t.field("PNET", p.address).num("SID", p.place).num("SLOT", p.kind).num("STAT", p.state).num("TIDX", 0);
  return t.num("UID", x);
}
}
Tdf Blaze::about(const BlazeGame& g) const {
  const int64_t host = int64_t(g.players[0].xuid);
  const Field& q = g.ask;
  const auto who = [&](Tdf& t, const char* tag) { t.open(tag).num("HPID", host).num("HSLT", g.players[0].place).close(); };
  Field where;
  where.kind = Field::List;
  where.n = Field::Struct;
  if (g.players[0].address.kind == Field::Union) where.in.emplace_back("", g.players[0].address);
  Tdf t;
  t.numbers("ADMN", {host}).texts("ATTR", g.attrs).numbers("CAP", g.room).field("CRIT", q["CRIT"].kind == Field::Map ? q["CRIT"] : Field{});
  t.num("GID", g.id).str("GNAM", q["GNAM"].s.empty() ? g.players[0].name : q["GNAM"].s).num("GPVH", 1).num("GSET", g.settings).num("GSID", g.report);
  std::string type = q["GTYP"].s;
  if (const auto mode = g.attrs.find("OSDK_gameMode"); type.empty() && mode != g.attrs.end()) type = "gameType" + mode->second;    // (as a game that opens one says it)
  t.num("GSTA", g.state).str("GTYP", type).str("GURL", "").field("HNET", where).num("HSES", host).num("IGNO", 0);
  t.num("MCAP", g.room[0] + g.room[1]).open("NQOS").num("DBPS", 0).num("NATT", 0).num("UBPS", 0).close();
  t.num("NRES", q["NRES"].n).num("NTOP", kMesh).str("PGID", q["PGID"].s).data("PGSR", q["PGSC"].s);
  who(t, "PHST");
  t.num("PRES", g.presence).str("PSAS", "").num("QCAP", 0).num("SEED", g.seed);
  // How many players a team has: a number for the later games, a list of them, one for each team, for those of 2010.
  const auto rules = host_.config().find("matches");
  if (rules != host_.config().end() && rules->second.count("teams")) t.numbers("TCAP", {});
  else t.num("TCAP", 0);
  who(t, "THST");
  t.str("UUID", g.uuid).num("VOIP", g.voice).str("VSTR", q["VSTR"].s.empty() ? q["GVER"].s : q["VSTR"].s);
  return t.data("XNNC", g.nonce).data("XSES", g.session);
}
void Blaze::to_all(const BlazeGame& g, uint16_t command, const Tdf& t) {
  for (const auto& p : g.players) if (const auto i = host_.world().here.find(p.xuid); i != host_.world().here.end()) i->second->tell(kGames, command, t);
}

// Two games that are to know each other: each is told who the other player is.
void Blaze::meet(uint64_t other) {
  const auto i = host_.world().here.find(other);
  if (i == host_.world().here.end() || other == xuid_) return;
  const auto tell_of = [](Blaze& to, const Blaze& of) {
    const int64_t x = int64_t(of.xuid_);
    Tdf t;
    t.open("DATA");
    t.b += of.extended().b;
    t.close().open("USER").num("AID", x).num("ALOC", kLanguage).num("EXID", x).num("ID", x).str("NAME", of.name_).num("ORIG", 0).close();
    to.tell(kUserSessions, 2, t);
  };
  tell_of(*this, *i->second);
  tell_of(*i->second, *this);
}

// ---- Matches -------------------------------------------------------------------------------------------------

namespace {
// What a search's rule asks for; none: anything.
std::vector<std::string> wanted(const Field& rule) {
  std::vector<std::string> v;
  for (const auto& [none, x] : rule["VALU"].in) {
    if (x.s == "abstain") return {};
    v.push_back(x.s);
  }
  return v;
}
bool allows(const Field& criteria, const std::string& name, const std::string& value) {
  for (const auto& [none, rule] : criteria["RLST"].in)
    if (rule["NAME"].s == name && rule["THLD"].s == kExact)
      if (const auto want = wanted(rule); !want.empty() && std::find(want.begin(), want.end(), value) == want.end()) return false;
  return true;
}
// Can both have what they look for in one match?
bool agree(const Field& a, const Field& b) {
  for (const auto& [none, rule] : a["RLST"].in)
    if (const auto want = wanted(rule); rule["THLD"].s == kExact && !want.empty() &&
        std::none_of(want.begin(), want.end(), [&](const auto& v) { return allows(b, rule["NAME"].s, v); })) return false;
  return true;
}
}
BlazeGame& Blaze::new_game(const Field& q, const Field* with) {
  BlazeWorld& w = host_.world();
  const int64_t id = ++w.last;
  BlazeGame& g = w.games[id];
  g.id = g.report = id;
  g.ask = q;
  g.seed = int64_t(std::rand());
  take(g.attrs, q["ATTR"]);
  g.settings = q["GSET"].n;
  g.presence = q["PRES"].n;
  g.voice = q["VOIP"].n;
  for (int i = 0; i < 2; ++i) g.room.push_back(i < int(q["PCAP"].in.size()) ? std::clamp<int64_t>(q["PCAP"].in[i].second.n, 0, kMostPlayers) : 0);
  const int64_t most = q["PMAX"].n ? q["PMAX"].n : q["CRIT.SIZE.PCAP"].n;               // (the second: of one who looks for a match)
  if (!g.room[0] && !g.room[1]) g.room[0] = std::clamp<int64_t>(most, 2, kMostPlayers);
  // For one who looks, what he and the other want; for the rest anything does, but the game needs to be told what it is.
  for (const Field* one : {&q, with})
    if (one)
      for (const auto& [none, rule] : (*one)["CRIT.RLST"].in)
        if (const auto want = wanted(rule); !want.empty())
          for (const auto& v : want)
            if (!with || allows((*with)["CRIT"], rule["NAME"].s, v)) { g.attrs.emplace(rule["NAME"].s, v); break; }
  const auto& all = host_.config();
  if (const auto any = all.find("any"); any != all.end())
    for (const auto& [none, rule] : q["CRIT.RLST"].in)
      if (const auto v = any->second.find(rule["NAME"].s); v != any->second.end()) g.attrs.emplace(v->first, v->second);
  g.uuid = "00000000-0000-4000-8000-" + std::string(12 - std::min<size_t>(12, std::to_string(id).size()), '0') + std::to_string(id);
  return g;
}
// He is in: his game is told what there is, the others' games that he comes.
bool Blaze::enter(BlazeGame& g, const Field& q, const std::function<void(Tdf&)>& why) {
  BlazeGame::Player p;
  const auto filled = [&](int64_t kind) { return std::count_if(g.players.begin(), g.players.end(), [&](const auto& x) { return x.kind == kind; }); };
  p.kind = q["SLOT"].n ? 1 : 0;
  if (filled(p.kind) >= g.room[p.kind]) p.kind = !p.kind;
  if (filled(p.kind) >= g.room[p.kind]) return false;
  p.xuid = xuid_;
  p.name = name_;
  p.address = address(q);
  if (q["PATT"].kind == Field::Map) p.attrs = q["PATT"];
  else if (!g.players.empty() && q["ATTR"].kind == Field::Map) p.attrs = q["ATTR"];
  while (std::any_of(g.players.begin(), g.players.end(), [&](const auto& x) { return x.place == p.place; })) ++p.place;
  p.state = g.players.empty() ? kConnected : kConnecting;
  for (const auto& x : g.players) meet(x.xuid);
  Tdf news;
  news.num("GID", g.id).open("PDAT");
  news.b += about_player(g, p).b;
  to_all(g, 21, news.close());
  g.players.push_back(p);
  if (g.state == kInGame) played(g);
  Tdf t;
  std::vector<Tdf> all;
  for (const auto& x : g.players) all.push_back(about_player(g, x));
  t.open("GAME");
  t.b += about(g).b;
  t.close().list("PROS", all);
  why(t);
  tell(kGames, 20, t);
  changed(g);
  return true;
}
void Blaze::open_game(const Ask& a) {
  BlazeWorld& w = host_.world();
  size_t mine = 0;
  for (const auto& [id, g] : w.games) mine += g.players[0].xuid == xuid_;
  if (!in_ || mine >= kGamesEach) return answer(a, {}, kFull);
  BlazeGame& g = new_game(a.q);
  answer(a, Tdf().num("GID", g.id).num("JGS", 0));
  enter(g, a.q, [&](Tdf& t) {
    if (a.command == 25) t.one_of("REAS", 1, "VALU").num("ERR", 0).close();
    else t.one_of("REAS", 0, "VALU").num("DCTX", 0).close();
  });
  host_.tell(error_words("opens match", g.id));
}
void Blaze::join(const Ask& a) {
  BlazeWorld& w = host_.world();
  auto i = w.games.find(a.q["GID"].n);
  // To somebody, wherever he is: after an invitation with only the XUID. The first is the match itself, a later one may be for talking.
  if (const uint64_t who = uint64_t(a.q["USER.ID"].n ? a.q["USER.ID"].n : a.q["USER.EXID"].n); i == w.games.end() && who)
    i = std::find_if(w.games.begin(), w.games.end(), [&](auto& x) { return x.second.player(who); });
  if (!in_ || i == w.games.end()) return answer(a, {}, kNoGame);
  BlazeGame& g = i->second;
  if (g.player(xuid_) || host_.strangers(g.players[0].xuid)) return answer(a, {}, kNoGame);
  if (int64_t(g.players.size()) >= g.room[0] + g.room[1]) return answer(a, {}, kFull);
  answer(a, Tdf().num("GID", g.id).num("JGS", 0));
  if (enter(g, a.q, [](Tdf& t) { t.one_of("REAS", 0, "VALU").num("DCTX", 1).close(); })) host_.tell(error_words("joins match", g.id));
}
// (g may be gone afterwards)
void Blaze::drop_out(BlazeGame& g, uint64_t xuid, int64_t why, int64_t more) {
  const auto i = std::find_if(g.players.begin(), g.players.end(), [&](const auto& p) { return p.xuid == xuid; });
  if (i == g.players.end()) return;
  const bool host = i == g.players.begin();
  const bool lost = g.state == kInGame && g.players.size() > 1 && left_match(g.report, xuid);
  to_all(g, 40, Tdf().num("CNTX", more).num("GID", g.id).num("PID", int64_t(xuid)).num("REAS", why));
  g.players.erase(i);
  if (lost && g.players.size() == 1) won_match(g.report, g.players[0].xuid);        // all the others have left
  for (auto r = g.reach.begin(); r != g.reach.end();) r = r->first == xuid || r->second == xuid ? g.reach.erase(r) : std::next(r);
  if (host || g.players.empty()) return end_game(g.id, 0);                            // (nobody else has Xbox Live's session)
  changed(g);
}
enum { kGameGone = 5 };                                                              // why somebody is out: there is no match any more
void Blaze::end_game(int64_t id, int64_t why) {
  BlazeWorld& w = host_.world();
  const auto i = w.games.find(id);
  if (i == w.games.end()) return;
  // First to each that he is out of it, as if he had left: only then does NHL 11 close its Xbox Live sessions, and without that its next match fails.
  // ("[matches] removed = each" in ea.txt.)
  const auto rules = host_.config().find("matches");
  if (rules != host_.config().end() && rules->second.count("removed")) for (const auto& p : i->second.players)
    if (const auto at = w.here.find(p.xuid); at != w.here.end())
      at->second->tell(kGames, 40, Tdf().num("CNTX", 0).num("GID", id).num("PID", int64_t(p.xuid)).num("REAS", kGameGone));
  to_all(i->second, 16, Tdf().num("GID", id).num("REAS", why));
  const BlazeGame g = std::move(i->second);
  w.games.erase(i);
  changed(g, true);
  if (g.players.empty() || g.settings & kOpenToList) host_.tell(error_words("ends match", id));
}

// Whose results of it are to be counted (blaze_stats.cpp).
void Blaze::played(const BlazeGame& g) {
  auto& all = host_.world().results;
  while (all.size() > 500) all.erase(all.begin());
  all[g.report].ranked = (g.settings & kRanked) != 0;
  if (const auto m = g.attrs.find("OSDK_gameMode"); m != g.attrs.end()) all[g.report].mode = std::strtoll(m->second.c_str(), nullptr, 10);
  for (const auto& p : g.players) all[g.report].were.insert(p.xuid);
}

void Blaze::games(const Ask& a) {
  BlazeWorld& w = host_.world();
  const Field& q = a.q;
  const int64_t id = q["GID"].n;
  switch (a.command) {
    case 1: case 25: return open_game(a);
    case 9: return join(a);
    case 13: return look_for(a);
    case 14: {                                                   // He gives up looking: the game waits to hear that it is over.
      const int64_t id = search_.id;
      search_ = {};
      answer(a, {});
      if (id) tell(kGames, 10, Tdf().num("MAXF", 100).num("MSID", id).num("RSLT", 4).num("USID", int64_t(xuid_)));
      return;
    }
    case 100: case 101: return list_games(a);
    case 102: lists_.erase(q["GLID"].n); return answer(a, {});
  }
  const auto i = w.games.find(id);
  BlazeGame::Player* me = i == w.games.end() ? nullptr : i->second.player(xuid_);
  if (!me) return a.command >= 1 && a.command <= 29 ? answer(a, {}, kNoGame) : unknown(a);
  BlazeGame& g = i->second;
  const bool host = me == &g.players[0];
  const auto only_host = [&](const std::function<void()>& what) {
    if (!host) return answer(a, {}, kNotIn);
    answer(a, {});
    what();
    if (w.games.count(id)) changed(g);
  };
  switch (a.command) {
    case 2:
      if (!host) return answer(a, {}, kNotIn);
      answer(a, Tdf().num("GID", id));
      return end_game(id, q["REAS"].n);
    case 3: return only_host([&] { g.state = q["GSTA"].n; if (g.state == kInGame) played(g); to_all(g, 100, Tdf().num("GID", id).num("GSTA", g.state)); });
    case 4: return only_host([&] { g.settings = q["GSET"].n; to_all(g, 110, Tdf().num("ATTR", g.settings).num("GID", id)); });
    case 5: return only_host([&] {
      for (size_t k = 0; k < 2 && k < q["PCAP"].in.size(); ++k) g.room[k] = std::clamp<int64_t>(q["PCAP"].in[k].second.n, 0, kMostPlayers);
      to_all(g, 111, Tdf().numbers("CAP", g.room).num("GID", id).num("TCAP", 0));
    });
    case 6: return only_host([&] { g.presence = q["PRES"].n; to_all(g, 120, Tdf().num("GID", id).num("PRES", g.presence)); });
    case 7: return only_host([&] { take(g.attrs, q["ATTR"]); to_all(g, 80, Tdf().texts("ATTR", texts(q["ATTR"])).num("GID", id)); });
    case 8: {
      BlazeGame::Player* p = g.player(uint64_t(q["PID"].n));
      if (!p || (p != me && !host)) return answer(a, {}, kNotIn);
      Texts all = texts(p->attrs);
      take(all, q["ATTR"]);
      p->attrs = {};
      p->attrs.kind = Field::Map;
      p->attrs.more[0] = p->attrs.n = Field::Text;
      for (const auto& [k, v] : all) { Field f; f.kind = Field::Text; f.s = v; p->attrs.in.emplace_back(k, f); }
      std::sort(p->attrs.in.begin(), p->attrs.in.end(), [](const auto& x, const auto& y) { return name_before(x.first, y.first); });
      answer(a, {});
      return to_all(g, 90, Tdf().texts("ATTR", texts(q["ATTR"])).num("GID", id).num("PID", q["PID"].n));
    }
    case 11: {
      const uint64_t who = uint64_t(q["PID"].n);
      if (who != xuid_ && !host) return answer(a, {}, kNotIn);
      answer(a, {});
      return drop_out(g, who, q["REAS"].n, q["CNTX"].n);
    }
    case 15: case 26: return only_host([&] {                                          // Xbox Live's session is there: now others can come
      g.nonce = q["XNNC"].s.substr(0, 64);
      g.session = q["XSES"].s.substr(0, 256);
      if (a.command == 26) to_all(g, 115, Tdf().num("GID", id).data("XNNC", g.nonce).data("XSES", g.session));
    });
    case 18: {
      if (uint64_t(q["PID"].n) != xuid_) return answer(a, {}, kNotIn);
      me->own = q["CDAT"].s.substr(0, 1000);
      answer(a, {});
      return to_all(g, 95, Tdf().data("CDAT", me->own).num("GID", id).num("PID", int64_t(xuid_)));
    }
    case 19: return only_host([&] {                                                   // once more
      g.state = kPreGame;
      g.report = ++w.last;
      to_all(g, 100, Tdf().num("GID", id).num("GSTA", g.state));
      to_all(g, 113, Tdf().num("GID", id).num("GRID", g.report));
    });
    case 29: {                                                                        // whom his game can reach, or no more
      answer(a, {});
      std::vector<uint64_t> out;
      for (const auto& [none, one] : q["TARG"].in) {
        const uint64_t other = uint64_t(one["PID"].n);
        if (other == xuid_ || !g.player(other)) continue;
        if (one["STAT"].n == 2) { g.reach.insert({xuid_, other}); continue; }
        if (one["STAT"].n) continue;
        const uint64_t first = g.players[0].xuid;
        if (xuid_ == first || other == first) out.push_back(xuid_ == first ? other : xuid_);
        else if (!g.reach.count({xuid_, other})) out.push_back(g.player(xuid_) > g.player(other) ? xuid_ : other);     // two guests: the later one cannot come
      }
      const uint64_t first = g.players[0].xuid;
      for (uint64_t who : out)
        if (w.games.count(id)) {
          if (who == xuid_ && g.state == kInGame) {                             // his host is gone: not his fault
            BlazeResult& r = w.results[g.report];
            if (g.players.size() == 2) r.missed = who, r.missing = first;
            r.left.insert(who), r.counted.insert(who);
          }
          drop_out(g, who, kLost, 0);
        }
      if (!w.games.count(id)) return;
      // Somebody is in when he and each of those before him have a connection, and both of their games say so. (With only one
      // of them, the other game would start without it.)
      for (size_t k = 1; k < g.players.size(); ++k) {
        auto& p = g.players[k];
        if (p.state == kConnected) continue;
        if (!std::all_of(g.players.begin(), g.players.begin() + k, [&](const auto& x) { return g.reach.count({x.xuid, p.xuid}) && g.reach.count({p.xuid, x.xuid}); })) continue;
        p.state = kConnected;
        to_all(g, 116, Tdf().num("GID", id).num("PID", int64_t(p.xuid)).num("STAT", kConnected));
        to_all(g, 30, Tdf().num("GID", id).num("PID", int64_t(p.xuid)));
        changed(g);
      }
      return;
    }
    default: return unknown(a);
  }
}

// ---- Finding one ---------------------------------------------------------------------------------------------

namespace {
// What he wants to be the same: rules that say OSDK_matchExact, by the name of the match's attribute.
bool agrees(const Field& criteria, const Texts& attrs) {
  for (const auto& [none, rule] : criteria["RLST"].in) {
    if (rule["THLD"].s != kExact || rule["VALU"].in.empty()) continue;
    const auto i = attrs.find(rule["NAME"].s);
    if (i == attrs.end()) continue;
    if (std::none_of(rule["VALU"].in.begin(), rule["VALU"].in.end(), [&](const auto& v) { return v.second.s == i->second || v.second.s == "abstain"; })) return false;
  }
  return true;
}
const std::string& version(const Field& q) { return q["GVER"].s.empty() ? q["VSTR"].s : q["GVER"].s; }
}
bool Blaze::fits(const BlazeGame& g) const {
  return !g.session.empty() && g.state == kPreGame && !g.players.empty() && !host_.strangers(g.players[0].xuid)
      && std::none_of(g.players.begin(), g.players.end(), [&](const auto& p) { return p.xuid == xuid_; })
      && std::count_if(g.players.begin(), g.players.end(), [](const auto& p) { return p.kind == 0; }) < g.room[0];   // (NHL 11: who made a session public sits in a private place)
}
void Blaze::look_for(const Ask& a) {
  if (!in_) return answer(a, {}, kNoGame);
  search_.id = ++host_.world().last;
  search_.q = a.q;
  search_.until = now_ + uint64_t(std::clamp<int64_t>(a.q["DUR"].n, 5000, 120000));
  answer(a, Tdf().num("MSID", search_.id));
}
// Every moment while he looks: a match that is open, or somebody else who looks. Then his game opens one, and the other
// comes in as soon as it can be joined.
// ---- What they say to each other -----------------------------------------------------------------------------

// A message goes to a room, a match or a player: whoever is there gets it. Nothing is kept for later.
void Blaze::letters(const Ask& a) {
  if (a.command == 2) return answer(a, Tdf().num("MCNT", 0));                  // his letters: none
  if (a.command != 1 || !in_) return unknown(a);
  BlazeWorld& w = host_.world();
  if (now_ - talked_ > kTalkTime) talked_ = now_, said_ = 0;
  if (++said_ > kTalkMost) return answer(a, {}, kNotIn);
  const Field& kind = a.q["TTYP"];
  std::set<uint64_t> to;
  for (const auto& [none, id] : a.q["TIDS"].in) {
    if (kind.more[0] == kRooms) {
      if (const auto r = w.rooms.find(id.n); r != w.rooms.end() && r->second.members.count(xuid_)) for (const auto& [who, its] : r->second.members) to.insert(who);
    } else if (kind.more[0] == kGames) {
      if (const auto g = w.games.find(id.n); g != w.games.end() && g->second.player(xuid_)) for (const auto& p : g->second.players) to.insert(p.xuid);
    } else if (kind.more[0] == kUserSessions) {
      to.insert(uint64_t(id.n));
    }
    if (to.size() > 100) break;
  }
  to.erase(xuid_);
  const int64_t number = ++w.last;
  Tdf t;
  t.num("FLAG", a.q["FLAG"].n).num("MGID", number).str("NAME", name_).open("PYLD").field("ATTR", a.q["ATTR"]).num("FLAG", a.q["FLAG"].n)
      .num("STAT", a.q["STAT"].n).num("TAG", a.q["TAG"].n).field("TIDS", a.q["TIDS"]).field("TTYP", kind).num("TYPE", a.q["TYPE"].n).close();
  t.id("SRCE", kUserSessions, 1, int64_t(xuid_)).num("TIME", int64_t(std::time(nullptr)));
  answer(a, Tdf().num("MGID", number).numbers("MIDS", {number}));
  for (uint64_t who : to) if (const auto i = w.here.find(who); i != w.here.end() && !host_.strangers(who)) {
    i->second->meet(xuid_);
    i->second->tell(kMessaging, 1, t);
  }
}

// How many there are, for the menus: again when it has changed, but not all the time.
void Blaze::counts(uint64_t now) {
  if (!counts_ || (counted_ && now - counted_ < kCountEvery)) return;
  counted_ = now;
  BlazeWorld& w = host_.world();
  int64_t games = 0, playing = 0, looking = 0;
  for (const auto& [id, g] : w.games) {
    if (g.talk || (g.players.size() < 2 && g.session.empty())) continue;
    ++games;                                          // (also one that waits for players; those in it do not play yet)
    if (g.state == kInGame) playing += int64_t(g.players.size());
  }
  for (const auto& [xuid, b] : w.here) looking += b->search_.id != 0;
  const auto structure = [](int64_t kind, const Tdf& fields) {
    Tdf t;
    t.generic("TDF", kind).b += fields.b;
    return t.close().close();
  };
  Field here, n;
  n.n = int64_t(w.here.size());
  n.kind = Field::Number;
  here.kind = Field::Map;
  here.more[0] = here.n = Field::Number;
  here.in.emplace_back("0", n);
  const Tdf t = Tdf().list("TDFL", {structure(kGameCounts, Tdf().num("AGN", games).num("JPN", playing).num("LSN", int64_t(w.here.size())).num("MMSN", looking)),
                                    structure(kPlayerCounts, Tdf().field("CPCM", here))});
  if (t.b == count_) return;
  count_ = t.b;
  tell(kCensus, 1, t);
}

void Blaze::run(uint64_t now) {
  now_ = now;
  counts(now);
  if (!search_.id) return;
  BlazeWorld& w = host_.world();
  const Search s = search_;
  const auto found = [&](int result) {
    return [&s, this, result](Tdf& t) {
      t.one_of("REAS", 3, "VALU").num("FIT", 100).num("MAXF", 100).num("MSID", s.id).num("RSLT", result).num("USID", int64_t(xuid_)).close();
    };
  };
  // Some are the game's voice chat next to a match. Its players would have two connections to each other then, which the game cannot
  // tell apart (EA's server was the other end of both). So everybody gets one of his own.
  const auto& all = host_.config();
  if (const auto rules = all.find("matches"); rules != all.end())
    if (const auto alone = rules->second.find("alone"); alone != rules->second.end() && alone->second == version(s.q)) {
      search_ = {};
      BlazeGame& g = new_game(s.q);
      g.talk = true;
      enter(g, s.q, found(0));
      return;
    }
  for (auto& [id, g] : w.games)
    if (g.settings & kOpenToSearch && fits(g) && version(g.ask) == version(s.q) && agrees(s.q["CRIT"], g.attrs)) {
      search_ = {};
      if (enter(g, s.q, found(2))) return host_.tell(error_words("finds match", id));
      search_ = s;
    }
  const auto opening = [&](const Blaze& b) { return std::any_of(w.games.begin(), w.games.end(), [&](const auto& x) { return x.second.players[0].xuid == b.xuid_; }); };
  for (auto& [xuid, b] : w.here) {
    if (b == this || !b->search_.id || opening(*this) || opening(*b) || host_.strangers(xuid) || version(b->search_.q) != version(s.q)) continue;
    if (!agree(s.q["CRIT"], b->search_.q["CRIT"])) continue;
    search_ = {};
    b->search_.until = std::max(b->search_.until, now + 20000);
    BlazeGame& g = new_game(s.q, &b->search_.q);
    enter(g, s.q, found(0));
    return host_.tell(error_words("opens match", g.id));
  }
  if (now < s.until) return;
  search_ = {};
  tell(kGames, 10, Tdf().num("MAXF", 100).num("MSID", s.id).num("RSLT", 3).num("USID", int64_t(xuid_)));
}

// ---- The list of matches ----

void Blaze::list_games(const Ask& a) {
  const int64_t id = ++host_.world().last;
  if (lists_.size() >= kLists) lists_.erase(lists_.begin());
  lists_[id] = a.q;
  std::vector<const BlazeGame*> open;
  for (const auto& [n, g] : host_.world().games) if (g.settings & kOpenToList && fits(g) && version(g.ask) == version(a.q) && agrees(a.q["GLID"], g.attrs)) open.push_back(&g);
  answer(a, Tdf().num("GLID", id).num("MAXF", 100).num("NGD", int64_t(open.size())));
  for (const BlazeGame* g : open) changed(*g);
  tell(kGames, 201, Tdf().num("DONE", 1).num("GLID", id));
  if (a.command == 100) lists_.erase(id);
}
void Blaze::changed(const BlazeGame& g, bool gone) {
  for (auto& [xuid, b] : host_.world().here)
    for (const auto& [id, q] : b->lists_) {
      Tdf t;
      t.num("DONE", 0).num("GLID", id);
      if (gone || !(g.settings & kOpenToList) || !b->fits(g)) { b->tell(kGames, 201, t.numbers("REMV", {g.id})); continue; }
      if (version(g.ask) != version(q) || !agrees(q["GLID"], g.attrs)) continue;
      const int64_t host = int64_t(g.players[0].xuid);
      std::vector<int64_t> filled(2);
      std::vector<Tdf> players;
      for (const auto& p : g.players) {
        ++filled[size_t(p.kind)];
        const int64_t x = int64_t(p.xuid);
        players.push_back(Tdf().num("EXID", x).num("LOC", kLanguage).str("NAME", p.name).field("PATT", p.attrs).num("PID", x).num("STAT", p.state).num("TIDX", 0));
      }
      Field where;
      where.kind = Field::List;
      where.n = Field::Struct;
      if (g.players[0].address.kind == Field::Union) where.in.emplace_back("", g.players[0].address);
      Tdf one;
      one.num("FIT", 100).open("GAM").numbers("ADMN", {host}).texts("ATTR", g.attrs).numbers("CAP", g.room).num("GID", g.id);
      one.str("GNAM", g.ask["GNAM"].s.empty() ? g.players[0].name : g.ask["GNAM"].s).num("GSET", g.settings).num("GSTA", g.state).field("HNET", where);
      one.num("HOST", host).num("NTOP", kMesh).numbers("PCNT", filled).num("PRES", g.presence).str("PSAS", "").num("QCAP", 0).num("QCNT", 0);
      one.list("ROST", players).num("SID", g.report).num("TCAP", 0).num("VOIP", g.voice).str("VSTR", version(g.ask)).close();
      b->tell(kGames, 201, t.list("UPDT", {one}));
    }
}

// ---- Rooms ---------------------------------------------------------------------------------------------------
// ea.txt has them: "[rooms <view>]", then "<category> = <room>, <room> ...": they are always there. Others last as long as somebody is in them.

namespace {
enum { kView = 1 };
struct Shelf { std::string view; std::vector<std::pair<std::string, std::vector<std::string>>> categories; };
Shelf shelf(const std::map<std::string, Kept>& config) {
  Shelf s;
  for (const auto& [section, its] : config) {
    if (section.compare(0, 6, "rooms ")) continue;
    s.view = section.substr(6);
    for (const auto& [category, names] : its) {
      s.categories.emplace_back(category, std::vector<std::string>{});
      std::istringstream all(names);
      for (std::string one; std::getline(all, one, ',');)
        if (const size_t k = one.find_first_not_of(' '); k != std::string::npos) s.categories.back().second.push_back(one.substr(k));
    }
    break;
  }
  return s;
}
Tdf about_view(const Shelf& s) { return Tdf().str("DISP", s.view).num("MXRM", 0).str("NAME", s.view).num("USRM", 1).num("VWID", kView); }
Tdf about_category(const Shelf& s, int64_t id) {
  const std::string& name = s.categories[size_t(id - 1)].first;
  Tdf t;
  t.num("CAPA", 50).num("CTID", id).str("DESC", "").str("DISP", name).str("DISR", "").num("EMAX", 0).num("EPCT", 0).num("FLAG", 0).str("LOCL", "");
  return t.str("NAME", name).num("NEXP", 0).str("PASS", "").num("UCRT", 1).num("VWID", kView);
}
Tdf about_room(const BlazeRoom& r, const std::string& host) {
  Tdf t;
  t.num("AREM", r.lasting ? 0 : 1).texts("ATTR", r.attrs).num("CAP", r.most).str("CNAM", host).num("CRET", int64_t(r.host)).num("CRTM", r.made).num("CTID", r.category);
  t.num("ENUM", 0).str("HNAM", host).num("HOST", int64_t(r.host)).str("NAME", r.name).num("POPU", int64_t(r.members.size())).str("PSWD", r.password).str("PVAL", "");
  return t.num("RMID", r.id).num("UCRT", r.lasting ? 0 : 1);
}
Tdf about_member(const BlazeRoom& r, uint64_t who) { return Tdf().texts("ATTR", r.members.at(who)).num("BZID", int64_t(who)).num("RMID", r.id); }
Tdf head_count(const BlazeRoom& r) {
  Field all, n;
  n.kind = Field::Number;
  n.n = int64_t(r.members.size());
  all.kind = Field::Map;
  all.more[0] = all.n = Field::Number;
  all.in.emplace_back(std::to_string(r.id), n);
  return Tdf().field("POPM", all);
}
}
void Blaze::to_room(const BlazeRoom& r, uint16_t command, const Tdf& t) {
  for (const auto& [who, its] : r.members) if (const auto i = host_.world().here.find(who); i != host_.world().here.end()) i->second->tell(kRooms, command, t);
}
void Blaze::rooms_open() {
  BlazeWorld& w = host_.world();
  if (w.set_up) return;
  w.set_up = true;
  const Shelf s = shelf(host_.config());
  for (size_t c = 0; c < s.categories.size(); ++c)
    for (const std::string& name : s.categories[c].second) {
      BlazeRoom r;
      r.id = ++w.last;
      r.category = int64_t(c + 1);
      r.most = 50;
      r.made = int64_t(std::time(nullptr));
      r.lasting = true;
      r.name = name;
      w.rooms[r.id] = r;
    }
}
void Blaze::leave_room(int64_t id) {
  BlazeWorld& w = host_.world();
  const auto i = w.rooms.find(id);
  if (i == w.rooms.end() || !i->second.members.count(xuid_)) return;
  BlazeRoom& r = i->second;
  to_room(r, 51, Tdf().num("MBID", int64_t(xuid_)).num("RMID", id));
  r.members.erase(xuid_);
  const bool gone = r.members.empty() && !r.lasting;
  if (r.host == xuid_) {
    r.host = r.members.empty() ? 0 : r.members.begin()->first;
    if (r.host) to_room(r, 70, Tdf().num("MBID", int64_t(r.host)).num("RMID", id));
  }
  for (auto& [xuid, b] : w.here) if (b->watches_rooms_) b->tell(kRooms, gone ? 32 : 40, gone ? Tdf().num("RMID", id) : head_count(r));
  if (gone) w.rooms.erase(i);
}
void Blaze::rooms(const Ask& a) {
  BlazeWorld& w = host_.world();
  const Field& q = a.q;
  const Shelf s = shelf(host_.config());
  if (!in_ || s.categories.empty()) return unknown(a);
  rooms_open();
  const auto name_of = [&](uint64_t x) { const auto i = w.here.find(x); return i == w.here.end() ? std::string() : i->second->name_; };
  const auto watchers = [&](uint16_t command, const Tdf& t) { for (auto& [xuid, b] : w.here) if (b->watches_rooms_) b->tell(kRooms, command, t); };
  const auto i = w.rooms.find(q["RMID"].n);
  BlazeRoom* r = i == w.rooms.end() ? nullptr : &i->second;
  // He goes in: his game is told where he is, the others' that he is there.
  const auto go_in = [&](BlazeRoom& to, bool with_version) {
    for (const auto& [who, its] : to.members) meet(who);
    to.members[xuid_];
    if (!to.host && !to.lasting) to.host = xuid_;
    Tdf t;
    t.open("CDAT"); t.b += about_category(s, to.category).b; t.close();
    if (with_version) t.str("CRIT", "");
    t.open("MDAT"); t.b += about_member(to, xuid_).b; t.close();
    t.open("RDAT"); t.b += about_room(to, name_of(to.host)).b; t.close();
    t.open("VDAT"); t.b += about_view(s).b; t.close();
    if (with_version) t.num("VERS", 1);
    answer(a, t);
    for (const auto& [who, its] : to.members) if (who != xuid_) tell(kRooms, 50, about_member(to, who));
    to_room(to, 50, about_member(to, xuid_));
    watchers(40, head_count(to));
  };
  switch (a.command) {
    case 10:
      answer(a, {});
      if (q["UPDT"].n) tell(kRooms, 11, about_view(s));
      return;
    case 11:
      watches_rooms_ = q["VWID"].n == kView;
      answer(a, Tdf().num("VWID", q["VWID"].n));
      if (!watches_rooms_) return;
      for (size_t c = 1; c <= s.categories.size(); ++c) tell(kRooms, 21, about_category(s, int64_t(c)));
      for (const auto& [id, one] : w.rooms) tell(kRooms, 31, about_room(one, name_of(one.host)));
      return;
    case 20:
      if (!r) return answer(a, {}, kNoGame);
      if (int64_t(r->members.size()) >= r->most || (!r->password.empty() && r->password != q["PASS"].s)) return answer(a, {}, kFull);
      return go_in(*r, true);
    case 21: {
      const int64_t category = r ? r->category : 0;
      answer(a, Tdf().num("CTID", category).num("RMID", q["RMID"].n));
      return leave_room(q["RMID"].n);
    }
    case 102: {
      size_t mine = 0;
      for (const auto& [id, one] : w.rooms) mine += one.host == xuid_ && !one.lasting;
      if (mine >= kRoomsEach || q["CTID"].n < 1 || q["CTID"].n > int64_t(s.categories.size())) return answer(a, {}, kFull);
      BlazeRoom one;
      one.id = ++w.last;
      one.category = q["CTID"].n;
      one.most = std::clamp<int64_t>(q["RCAP"].n <= 0 ? 50 : q["RCAP"].n, 2, 50);
      one.made = int64_t(std::time(nullptr));
      one.name = q["RNAM"].s.substr(0, 60);
      one.password = q["PASS"].s.substr(0, 16);
      one.host = xuid_;
      take(one.attrs, q["ATTR"]);
      BlazeRoom& in = w.rooms[one.id] = one;
      watchers(31, about_room(in, name_));
      return go_in(in, false);
    }
    case 130:
      if (!r || !r->members.count(xuid_)) return answer(a, {}, kNotIn);
      take(r->attrs, q["ATTR"]);
      answer(a, {});
      return watchers(80, Tdf().texts("ATTR", texts(q["ATTR"])).num("RMID", r->id));
    case 170:
      if (!r || !r->members.count(xuid_)) return answer(a, {}, kNotIn);
      take(r->members[xuid_], q["ATTR"]);
      answer(a, {});
      return to_room(*r, 90, Tdf().texts("ATTR", texts(q["ATTR"])).num("EID", int64_t(xuid_)).num("RMID", r->id));
    case 120: {
      std::vector<Tdf> all;
      for (const auto& [none, one] : q["RMID"].in) if (const auto k = w.rooms.find(one.n); k != w.rooms.end()) all.push_back(about_room(k->second, name_of(k->second.host)));
      return answer(a, Tdf().list("RMSL", all));
    }
    case 140: case 150: case 160: return answer(a, {});
    default: return unknown(a);
  }
}

void Blaze::leave() {
  if (!in_) return;
  BlazeWorld& w = host_.world();
  in_ = watches_rooms_ = counts_ = false;
  search_ = {};
  lists_.clear();
  if (const auto i = w.here.find(xuid_); i == w.here.end() || i->second != this) return;
  w.here.erase(xuid_);                                 // (his own game is told no more)
  std::vector<int64_t> games, rooms;
  for (auto& [id, g] : w.games) if (g.player(xuid_)) games.push_back(id);
  for (auto& [id, r] : w.rooms) if (r.members.count(xuid_)) rooms.push_back(id);
  for (int64_t id : games) if (const auto i = w.games.find(id); i != w.games.end()) {
    if (const BlazeGame& g = i->second; g.state == kInGame && g.players.size() == 1)      // his guest has missed him already: it was he who went
      if (const auto r = w.results.find(g.report); r != w.results.end() && r->second.missed && r->second.missing == xuid_ && left_match(g.report, xuid_)) {
        r->second.counted.erase(r->second.missed);
        won_match(g.report, r->second.missed);
      }
    drop_out(i->second, xuid_, kLost, 0);
  }
  for (int64_t id : rooms) leave_room(id);
}
