// Results of matches, the players' statistics and the leaderboards (blaze.hpp). Which there are and how a result counts is in
// ea.txt of the game:
//
//   [report <name of the report>]      players = where in it the players are, by their numbers
//                                      score = the value there that is highest for the winner
//                                      own = where the sender's own values are; quit = the one that says that he left
//   [stat <name>]                      label = what the game calls it (20 letters)
//                                      of = count | won | lost | tied | quit | sum F | max F | min F | share A B | mean A B
//                                      when = F V: only matches in which field F is V            as = par | tenth
//   [group <name>]                     label = ..., stats = the names, in their order
//   [boards]                           names = the folders of leaderboards, in their order
//   [folder <name>]                    label = ..., names = the leaderboards in it. Tiger Woods needs one place more between the two. One chooses with up
//                                      and down, the folder while LT is held, the leaderboard while RT is
//   [board <name>]                     label = ..., by = <stat> or -<stat> (the lowest first), stats = its columns, least = <stat> <number>
//
// F is one of the player's own values. A and B are other statistics: share is A of B in percent, mean is A divided by B.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>

#include "blaze.hpp"

namespace {
enum { kStats = 7, kReports = 28 };
constexpr uint16_t kNoSuchCommand = 0x4003, kNoSuchBoard = 2, kNotHis = 1;
constexpr int64_t kMost = 10000000;                     // more than this is no result of anything
constexpr const char* kNoScope = "No_Scope_Defined";    // the game looks for its values under this

std::vector<std::string> words_of(const std::string& s) {
  std::vector<std::string> all;
  std::istringstream in(s);
  for (std::string one; in >> one;) all.push_back(one);
  return all;
}

using Config = std::map<std::string, Kept>;
const Kept* section(const Config& c, const std::string& name) { const auto i = c.find(name); return i == c.end() ? nullptr : &i->second; }
std::string value(const Kept* k, const std::string& name) {
  if (!k) return {};
  const auto i = k->find(name);
  return i == k->end() ? std::string() : i->second;
}

// ---- One player's ----
bool has(const Config& c, const Kept& his, const std::string& stat, double& v, int depth = 0) {
  const auto of = words_of(value(section(c, "stat " + stat), "of"));
  if (of.size() == 3 && (of[0] == "share" || of[0] == "mean")) {
    double a = 0, b = 0;
    if (depth > 3 || !has(c, his, of[2], b, depth + 1) || !b) return false;
    has(c, his, of[1], a, depth + 1);
    v = of[0] == "share" ? 100 * a / b : a / b;
    return true;
  }
  const auto i = his.find("stat." + stat);
  if (i == his.end()) return false;
  v = double(std::strtoll(i->second.c_str(), nullptr, 10));
  return true;
}
std::string shown(const Config& c, const Kept& his, const std::string& stat) {
  const Kept* s = section(c, "stat " + stat);
  const auto of = words_of(value(s, "of"));
  const std::string kind = of.empty() ? "" : of[0], as = value(s, "as");
  double v = 0;
  if (!has(c, his, stat, v)) return kind == "min" || kind == "max" || kind == "mean" || kind == "share" ? "-" : "0";
  char t[40];
  if (kind == "share") std::snprintf(t, sizeof t, "%.0f%%", v);
  else if (kind == "mean" || as == "tenth") std::snprintf(t, sizeof t, "%.1f", as == "tenth" ? v / 10 : v);
  else if (as == "par") std::snprintf(t, sizeof t, v ? "%+.0f" : "E", v);
  else std::snprintf(t, sizeof t, "%.0f", v);
  return t;
}

// ---- What there is ----
// What the game reads of a column's META: where the text stands, width, style, 1 = in the order of the ranks when sorted by it, 1 = hidden, property,
// 0 = the lowest is the best. KIND ~num, ~pct, ~pts, ~rnk: sorted as a number; ~nam: whom the player's menu is about.
Tdf column(const std::string& name, const std::string& label, const char* kind, const char* meta) {
  return Tdf().str("CATG", "online").str("DFLT", "").num("DRVD", 0).str("FRMT", "%s").str("KIND", kind).str("LDSC", label)
              .str("META", meta).str("NAME", name).str("SDSC", label).num("TYPE", 2);
}
std::vector<Tdf> columns(const Config& c, const std::string& names) {
  std::vector<Tdf> all;
  for (const auto& name : words_of(names)) {
    const std::string label = value(section(c, "stat " + name), "label").substr(0, 20);
    all.push_back(column(name, label, "~num", "CENTERED|0|0|0|0|0|1"));
  }
  return all;
}

struct Row { uint64_t xuid; std::string name; double by; int64_t rank; const Kept* his; };
// A leaderboard, best first. The same value: the same rank, by name.
std::vector<Row> rows(BlazeHost& host, const std::string& board) {
  const Config& c = host.config();
  const Kept* b = section(c, "board " + board);
  std::string by = value(b, "by");
  const bool lowest = !by.empty() && by[0] == '-';
  if (lowest) by.erase(0, 1);
  const auto least = words_of(value(b, "least"));
  std::vector<Row> all;
  host.everybody([&](uint64_t xuid, const std::string& name, const Kept& his) {
    double v = 0, n = 0;
    if (!has(c, his, by, v)) return;
    if (least.size() == 2 && (!has(c, his, least[0], n) || n < std::atof(least[1].c_str()))) return;
    all.push_back({xuid, name, lowest ? -v : v, 0, &his});
  });
  std::sort(all.begin(), all.end(), [](const Row& x, const Row& y) { return x.by != y.by ? x.by > y.by : name_before(x.name, y.name); });
  for (size_t i = 0; i < all.size(); ++i) all[i].rank = i && all[i].by == all[i - 1].by ? all[i - 1].rank : int64_t(i) + 1;
  return all;
}
}

void Blaze::stats(const Ask& a) {
  const Config& c = host_.config();
  const Field& q = a.q;
  const auto board = [&] { return section(c, "board " + q["NAME"].s) ? q["NAME"].s : std::string(); };
  const auto send = [&](const std::vector<Row>& all) {
    std::vector<Tdf> list;
    const auto stats = words_of(value(section(c, "board " + board()), "stats"));
    for (const Row& r : all) {
      std::vector<std::string> values{std::to_string(r.rank), r.name};      // (as in the columns of case 10)
      for (const auto& s : stats) values.push_back(shown(c, *r.his, s));
      list.push_back(Tdf().str("ENAM", r.name).num("ENID", int64_t(r.xuid)).num("RANK", r.rank).str("RSTA", values.size() < 3 ? "" : values[2]).words("STAT", values).num("UATT", 0));
    }
    answer(a, Tdf().list("LDLS", list));
  };
  switch (a.command) {
    case 3: {                                           // the groups of statistics
      std::vector<Tdf> all;
      for (const auto& [name, its] : c)
        if (!name.compare(0, 6, "group ")) all.push_back(Tdf().str("DESC", value(&its, "label")).str("META", "").str("NAME", name.substr(6)));
      return answer(a, Tdf().list("GRPS", all));
    }
    case 4: {                                           // one of them: its columns
      const Kept* g = section(c, "group " + q["NAME"].s);
      if (!g) return answer(a, {}, kNoSuchBoard);
      return answer(a, Tdf().str("CNAM", "online").str("DESC", value(g, "label")).type("ETYP", 0x7802, 1).str("META", "").str("NAME", q["NAME"].s)
                           .list("STAT", columns(c, value(g, "stats"))));
    }
    case 5: case 16: {                                  // players' values in it. 16: in a message of their own afterwards
      const Kept* g = section(c, "group " + q["NAME"].s);
      if (!g) return answer(a, {}, kNoSuchBoard);
      std::vector<Tdf> all;
      for (const auto& [none, who] : q["EID"].in) {
        const Kept* his = all.size() < 100 ? host_.kept_of(uint64_t(who.n)) : nullptr;
        if (!his) continue;
        std::vector<std::string> values;
        for (const auto& s : words_of(value(g, "stats"))) values.push_back(shown(c, *his, s));
        all.push_back(Tdf().num("EID", who.n).type("ETYP", 0x7802, 1).num("POFF", q["POFF"].n).words("STAT", values));
      }
      Tdf t;
      t.str("GRNM", q["NAME"].s).str("KEY", kNoScope).num("LAST", 1).open("STS").list("STAT", all).close().num("VID", q["VID"].n);
      if (a.command == 16) { answer(a, {}); return tell(kStats, 50, t); }
      return answer(a, Tdf().map("KSSV", {{kNoScope, Tdf().list("STAT", all)}}));
    }
    case 15: return answer(a, {});                      // kinds of them (by course and so on): none
    case 17: {                                          // the leaderboards: a tree, a message for each of its places. The next ones of a place are its CHDS to CHDE - 1
      struct Place { std::string name, label; std::vector<std::string> under; };
      std::vector<Place> tree{{q["NAME"].s, "Leaderboards", words_of(value(section(c, "boards"), "names"))}};
      if (tree[0].under.empty()) return unknown(a);
      answer(a, {});
      std::vector<std::pair<size_t, size_t>> next;
      for (size_t i = 0; i < tree.size() && tree.size() < 500; ++i) {
        const auto under = tree[i].under;
        next.push_back({under.empty() ? 0 : tree.size() + 1, under.empty() ? 0 : tree.size() + 1 + under.size()});
        for (const auto& name : under) {
          const bool all = !name.empty() && name.back() == '.';                          // what is between a folder and its leaderboards
          const Kept* folder = section(c, "folder " + (all ? name.substr(0, name.size() - 1) : name));
          tree.push_back({name, value(folder ? folder : section(c, "board " + name), "label"),
                          !folder ? std::vector<std::string>() : all ? words_of(value(folder, "names")) : std::vector<std::string>{name + "."}});
        }
      }
      next.resize(tree.size());
      for (size_t i = 0; i < tree.size(); ++i)
        tell(kStats, 51, Tdf().num("CHDE", int64_t(next[i].second)).num("CHDS", int64_t(next[i].first)).num("LAST", i + 1 == tree.size()).str("NAME", tree[i].name)
                             .num("NDID", int64_t(i) + 1).str("RTNM", q["NAME"].s).str("SDES", tree[i].label.substr(0, 20)));
      return;
    }
    case 10: {
      const std::string name = board();
      const Kept* b = section(c, "board " + name);
      if (!b) return answer(a, {}, kNoSuchBoard);
      const std::string by = value(b, "by");
      const bool lowest = !by.empty() && by[0] == '-';
      std::vector<Tdf> all{column("RANK", "Rank", "~rnk", "CENTERED|0|0|1|0|0|0"), column("NAME", "Player", "~nam", "LEFT|0|0|0|0|0|1")};
      for (Tdf& one : columns(c, value(b, "stats"))) all.push_back(std::move(one));
      // META: F = in the order of the friends, whose board it is (a player's), the column of the names, of the ranks
      return answer(a, Tdf().num("ASCD", lowest).str("BNAM", name).str("DESC", value(b, "label")).type("ETYP", 0x7802, 1).num("LBSZ", 1000)
                           .list("LIST", all).str("META", "0|M|1|0").str("NAME", name.substr(0, 20)).str("SNAM", lowest ? by.substr(1) : by));
    }
    case 12: {                                          // from a rank on
      if (board().empty()) return answer(a, {}, kNoSuchBoard);
      auto all = rows(host_, board());
      const size_t from = size_t(std::clamp<int64_t>(q["STRT"].n - 1, 0, int64_t(all.size())));
      const size_t n = size_t(std::clamp<int64_t>(q["COUN"].n, 0, 100));
      return send({all.begin() + from, all.begin() + std::min(all.size(), from + n)});
    }
    case 13: {                                          // around a player; if he is not in it, its end when that is asked for
      if (board().empty()) return answer(a, {}, kNoSuchBoard);
      auto all = rows(host_, board());
      const int64_t n = std::clamp<int64_t>(q["COUN"].n, 0, 100), size = int64_t(all.size());
      const auto me = std::find_if(all.begin(), all.end(), [&](const Row& r) { return int64_t(r.xuid) == q["CENT"].n; });
      if (me == all.end() && !q["BOTT"].n) return send({});
      const int64_t from = std::max<int64_t>(0, std::min((me == all.end() ? size : me - all.begin()) - n / 2, size - n));
      return send({all.begin() + from, all.begin() + std::min(size, from + n)});
    }
    case 14: {                                          // some players, for example his friends
      if (board().empty()) return answer(a, {}, kNoSuchBoard);
      std::set<int64_t> who;
      for (const auto& [none, one] : q["IDLS"].in) who.insert(one.n);
      std::vector<Row> some;
      for (const Row& r : rows(host_, board())) if (who.count(int64_t(r.xuid)) && some.size() < 100) some.push_back(r);
      return send(some);
    }
    case 18: return answer(a, Tdf().num("CNT", int64_t(rows(host_, board()).size())));
    default: return unknown(a);
  }
}

// ---- Results -------------------------------------------------------------------------------------------------
// Everybody's game sends the scores of all, and the rest only of the one who plays there. So each player's own counts for him, once, if
// he was in the match. Who leaves a running match without one has lost.

namespace {
struct Result { std::string how; bool quit; const Field* own; };         // how: won, lost, tied, or nothing for who played alone

void count(const Config& c, Kept& his, const Result& r) {
  static const Field none;
  const Field& own = r.own ? *r.own : none;
  for (const auto& [name, its] : c) {
    if (name.compare(0, 5, "stat ")) continue;
    const auto of = words_of(value(&its, "of")), when = words_of(value(&its, "when"));
    if (of.empty() || (when.size() == 2 && std::to_string(own[when[0]].n) != when[1])) continue;
    const std::string key = "stat." + name.substr(5), &kind = of[0];
    const auto old = his.find(key);
    int64_t v = old == his.end() ? 0 : std::strtoll(old->second.c_str(), nullptr, 10);
    if (kind == "count") ++v;
    else if (kind == "won" || kind == "lost" || kind == "tied") v += kind == r.how;
    else if (kind == "quit") v += r.quit;
    else if (of.size() == 2 && own[of[1]].kind == Field::Number) {
      const int64_t x = own[of[1]].n;
      if (x > kMost || x < -kMost) continue;
      if (kind == "sum") v += x;
      else if (r.quit) continue;                        // (what was not played to its end is no best round)
      else if (kind == "max") v = old == his.end() ? x : std::max(v, x);
      else if (kind == "min") v = old == his.end() ? x : std::min(v, x);
      else continue;
    } else continue;
    his[key] = std::to_string(v);
  }
}
}

void Blaze::reports(const Ask& a) {
  const Field& report = a.q["RPRT"];
  if (a.command != 1 && a.command != 2 && a.command != 101) return unknown(a);
  if (a.command == 2) return answer(a, {});             // between the holes, and of a round alone: is kept by his own game
  BlazeWorld& w = host_.world();
  const int64_t number = report["GRID"].n;
  const auto match = w.results.find(number);
  if (match == w.results.end() || !match->second.were.count(xuid_)) return answer(a, {}, kNotHis);
  answer(a, {});
  const Config& c = host_.config();
  const Kept* how = section(c, "report " + report["GTYP"].s);
  if (how && match->second.ranked && match->second.counted.insert(xuid_).second) {
    Result r{"", false, &a.q[value(how, "own")]};
    r.quit = !value(how, "quit").empty() && (*r.own)[value(how, "quit")].n != 0;
    const std::string score = value(how, "score");
    int64_t his = 0, best = -kMost;                     // best: of the others who stayed to the end
    int others = 0;
    for (const auto& [who, p] : report[value(how, "players")].in) {
      const uint64_t xuid = std::strtoull(who.c_str(), nullptr, 10);
      if (xuid == xuid_) his = p[score].n;
      else if (match->second.were.count(xuid) && !match->second.left.count(xuid)) { ++others; best = std::max(best, p[score].n); }
    }
    if (match->second.were.size() > 1) r.how = r.quit ? "lost" : !others || his > best ? "won" : his == best ? "tied" : "lost";
    if (Kept* kept = host_.kept_of(xuid_)) { count(c, *kept, r); host_.changed(xuid_); }
    host_.tell("result of match " + std::to_string(number) + ": " + (r.how.empty() ? "alone" : r.how) + (r.quit ? ", left it" : "") + ", " + std::to_string(his));
  }
  tell(kReports, 114, Tdf().num("EROR", 0).num("FNL", 1).num("GHID", number).num("GRID", number));
}

void Blaze::left_match(int64_t number, uint64_t xuid) {
  const auto match = host_.world().results.find(number);
  if (match == host_.world().results.end() || !match->second.ranked || match->second.were.size() < 2 || !match->second.were.count(xuid)) return;
  if (!match->second.counted.insert(xuid).second) return;
  match->second.left.insert(xuid);
  if (Kept* kept = host_.kept_of(xuid)) { count(host_.config(), *kept, {"lost", true, nullptr}); host_.changed(xuid); }
  host_.tell("match " + std::to_string(number) + ": " + std::to_string(xuid) + " left it, and has lost");
}
