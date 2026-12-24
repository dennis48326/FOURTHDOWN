// The game's playbooks (<team>-pb.iff in vc_53450030) and the player's own copies of them: reading, editing one
// player's job in one play, saving. Format: README "Playbooks". A book of one's own is kept as the team's original
// plus a list of changed jobs; every changed job is written as a new step list in the free space after the game's
// steps (lists are shared between plays, so they are never edited in place). New play names go into the places of the
// names they replace and the free space after the game's names.
// Own file = the 78768-byte playbook + 32 bytes {"NFLB", version, CRC-32 of the original's body, team name}; with plays
// added or removed (version 2) + 548 bytes {"SLOT", count, for every play of the file the original's number, or the
// number of the play it was copied from + 0x8000}.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace plays {

constexpr std::uint32_t kBookBytes = 78768, kTrailer = 32, kHeader = 32, kMost = 270, kSlotBlock = 8 + kMost * 2;
constexpr float kFoot = 30.48f, kYard = 91.44f;  // the game's unit is the centimetre
constexpr int kPlayers = 11;

struct TeamName { const char *code, *name, *nick; };
inline const TeamName kTeams[] = {
    {"ARZ", "Arizona", "Cardinals"}, {"ATL", "Atlanta", "Falcons"}, {"BAL", "Baltimore", "Ravens"}, {"BUF", "Buffalo", "Bills"}, {"CAR", "Carolina", "Panthers"},
    {"CHI", "Chicago", "Bears"}, {"CIN", "Cincinnati", "Bengals"}, {"CLE", "Cleveland", "Browns"}, {"DAL", "Dallas", "Cowboys"}, {"DEN", "Denver", "Broncos"},
    {"DET", "Detroit", "Lions"}, {"GB", "Green Bay", "Packers"}, {"HOU", "Houston", "Texans"}, {"IND", "Indianapolis", "Colts"}, {"JAX", "Jacksonville", "Jaguars"},
    {"KC", "Kansas City", "Chiefs"}, {"MIA", "Miami", "Dolphins"}, {"MIN", "Minnesota", "Vikings"}, {"NE", "New England", "Patriots"}, {"NO", "New Orleans", "Saints"},
    {"NYG", "New York Giants", "Giants"}, {"NYJ", "New York Jets", "Jets"}, {"OAK", "Oakland", "Raiders"}, {"PHI", "Philadelphia", "Eagles"},
    {"PIT", "Pittsburgh", "Steelers"}, {"SD", "San Diego", "Chargers"}, {"SEA", "Seattle", "Seahawks"}, {"SF", "San Francisco", "49ers"}, {"STL", "St. Louis", "Rams"},
    {"TB", "Tampa Bay", "Buccaneers"}, {"TEN", "Tennessee", "Titans"}, {"WAS", "Washington", "Redskins"}, {"GEN", "General", ""}, {"WCO", "West Coast", ""}};

inline std::uint32_t crc32(const std::uint8_t* p, std::size_t n) {
  std::uint32_t c = ~0u;
  for (std::size_t i = 0; i < n; ++i) {
    c ^= p[i];
    for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
  }
  return ~c;
}

// One file of the archive <game>\vc_53450030\0..F: {hash, bytes, first sector}; the hash is the CRC-32 of the
// upper-case UTF-16 name; sectors of 2048 bytes run on through the 16 parts.
inline bool archive_read(const std::string& gameDir, const std::string& name, std::vector<std::uint8_t>& out) {
  const std::string base = gameDir + "\\vc_53450030\\";
  std::ifstream f(base + "0", std::ios::binary);
  std::uint32_t head[39];
  if (!f.read(reinterpret_cast<char*>(head), 0x9C)) return false;
  const std::uint32_t count = head[0];
  if (!count || count > 100000) return false;
  std::vector<std::uint8_t> key;
  for (char c : name) key.push_back(std::uint8_t(c >= 'a' && c <= 'z' ? c - 32 : c)), key.push_back(0);
  const std::uint32_t hash = crc32(key.data(), key.size());
  std::vector<std::uint32_t> dir(count * 3);
  if (!f.read(reinterpret_cast<char*>(dir.data()), std::streamsize(count) * 12)) return false;
  for (std::uint32_t i = 0; i < count; ++i) {
    if (dir[i * 3] != hash) continue;
    std::uint32_t left = dir[i * 3 + 1], sector = dir[i * 3 + 2];
    if (left > (64u << 20)) return false;
    out.resize(left);
    std::uint8_t* to = out.data();
    for (int part = 0; part < 16 && left; ++part) {
      const std::uint32_t size = head[3 + part];
      if (sector >= size) { sector -= size; continue; }
      char pn[2] = {"0123456789ABCDEF"[part], 0};
      std::ifstream p(base + pn, std::ios::binary);
      const std::uint32_t take = std::uint32_t(std::min<std::uint64_t>(left, std::uint64_t(size - sector) * 2048));
      p.seekg(std::streamoff(sector) * 2048);
      if (!p.read(reinterpret_cast<char*>(to), take)) return false;
      to += take; left -= take; sector = 0;
    }
    return left == 0;
  }
  return false;
}

struct Step {
  std::uint8_t op = 0, flags = 0, a = 0, b = 0;  // flags: 4 = the first after the stance, 2 = the last
  std::uint32_t v = 0;
  bool operator==(const Step& o) const { return op == o.op && flags == o.flags && a == o.a && b == o.b && v == o.v; }
};
static_assert(sizeof(Step) == 8);
enum : std::uint8_t { kOpStance = 0x01, kOpStance2 = 0x1B, kOpRush = 0x0B, kOpZone = 0x0D, kOpMan = 0x0E, kOpRoute = 0x12,
                     kOpSnap = 0x02, kOpTakeSnap = 0x03, kOpDrop = 0x04, kOpBlock = 0x11, kOpHandoff = 0x13, kOpCarry = 0x15, kOpTake = 0x16 };

struct Job {
  std::uint32_t assign = 0;  // the slot's word; its low 4 bits are the step count
  std::vector<Step> steps;
  bool operator==(const Job& o) const { return (assign | 15) == (o.assign | 15) && steps == o.steps; }
};

// ---- Route legs (op 0x12; the game's reader 002B60A0, its play art 00182110) -------------------------------
// Inside / outside is measured from the player's own side of the ball at the snap.
enum Dir { kUp, kSeam, kPost, kSlant, kIn, kOut, kCorner, kComeback, kCurl, kSwing, kSitOut, kSitIn, kDirs };
inline int leg_dir(const Step& s) { return int(s.v & 15); }
inline int leg_feet(const Step& s) { return int(s.v >> 24) - 0x40; }
inline void set_leg(Step& s, int dir, int feet) {
  s.v = (s.v & 0x00FFFFF0u) | std::uint32_t(dir) | (std::uint32_t(std::clamp(feet, -0x40, 0xBF) + 0x40) << 24);
}
inline Step new_leg(int dir, int feet) { Step s; s.op = kOpRoute; s.v = 0x00F00000u; set_leg(s, dir, feet); return s; }
inline bool dir_straight(int d) { return d >= kUp && d <= kCorner; }
struct Vec { float x = 0, y = 0; };  // x + = the offence's left, y + = towards the defence's end
// A straight direction as a unit step for a player on side `side` (+1 left of the ball, -1 right).
inline Vec dir_vec(int d, int side) {
  static const float deg[] = {0, -30, -45, -60, -90, 90, 45};
  const float a = deg[d] * 3.14159265f / 180.0f;
  return {std::sin(a) * float(side), std::cos(a)};
}

// ---- Zones (op 0x0D): bits 0-11 the area and the two receivers it watches, 16-23 feet deep, 24-31 feet to the left
struct ZoneKind { std::uint32_t id; const char* name; };
inline ZoneKind zone_kind(int feetLeft, int feetDeep) {  // the area the game's own books give a zone at this place
  const int ax = std::abs(feetLeft);
  const bool l = feetLeft > 0;
  if (feetDeep >= 40) {
    if (ax < 12) return {0x897, "Deep middle"};
    if (ax < 30) return l ? ZoneKind{0x8A9, "Deep inside left"} : ZoneKind{0x867, "Deep inside right"};
    if (ax < 40) return l ? ZoneKind{0xB9A, "Deep half left"} : ZoneKind{0xB67, "Deep half right"};
    return l ? ZoneKind{0x99A, "Deep outside left"} : ZoneKind{0xA76, "Deep outside right"};
  }
  if (ax >= 34) return l ? ZoneKind{0x59A, "Flat left"} : ZoneKind{0x676, "Flat right"};
  if (ax >= 9) return l ? ZoneKind{0x4A9, "Hook left"} : ZoneKind{0x467, "Hook right"};
  return {0x478, "Short middle"};
}
inline int zone_left(const Step& s) { return int(s.v >> 24) - 0x80; }
inline int zone_deep(const Step& s) { return int((s.v >> 16) & 255) - 0x40; }

// ---- Man coverage (op 0x0E; the game shares the receivers out in 001A1E80) -----------------------------------
// Bits 16-19 who: 0 = the game matches them up, 1-5 the offence's slot 6-10, 6-10 the receivers across the field
// (6 = the offence's far right ... 10 = far left; the play mirrored: the other way), 11 a back, 12 a tight end,
// 13 a wide receiver (each the nearest one free), 14 their best receiver. Bit 28 = he may be the second man on him.
// Bit 0 press, 4-11 feet off him + 0x40, 12-15 the side he plays on.
enum ManWho { kManAuto = 0, kManRight = 6, kManLeft = 10, kManBack = 11, kManTight = 12, kManWide = 13, kManBest = 14 };
inline int man_who(const Step& s) { return int(s.v >> 16) & 15; }
inline bool man_double(const Step& s) { return (s.v >> 28) & 1; }
inline bool man_press(const Step& s) { return s.v & 1; }

// ---- Rush lanes (op 0x0B, bits 27-31; the gap table 00520FE8): 0 = far right ... 8 = over the centre ... 16
inline float lane_x(int lane) { return lane <= 0 ? -685.8f : lane >= 16 ? 685.8f : float(lane - 8) * 76.2f; }
inline int lane_at(float x) {
  int best = 0;
  for (int i = 1; i < 17; ++i)
    if (std::fabs(lane_x(i) - x) < std::fabs(lane_x(best) - x)) best = i;
  return best;
}
inline int rush_lane(const Step& s) { return int(s.v >> 27); }

// ---- Runs -----------------------------------------------------------------------------------------------------
// The quarterback's last step is the handoff (op 0x13: bits 0-3 who gets the ball, 4-7 how), the runner's last two are
// "take it" (op 0x16: bits 28-31 the hole, 1 = far left ... 8 = far right, bits 4-9 tenths of a second he waits, bits 0-3
// 1 = the quarterback turns to the left) and "run to" (op 0x15: a place, then he turns upfield).
enum Handoff { kHandoff = 0, kToss = 1, kReverse = 2, kShovel = 3, kDraw = 4, kCounter = 5, kTossCounter = 6, kSprint = 7, kStretch = 8 };
inline int handoff_who(const Step& s) { return int(s.v & 15); }
inline int handoff_kind(const Step& s) { return int(s.v >> 4) & 15; }
inline bool handoff_plain(int kind) { return kind == kHandoff || kind == kToss || kind == kDraw || kind == kCounter || kind == kStretch; }
inline int run_hole(int feetLeft) {  // the hole the game's own runs to such a place have
  const int a = std::abs(feetLeft), h = a >= 12 ? 1 : a >= 7 ? 2 : a >= 4 ? 3 : 4;
  return feetLeft > 0 ? h : 9 - h;
}
// A place in a "run to" or block step: bits 24-31 feet to the left + 0x80, 16-23 feet upfield + 0x40.
inline Vec step_place(const Step& s) { return {float(int(s.v >> 24) - 0x80) * kFoot, float(int((s.v >> 16) & 255) - 0x40) * kFoot}; }
inline void set_step_place(Step& s, int feetLeft, int feetUp) {
  s.v = (s.v & 0xFFFFu) | (std::uint32_t(std::clamp(feetLeft, -80, 80) + 0x80) << 24) | (std::uint32_t(std::clamp(feetUp, -45, 90) + 0x40) << 16);
}
// "Run to", bits 14-15: from where the place counts: 0 / 3 the ball, 1 his own spot, 2 where a blocker's block (bits 4-7
// the player, 10-13 the number of his step) is made.
inline int carry_from(const Step& s) { return int(s.v >> 14) & 3; }
inline int carry_follows(const Step& s) { return carry_from(s) == 2 ? int(s.v >> 4) & 15 : -1; }

// ---- Blocks (op 0x11): bits 0-4 the kind (units) and its variant (tens), 5 the place counts from his own spot (else
// from the ball), 6-11 tenths of a second he waits, 14-15 he turns the defender 0 left, 1 right, 2 neither.
enum BlockKind { kDrive, kZoneBlock, kHook, kPull, kLead, kDownfield, kBlockKinds, kOtherBlock = -1 };
inline int block_kind(const Step& s) {
  switch (int(s.v & 31) % 10) {
    case 0: return kDrive;
    case 8: return kZoneBlock;
    case 5: return kHook;
    case 2: return kPull;
    case 4: return kLead;
    case 3: return kDownfield;
  }
  return kOtherBlock;  // pass protection and the like
}
inline bool block_from_him(const Step& s) { return (s.v >> 5) & 1; }
inline void set_block_turn(Step& s, int turn) { s.v = (s.v & ~0xC000u) | std::uint32_t(turn) << 14; }

enum Side { kOffense, kDefense, kSpecial };

class Book {
 public:
  std::string name, team;  // team = the archive code (PIT, ...)
  std::map<std::pair<int, int>, Job> edits;  // {play, player} -> the new job
  std::map<int, std::string> names;          // play -> its new name
  using Spots = std::array<std::int16_t, 6>;  // x at the line-up, in motion to his left / right goal; the same for y
  std::map<std::pair<int, int>, Spots> spots;  // {formation, player} -> where he stands now
  // A play of one's own: a copy of play `from` of the original (what differs is in edits, names), at the end of a
  // formation's list. Its number here is kNewPlay and up; in the file it gets a place in the table.
  struct Made {
    int formation, from;
    bool operator==(const Made& o) const { return formation == o.formation && from == o.from; }
  };
  static constexpr int kNewPlay = 1000;
  std::map<int, Made> made;
  std::set<std::pair<int, int>> removed;  // {formation, original play}: taken out of the list

  bool from_team(const std::string& gameDir, const std::string& code) {
    std::vector<std::uint8_t> b;
    if (!archive_read(gameDir, code + "-pb.iff", b) || !adopt(b)) return false;
    team = code;
    edits.clear();
    names.clear();
    spots.clear();
    made.clear();
    removed.clear();
    return true;
  }
  // An own book: the team's original from the archive, and what differs from it.
  bool load(const std::string& gameDir, const std::string& path, const std::string& bookName) {
    std::vector<std::uint8_t> b;
    std::vector<int> slots;
    std::string code;
    if (!read_file(path, b, code, &slots) || !from_team(gameDir, code)) return false;
    name = bookName;
    const std::vector<std::uint8_t> original = d_;
    d_ = b;
    std::map<std::pair<int, int>, Job> diff;
    std::map<int, std::string> renamed;
    std::map<std::pair<int, int>, Spots> moved;
    std::map<int, Made> own;
    // (another team's plays under this team's code: other formations, not one of ours)
    bool ok = sane() && !std::memcmp(&b[0x54], &original[0x54], 4);
    std::vector<int> id;  // the file's plays -> the numbers here
    if (ok) {
      const int first = int(std::size_t(std::min<std::uint32_t>(kMost, u(0x58))));
      std::uint32_t before = 0;
      std::memcpy(&before, &original[0x58], 4);
      if (slots.empty()) for (int p = 0; p < first; ++p) slots.push_back(p);
      ok = int(slots.size()) == first;
      for (int p = 0; ok && p < first; ++p) {
        const int from = slots[std::size_t(p)] & 0x7FFF;
        ok = from < int(before);
        if (!(slots[std::size_t(p)] & 0x8000)) { id.push_back(from); continue; }
        const int n = kNewPlay + int(own.size());
        id.push_back(n);
        own[n] = {-1, from};
        for (int f = 0; f < formations(); ++f)
          for (int j = 0; j < kListMost; ++j)
            if ((list(f, j) & 0x1FF) == p) own[n].formation = f;
        ok = ok && own[n].formation >= 0;
      }
    }
    std::vector<std::vector<int>> lists;
    for (int f = 0; ok && f < formations(); ++f) {
      lists.emplace_back();
      for (int j = 0; j < kListMost; ++j)
        if (const int w = list(f, j) & 0x1FF; w < int(id.size())) lists.back().push_back(id[std::size_t(w)]);
    }
    if (ok)
      for (int f = 0; f < formations(); ++f)
        for (int k = 0; k < kPlayers; ++k)
          if (std::memcmp(&b[spot_at(f, k)], &original[spot_at(f, k)], sizeof(Spots))) moved[{f, k}] = stored_spots(f, k);
    if (ok)
      for (int p = 0; p < plays(); ++p) {
        renamed[id[std::size_t(p)]] = stored_name(p);
        for (int k = 0; k < kPlayers; ++k) {  // an unchanged job is the original's own step list
          const std::uint32_t o = slot(p, k), was = slot(slots[std::size_t(p)] & 0x7FFF, k), at = ptr(o + 4);
          std::uint32_t w[2];
          std::memcpy(w, &original[was], 8);
          if (u(o) != w[0] || (w[0] & 15 && at != was + 4 + w[1] - 1)) diff[{id[std::size_t(p)], k}] = stored(p, k);
        }
      }
    d_ = original;
    edits = diff;
    spots = moved;
    if (ok) {
      made = own;
      for (int f = 0; f < formations(); ++f)
        for (int p : original_plays(f))
          if (std::find(lists[std::size_t(f)].begin(), lists[std::size_t(f)].end(), p) == lists[std::size_t(f)].end()) removed.insert({f, p});
    }
    if (ok)
      for (const auto& [p, n] : renamed)
        if (n != stored_name(p)) names[p] = n;
    return ok;
  }
  static bool read_file(const std::string& path, std::vector<std::uint8_t>& book, std::string& code, std::vector<int>* slots = nullptr) {
    std::ifstream f(path, std::ios::binary);
    constexpr std::uint32_t most = kBookBytes + kTrailer;
    std::vector<std::uint8_t> b(most + kSlotBlock + 1);
    f.read(reinterpret_cast<char*>(b.data()), std::streamsize(b.size()));
    const auto got = std::uint32_t(f.gcount());
    if ((got != most && got != most + kSlotBlock) || std::memcmp(&b[kBookBytes], "NFLB", 4)) return false;
    if (got > most) {
      const std::uint32_t n = b[most + 4] | (b[most + 5] << 8);
      if (std::memcmp(&b[most], "SLOT", 4) || n > kMost) return false;
      if (slots)
        for (std::uint32_t i = 0; i < n; ++i) slots->push_back(b[most + 8 + 2 * i] | (b[most + 9 + 2 * i] << 8));
    }
    char t[17] = {};
    std::memcpy(t, &b[kBookBytes + 12], 16);
    code = t;
    b.resize(kBookBytes);
    book.swap(b);
    return true;
  }
  bool save(const std::string& path) const {
    std::vector<std::uint8_t> b = d_;
    std::vector<int> order;       // the plays in the file's table
    std::map<int, int> place;     // play -> its place there
    const bool other = !made.empty() || !removed.empty();
    if (!build_table(b, order)) return false;
    for (std::size_t i = 0; i < order.size(); ++i) place[order[i]] = int(i);
    std::uint32_t used = u(0x60);
    const std::uint32_t steps = ptr(0x88), room = (ptr(0x50) - steps) / 8;
    for (const auto& [key, job] : edits) {
      if (!place.count(key.first)) continue;  // changed, then removed
      const std::uint32_t n = std::uint32_t(job.steps.size()), at = steps + used * 8, o = slot(place[key.first], key.second);
      if (!n || n > 15 || used + n > room) return false;
      std::memcpy(&b[at], job.steps.data(), n * 8);
      const std::uint32_t w[2] = {(job.assign & ~15u) | n, at - (o + 4) + 1};
      std::memcpy(&b[o], w, 8);
      if (const Step& s = job.steps.back(); key.second == 0 && s.op == kOpHandoff && handoff_plain(handoff_kind(s))) {
        std::uint32_t fl = 0;  // the play's flag "a toss" goes with it, as in all of the game's own
        std::memcpy(&fl, &b[o - 4], 4);
        fl = handoff_kind(s) == kToss ? fl | kFlagToss : fl & ~kFlagToss;
        std::memcpy(&b[o - 4], &fl, 4);
      }
      used += n;
    }
    std::memcpy(&b[0x60], &used, 4);
    for (const auto& [key, s] : spots) std::memcpy(&b[spot_at(key.first, key.second)], s.data(), sizeof s);
    std::map<int, std::uint32_t> at;
    const std::map<int, std::string> written = names_with(made, names);
    if (!place_names(written, at)) return false;
    for (const auto& [p, o] : at)
      if (p < kNewPlay) std::memset(&b[ptr(play(p))], 0, stored_name(p).size() * 2);
    for (const auto& [p, o] : at) {
      const std::string& n = written.at(p);
      for (std::size_t i = 0; i <= n.size(); ++i) b[o + 2 * i] = i < n.size() ? std::uint8_t(n[i]) : 0, b[o + 2 * i + 1] = 0;
      if (!place.count(p)) continue;
      const std::uint32_t to = play(place[p]), w = o - to + 1;
      std::memcpy(&b[to], &w, 4);
    }
    std::uint8_t t[kTrailer] = {'N', 'F', 'L', 'B', std::uint8_t(other ? 2 : 1)};
    std::vector<std::uint8_t> extra(other ? kSlotBlock : 0);
    if (other) {
      std::memcpy(extra.data(), "SLOT", 4);
      extra[4] = std::uint8_t(order.size()), extra[5] = std::uint8_t(order.size() >> 8);
      for (std::size_t i = 0; i < order.size(); ++i) {
        const int w = order[i] < kNewPlay ? order[i] : base(order[i]) | 0x8000;
        extra[8 + 2 * i] = std::uint8_t(w), extra[9 + 2 * i] = std::uint8_t(w >> 8);
      }
    }
    const std::uint32_t c = crc32(&d_[kHeader], kBookBytes - kHeader);
    std::memcpy(t + 8, &c, 4);
    std::memcpy(t + 12, team.data(), std::min<std::size_t>(team.size(), 15));
    // a whole file or none: written beside it, then moved over it
    const std::string tmp = path + ".tmp";
    {
      std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
      f.write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size()));
      f.write(reinterpret_cast<const char*>(t), kTrailer);
      f.write(reinterpret_cast<const char*>(extra.data()), std::streamsize(extra.size()));
      f.close();
      if (!f) return false;
    }
    std::remove(path.c_str());
    return std::rename(tmp.c_str(), path.c_str()) == 0;
  }
  bool room_for(int more) const {
    std::size_t n = u(0x60) + std::size_t(more);
    for (const auto& e : edits) n += e.second.steps.size();
    return n <= (ptr(0x50) - ptr(0x88)) / 8;
  }

  int formations() const { return int(u(0x54)); }
  int plays() const { return int(u(0x58)); }
  std::string formation_name(int f) const { return text(ptr(form(f))); }
  std::string play_name(int p) const {
    const auto i = names.find(p);
    return i != names.end() ? i->second : stored_name(p);
  }
  // The name a play has without a change of its own ("New Play 1" ... for the ones made here).
  std::string stored_name(int p) const { return p >= kNewPlay ? "New Play " + std::to_string(p - kNewPlay + 1) : text(ptr(play(p))); }
  // The characters the game's own names use (and j).
  static bool name_char(unsigned c) {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == ' ' || c == '-' || c == '\'' || c == '/' || c == ':';
  }
  static constexpr std::size_t kNameMost = 25;  // the longest of the game's own
  // An empty name (or the original one) is the original name again. False: no room for it.
  bool set_name(int p, const std::string& want) {
    std::string n;
    for (char c : want)
      if (name_char(std::uint8_t(c)) && !(n.empty() && c == ' ') && n.size() < kNameMost) n += c;
    while (!n.empty() && n.back() == ' ') n.pop_back();
    std::map<int, std::string> next = names;
    if (n.empty() || n == stored_name(p)) next.erase(p);
    else next[p] = n;
    std::map<int, std::uint32_t> at;
    if (!place_names(names_with(made, next), at)) return false;
    names.swap(next);
    return true;
  }
  bool renamed(int p) const { return names.count(p) != 0; }
  std::vector<int> original_plays(int f) const {
    std::vector<int> r;
    for (int j = 0; j < kListMost; ++j) {
      const int w = list(f, j) & 0x1FF;
      if (w < plays() && std::find(r.begin(), r.end(), w) == r.end()) r.push_back(w);
    }
    return r;
  }
  std::vector<int> formation_plays(int f) const {
    std::vector<int> r = original_plays(f);
    if (!removed.empty()) r.erase(std::remove_if(r.begin(), r.end(), [&](int p) { return removed.count({f, p}) != 0; }), r.end());
    for (const auto& [p, m] : made)
      if (m.formation == f) r.push_back(p);
    return r;
  }

  // ---- Plays of one's own, plays taken out ----
  static constexpr int kListMost = 36;     // plays in one formation (the game's lists and loops)
  static constexpr int kTableMost = 256;   // offence and defence: the game's play history keeps a play in one byte
  // Its number in the saved file (save() orders the plays anew when some were added or removed), -1 = not in it.
  int file_index(int p) const {
    std::vector<std::uint8_t> b = d_;
    std::vector<int> order;
    if (!build_table(b, order)) return -1;
    const auto at = std::find(order.begin(), order.end(), p);
    return at == order.end() ? -1 : int(at - order.begin());
  }
  int base(int p) const { return p >= kNewPlay ? made.at(p).from : p; }
  bool is_new(int p) const { return p >= kNewPlay; }
  // A coverage call, not a front call: somebody has a zone or a man.
  bool coverage(int p) const {
    for (int k = 0; k < kPlayers; ++k)
      if (const int op = defense_op(job(p, k)); op == kOpZone || op == kOpMan) return true;
    return false;
  }
  // Why formation f can take no more plays, nullptr = it can.
  const char* full(int f) const {
    if (int(formation_plays(f).size()) >= kListMost) return "This formation has 36 plays, the most the game can list. Remove one first.";
    int n[2] = {};
    for (int p : listed()) ++n[play_side(p) == kSpecial];
    if (n[0] >= kTableMost || n[0] + n[1] >= int(kMost)) return "This playbook is full. Remove a play you don't need first.";
    return nullptr;
  }
  // A copy of play p at the end of formation f's list; -1 = no room.
  int add_play(int f, int p, bool original = false) {  // original: without what was changed in p
    if (full(f)) return -1;
    const int n = made.empty() ? kNewPlay : made.rbegin()->first + 1;  // the highest number: last in the list
    std::map<int, Made> next = made;
    std::map<int, std::string> called = names;
    auto taken = [&](const std::string& t) {
      for (const auto& e : made)
        if (play_name(e.first) == t) return true;
      return false;
    };
    for (int i = n - kNewPlay + 1; taken("New Play " + std::to_string(i));) called[n] = "New Play " + std::to_string(++i);
    next[n] = {f, base(p)};
    std::map<int, std::uint32_t> at;
    int steps = 0;
    for (int k = 0; k < kPlayers; ++k)
      if (!original && changed(p, k)) steps += int(job(p, k).steps.size());
    if (!room_for(steps) || !place_names(names_with(next, called), at)) return -1;
    made.swap(next);
    names.swap(called);
    for (int k = 0; k < kPlayers; ++k)
      if (!original && changed(p, k)) edits[{n, k}] = job(p, k);
    return n;
  }
  // Every formation keeps three plays, a defence three front and three coverage calls (the play menu shows three).
  bool removable(int f, int p) const {
    int n = 0;
    const bool def = formation_side(f) == kDefense, c = def && coverage(p);
    for (int q : formation_plays(f)) n += !def || coverage(q) == c;
    return n > 3;
  }
  void remove_play(int f, int p) {
    if (!is_new(p)) { removed.insert({f, p}); return; }
    for (int k = 0; k < kPlayers; ++k) edits.erase({p, k});
    names.erase(p);
    made.erase(p);
  }
  bool restore_play(int f, int p) {
    if (int(formation_plays(f).size()) >= kListMost) return false;
    const std::set<int> l = listed();
    if (!l.count(p) && full(f)) return false;
    removed.erase({f, p});
    return true;
  }
  std::vector<int> removed_plays(int f) const {
    std::vector<int> r;
    for (int p : original_plays(f))
      if (removed.count({f, p})) r.push_back(p);
    return r;
  }
  Side play_side(int p) const {
    const std::uint32_t k = (u(play(base(p)) + 4) >> 4) & 15;
    return k == 0 ? kOffense : k == 4 ? kDefense : kSpecial;
  }
  Side formation_side(int f) const {
    int n[3] = {};
    for (int p : formation_plays(f)) ++n[play_side(p)];
    return n[kOffense] > n[kDefense] && n[kOffense] > n[kSpecial] ? kOffense : n[kDefense] > n[kSpecial] ? kDefense : kSpecial;
  }
  // Where the player lines up (look 0) and the two places he goes to in motion (looks 1 and 2; the same as look 0
  // when he has none). The play cards show look 0. The spot's second byte: high half = his partner when mirrored.
  enum { kLineUp, kMotionA, kMotionB, kLooks };
  Spots spots_of(int f, int k) const {
    const auto i = spots.find({f, k});
    return i != spots.end() ? i->second : stored_spots(f, k);
  }
  Vec spot(int f, int k, int look = kLineUp) const {
    const Spots s = spots_of(f, k);
    return {float(s[std::size_t(look)]), float(s[std::size_t(look + 3)])};
  }
  bool has_motion(int f, int k, int look) const {
    const Vec a = spot(f, k), b = spot(f, k, look);
    return std::fabs(a.x - b.x) > kSameSpot || std::fabs(a.y - b.y) > kSameSpot;
  }
  // Moves him: `from` (where he was when the move began) with one place changed. A motion place that was his own
  // spot stays with him; a defender's two other places (the line's and linebackers' shifts) keep their distance.
  void set_spot(int f, int k, int look, Vec to, const Spots& from) {
    Spots s = from;
    const int x = int(std::lround(to.x)), y = int(std::lround(to.y)), dx = x - from[std::size_t(look)], dy = y - from[std::size_t(look + 3)];
    const bool together = formation_side(f) == kDefense;
    for (int l = kMotionA; look == kLineUp && l <= kMotionB; ++l) {
      auto &lx = s[std::size_t(l)], &ly = s[std::size_t(l + 3)];
      if (together || (std::abs(lx - from[0]) <= kSameSpot && std::abs(ly - from[3]) <= kSameSpot))
        lx = std::int16_t(lx + dx), ly = std::int16_t(ly + dy);
    }
    s[std::size_t(look)] = std::int16_t(x), s[std::size_t(look + 3)] = std::int16_t(y);
    if (s == stored_spots(f, k)) spots.erase({f, k});
    else spots[{f, k}] = s;
  }
  void set_spot(int f, int k, int look, Vec to) { set_spot(f, k, look, to, spots_of(f, k)); }
  // The quarterback and the five linemen stay: the snap and the blocking are made for their places.
  bool movable(int f, int k) const { return formation_side(f) == kDefense || (formation_side(f) == kOffense && k > 5); }
  // The nearest place the game's own formations could have: whole feet, on the line or a yard and more behind it.
  Vec fit_spot(int f, Vec p) const {
    const bool def = formation_side(f) == kDefense;
    int x = std::clamp(int(std::lround(p.x / kFoot)), -48, 48), y = int(std::lround(p.y / kFoot));
    y = def ? std::clamp(y, 0, 60) : std::clamp(y, -25, 0);
    if (!def && y > -3) y = y == -2 ? -3 : 0;
    return {float(x) * kFoot, float(y) * kFoot};
  }
  // Nobody else within a yard (players already as close as that in the original formation don't count).
  bool spot_free(int f, int k, Vec p) const {
    for (int o = 0; o < kPlayers; ++o)
      if (const Vec q = spot(f, o); o != k && std::hypot(p.x - q.x, p.y - q.y) < 2.9f * kFoot) return false;
    return true;
  }
  int on_line(int f) const {
    int n = 0;
    for (int k = 0; k < kPlayers; ++k) n += spot(f, k).y > -2 * kFoot;
    return n;
  }
  void reset_spot(int f, int k) { spots.erase({f, k}); }
  bool spot_changed(int f, int k) const { return spots.count({f, k}) != 0; }
  bool formation_changed(int f) const {
    const auto i = spots.lower_bound({f, 0});
    return i != spots.end() && i->first.first == f;
  }
  void reset_formation(int f) { for (int k = 0; k < kPlayers; ++k) reset_spot(f, k); }
  int changed_formations() const {
    std::set<int> s;
    for (const auto& e : spots) s.insert(e.first.first);
    return int(s.size());
  }
  // The receiver button (A B X Y L) of a player, 0 = none.
  char icon(int f, int k) const {
    for (int i = 0; i < 5; ++i)
      if (d_[form(f) + 8 + std::uint32_t(i)] == k) return "ABXYL"[i];
    return 0;
  }

  Job job(int p, int k) const {
    const auto e = edits.find({p, k});
    return e != edits.end() ? e->second : stored(p, k);
  }
  void set(int p, int k, Job j) {
    j.assign = (j.assign & ~15u) | std::uint32_t(j.steps.size());
    if (j == stored(p, k)) edits.erase({p, k});
    else edits[{p, k}] = std::move(j);
  }
  void reset(int p, int k) { edits.erase({p, k}); }
  void reset_play(int p) { for (int k = 0; k < kPlayers; ++k) reset(p, k); names.erase(p); }
  bool changed(int p, int k) const { return edits.count({p, k}) != 0; }
  bool play_changed(int p) const {
    const auto i = edits.lower_bound({p, 0});
    if (renamed(p) || is_new(p)) return true;
    return i != edits.end() && i->first.first == p;
  }
  int changed_plays() const {
    std::set<int> s;
    for (const auto& e : edits) s.insert(e.first.first);
    for (const auto& e : names) s.insert(e.first);
    for (const auto& e : made) s.insert(e.first);
    for (const auto& e : removed) s.insert(e.second);
    return int(s.size());
  }

  // The route legs of a job, when they are the end of it (what the designer edits): first leg's index, or -1.
  static int route_start(const Job& j) {
    std::size_t i = 0;
    while (i < j.steps.size() && j.steps[i].op != kOpRoute) ++i;
    if (i == j.steps.size() || !i) return -1;
    for (std::size_t k = i; k < j.steps.size(); ++k)
      if (j.steps[k].op != kOpRoute) return -1;
    return int(i);
  }
  static std::vector<Step> legs(const Job& j) {
    const int s = route_start(j);
    return s < 0 ? std::vector<Step>() : std::vector<Step>(j.steps.begin() + s, j.steps.end());
  }
  // Every leg of a job, also of the ones the designer leaves alone (block then release, stop and go).
  static std::vector<Step> all_legs(const Job& j) {
    std::vector<Step> r;
    for (const Step& s : j.steps)
      if (s.op == kOpRoute) r.push_back(s);
    return r;
  }
  static void set_legs(Job& j, std::vector<Step> l) {
    const int s = route_start(j);
    if (s < 0 || l.empty()) return;
    const std::uint8_t first = j.steps[std::size_t(s)].flags & 4;
    for (std::size_t i = 0; i < l.size(); ++i)
      l[i].flags = std::uint8_t((l[i].flags & ~6) | (i == 0 ? first : 0) | (i + 1 == l.size() ? 2 : 0));
    j.steps.resize(std::size_t(s));
    j.steps.insert(j.steps.end(), l.begin(), l.end());
  }

  // ---- Runs ----
  static constexpr std::uint32_t kFlagToss = 0x02000000u;
  bool is_run(int p) const {
    if (play_side(p) != kOffense) return false;
    for (int k = 0; k < kPlayers; ++k)
      for (const Step& s : job(p, k).steps)
        if (s.op == kOpTake || s.op == kOpCarry) return true;
    return false;
  }
  // Who runs with the ball, when it is one run and nothing else (no reverse with two carriers, no option), else -1.
  int runner(int p) const {
    const Job q = job(p, 0);
    int at = -1;
    for (int k = 0; k < kPlayers; ++k) {
      const Job j = job(p, k);
      int takes = 0;
      for (const Step& s : j.steps) takes += s.op == kOpTake;
      if (!takes) continue;
      if (at >= 0 || takes > 1 || j.steps.back().op != kOpCarry || j.steps[j.steps.size() - 2].op != kOpTake) return -1;
      at = k;
    }
    if (at < 0) return !q.steps.empty() && q.steps.back().op == kOpCarry ? 0 : -1;
    return at > 0 && !q.steps.empty() && q.steps.back().op == kOpHandoff && handoff_who(q.steps.back()) == at ? at : -1;
  }
  int handoff(int p) const { const Job q = job(p, 0); return q.steps.empty() || q.steps.back().op != kOpHandoff ? -1 : handoff_kind(q.steps.back()); }
  // Can the way he gets the ball, and who gets it, be changed? (Not where the quarterback fakes first or the runner
  // comes in motion.)
  bool handoff_free(int p) const {
    const int r = runner(p);
    if (r <= 0 || !handoff_plain(handoff(p)) || job(p, r).steps.size() != 3) return false;
    for (const Step& s : job(p, 0).steps)
      if (s.op != kOpStance && s.op != kOpTakeSnap && s.op != kOpDrop && s.op != kOpHandoff) return false;
    return true;
  }
  // A back who can be given the ball: in the backfield, near the quarterback.
  bool can_carry(int f, int k) const {
    const Vec s = spot(f, k);
    return k > 5 && s.y <= -11.5f * kFoot && std::fabs(s.x) <= 13.5f * kFoot;
  }
  // The steps a change of the way he gets it needs: with the runner's hole following from his place.
  void set_handoff(int p, int kind) {
    if (!handoff_free(p) || !handoff_plain(kind)) return;
    const int r = runner(p);
    set(p, 0, quarterback(kind, r));
    Job j = job(p, r);
    Step& t = j.steps[j.steps.size() - 2];
    t.v = (t.v & ~0x3F0u) | (kind == kCounter ? 0x10u : 0u);
    set(p, r, j);
  }
  // Another back runs: the two change jobs.
  void set_runner(int f, int p, int k) {
    const int r = runner(p);
    if (!handoff_free(p) || k == r || !can_carry(f, k)) return;
    const Job a = job(p, r), b = job(p, k);
    const int kind = handoff(p);
    set(p, r, b);
    set(p, k, a);
    set(p, 0, quarterback(kind, k));
    if (const Step& c = a.steps.back(); carry_follows(c) == k) set_follow(p, r);  // he followed the one who runs now
  }
  // Where the run goes before he turns upfield.
  Vec carry_place(int f, int p) const {
    const int r = runner(p);
    if (r < 0) return {};
    const Step s = job(p, r).steps.back();
    Vec v = step_place(s);
    const int from = carry_from(s);
    const Vec o = from == 1 ? spot(f, r) : from == 2 ? block_place(f, p, carry_follows(s)) : Vec{};
    return {v.x + o.x, v.y + o.y};
  }
  void set_carry(int p, int feetLeft, int feetUp) {
    const int r = runner(p);
    if (r < 0) return;
    feetLeft = std::clamp(feetLeft, -48, 48);
    Job j = job(p, r);
    Step& s = j.steps.back();
    s.v = std::abs(feetLeft) >= 12 ? 0x020Fu : 0x000Fu;
    set_step_place(s, feetLeft, std::clamp(feetUp, -21, 30));
    set_hole(j, feetLeft);
    set(p, r, j);
  }
  // Behind a team mate's block, wherever that is.
  void set_follow(int p, int k) {
    const int r = runner(p), b = block_index(job(p, k));
    if (r < 0 || b < 0 || k == r) return;
    Job j = job(p, r);
    j.steps.back().v = 0x80408000u | std::uint32_t(b) << 10 | std::uint32_t(k) << 4 | 15u;
    set(p, r, j);
  }
  // The hole goes with the place he runs to; after a block he follows was moved.
  void fit_hole(int f, int p) {
    const int r = runner(p);
    if (r < 0) return;
    Job j = job(p, r);
    set_hole(j, int(std::lround(carry_place(f, p).x / kFoot)));
    set(p, r, j);
  }

  // The block that ends a job in a run (before it: his stance, the snap, another job for when he is in motion), or -1.
  static int block_index(const Job& j) {
    const int n = int(j.steps.size());
    if (n < 2 || j.steps.back().op != kOpBlock) return -1;
    const int before = j.steps[std::size_t(n - 2)].op;
    return before == kOpStance || before == kOpSnap ? n - 1 : -1;
  }
  bool block_free(int p, int k) const {
    const Job j = job(p, k);
    return is_run(p) && block_index(j) >= 0 && block_kind(j.steps.back()) != kOtherBlock;
  }
  Vec block_place(int f, int p, int k) const {
    const Vec at = spot(f, k);
    const Job j = job(p, k);
    if (j.steps.empty() || j.steps.back().op != kOpBlock) return at;
    const Vec v = step_place(j.steps.back());
    return block_from_him(j.steps.back()) ? Vec{at.x + v.x, at.y + v.y} : v;
  }
  void set_block_place(int f, int p, int k, Vec to) {
    if (!block_free(p, k)) return;
    Job j = job(p, k);
    Step& s = j.steps.back();
    const Vec at = block_from_him(s) ? spot(f, k) : Vec{};
    const int x = int(std::lround((to.x - at.x) / kFoot)), y = int(std::lround((to.y - at.y) / kFoot));
    set_step_place(s, x, y);
    if (const int kind = block_kind(s); kind == kDrive || kind == kZoneBlock || kind == kHook) set_block_turn(s, x > 0 ? 0 : x < 0 ? 1 : 2);
    set(p, k, j);
    if (const int r = runner(p); r >= 0 && carry_follows(job(p, r).steps.back()) == k) fit_hole(f, p);
  }
  // `side` + the run goes to the left, - to the right.
  void set_block(int f, int p, int k, int kind, int side) {
    if (!block_free(p, k)) return;
    Job j = job(p, k);
    block_step(j.steps.back(), kind, spot(f, k), side);
    set(p, k, j);
    if (const int r = runner(p); r >= 0 && carry_follows(job(p, r).steps.back()) == k) fit_hole(f, p);
  }
  // Made by add_run: the play it was copied from belongs to another formation, so there is nothing to go back to.
  bool from_nothing(int p) const {
    if (!is_new(p)) return false;
    const std::vector<int> l = original_plays(made.at(p).formation);
    return std::find(l.begin(), l.end(), made.at(p).from) == l.end();
  }
  // The original's job again; the quarterback and the runners of both versions go together.
  void reset_player(int p, int k) {
    auto has_ball = [&](int n) {
      const Job a = job(p, n), b = stored(p, n);
      for (const Job* j : {&a, &b})
        for (const Step& s : j->steps)
          if (s.op == kOpTake || s.op == kOpCarry || s.op == kOpHandoff) return true;
      return false;
    };
    if (!has_ball(k)) { reset(p, k); return; }
    std::vector<int> all;
    for (int n = 0; n < kPlayers; ++n) if (has_ball(n)) all.push_back(n);
    for (int n : all) reset(p, n);
  }
  int run_side(int f, int p) const { return runner(p) >= 0 && carry_place(f, p).x > 0 ? 1 : -1; }

  // A run made from nothing for formation f, at the end of its list: a handoff to the deepest back behind the line's
  // drive blocks. -1 = no room; why_no_run() = the formation has no back for it.
  const char* why_no_run(int f) const {
    if (const char* w = full(f)) return w;
    if (const Vec q = spot(f, 0); q.y < -17 * kFoot || std::fabs(q.x) > 3 * kFoot) return "A run needs a quarterback behind the center.";
    return first_back(f) < 0 ? "Nobody in this formation stands where he could take a handoff." : run_model(f) < 0 ? "This playbook has no run to start from." : nullptr;
  }
  int add_run(int f) {
    if (why_no_run(f)) return -1;
    const int back = first_back(f);
    if (!room_for(40)) return -1;
    const std::map<std::pair<int, int>, Job> was = edits;
    const int p = add_play(f, run_model(f), true);
    if (p < 0) { edits = was; return -1; }
    float tight = 0;
    for (int k = 6; k < kPlayers; ++k)
      if (const Vec s = spot(f, k); tight_end(s) && std::fabs(s.x) > std::fabs(tight)) tight = s.x;
    const int side = tight > 0 ? 1 : -1;
    for (int k = 1; k < kPlayers; ++k) {
      const Vec s = spot(f, k);
      const bool line = k <= 5 || tight_end(s), behind = !line && s.y <= -9 * kFoot && std::fabs(s.x) <= 13.5f * kFoot;
      Job j;
      Step stance, b;
      stance.op = kOpStance; stance.v = k == 3 ? 0x80400201u : 0x80400301u;
      j.assign = k == 3 ? 0x00B16353u : line ? 0x00B140D2u : 0x01B140D2u;
      j.steps = {stance};
      if (k == 3) { Step snap; snap.op = kOpSnap; snap.flags = 4; j.steps.push_back(snap); }
      b.op = kOpBlock; b.flags = k == 3 ? 2 : 6;
      block_step(b, line ? kDrive : behind ? kLead : kDownfield, s, side);
      if (behind) set_step_place(b, side * 6, 3);
      j.steps.push_back(b);
      if (k == back) {
        Step t, c;
        stance.flags = 0x10; t.op = kOpTake; t.flags = 0x14; c.op = kOpCarry; c.flags = 2;
        c.v = 0x000Fu;
        set_step_place(c, side * 6, 0);
        j.assign = 0x00B10113u;
        j.steps = {stance, t, c};
        set_hole(j, side * 6);
      }
      set(p, k, j);
    }
    set(p, 0, quarterback(kHandoff, back));
    return p;
  }

  // A defender's job: its last step's kind (rush, zone, man), 0 = none of its own (the other call's players).
  static int defense_op(const Job& j) {
    const int op = j.steps.empty() ? 0 : j.steps.back().op;
    return op == kOpRush || op == kOpZone || op == kOpMan ? op : 0;
  }
  static void set_rush(Job& j, int lane) {
    const std::uint32_t v = std::uint32_t(std::clamp(lane, 0, 16)) << 27;
    if (defense_op(j) == kOpRush) j.steps.back().v = (j.steps.back().v & 0x07FFFFFFu) | v;
    else replace_defense(j, 0xB11020u, kOpRush, v | 2u);
  }
  static void set_zone(Job& j, int feetLeft, int feetDeep) {
    feetLeft = std::clamp(feetLeft, -48, 48);
    feetDeep = std::clamp(feetDeep, 0, 90);
    const std::uint32_t v = zone_kind(feetLeft, feetDeep).id | (std::uint32_t(feetDeep + 0x40) << 16) | (std::uint32_t(feetLeft + 0x80) << 24);
    if (defense_op(j) == kOpZone) j.steps.back().v = v;
    else replace_defense(j, 0xB102A0u, kOpZone, v);
  }
  // Man to man and nothing else (some calls join it to a zone or to a kick block).
  static bool man_only(const Job& j) { return defense_op(j) == kOpMan && j.steps.size() == 2; }
  static void set_man(Job& j, int who, bool two = false) {
    const std::uint32_t v = std::uint32_t(std::clamp(who, 0, int(kManBest))) << 16 | (two ? 1u << 28 : 0u);
    if (man_only(j)) j.steps.back().v = (j.steps.back().v & 0xEFF0FFFFu) | v;
    else replace_defense(j, 0xB108A0u, kOpMan, v | 0x490u);  // nine feet off, what most of the game's own are
  }

 private:
  std::vector<std::uint8_t> d_;
  static bool tight_end(Vec s) { return s.y > -9 * kFoot && std::fabs(s.x) <= 20 * kFoot; }
  int first_back(int f) const {
    int best = -1;
    for (int k = 6; k < kPlayers; ++k)
      if (can_carry(f, k) && (best < 0 || spot(f, k).y <= spot(f, best).y)) best = k;
    return best;
  }
  // The book's play a made run copies its flags from, one of another formation's (see from_nothing); an inside run,
  // fit for the computer's coaches. Every job is replaced.
  int run_model(int f) const {
    int any = -1;
    const std::vector<int> own = original_plays(f);
    for (int p = 0; p < plays(); ++p) {
      if (std::find(own.begin(), own.end(), p) != own.end()) continue;
      const std::uint32_t fl = u(play(p) + 4);
      if (fl == 0x840E) return p;
      if (any < 0 && (fl & 0xFFFFF0FFu) == 0x800E) any = p;
    }
    return any;
  }
  static Job quarterback(int kind, int who) {
    Step stance, take, drop, give;
    stance.op = kOpStance; stance.flags = 0x10; stance.v = 0x80400401u;
    take.op = kOpTakeSnap; take.flags = 0x10;
    drop.op = kOpDrop; drop.flags = 0x14; drop.v = 0x80310000u;  // back to 15 feet, looking for a pass
    give.op = kOpHandoff; give.flags = kind == kDraw ? 0x12 : 0x16; give.v = std::uint32_t(kind) << 4 | std::uint32_t(who);
    Job j;
    j.assign = 0x00B12910u;
    j.steps = {stance, take};
    if (kind == kDraw) j.steps.push_back(drop);
    j.steps.push_back(give);
    return j;
  }
  static void set_hole(Job& j, int feetLeft) {
    if (j.steps.size() < 2) return;
    Step& t = j.steps[j.steps.size() - 2];
    if (t.op == kOpTake) t.v = (t.v & 0x3F0u) | std::uint32_t(run_hole(feetLeft)) << 28 | (feetLeft > 0 ? 1u : 0u);
  }
  static void block_step(Step& s, int kind, Vec at, int side) {
    const int x = int(std::lround(at.x / kFoot));
    const std::uint32_t turn = side > 0 ? 0u : 1u << 14;
    switch (kind) {
      case kDrive: s.v = 0x0020u | turn; set_step_place(s, 0, 3); break;
      case kZoneBlock: s.v = 0x003Cu | turn; set_step_place(s, side * 3, 3); break;
      case kHook: s.v = 0x0025u | turn; set_step_place(s, side * 3, 3); break;
      case kPull: s.v = 0x800Cu; set_step_place(s, side * (std::abs(x) >= 12 ? std::abs(x) + 6 : 18), 3); break;
      case kLead: s.v = 0x800Eu; set_step_place(s, side * 12, 3); break;
      case kDownfield: s.v = 0x802Du; set_step_place(s, 0, 15); break;
      default: break;
    }
  }
  static constexpr float kSameSpot = 8;  // centimetres; the game's own copies differ by up to 6

  int list(int f, int j) const { return d_[0x247C + 80 * std::size_t(f) + 2 * std::size_t(j)] | (d_[0x247D + 80 * std::size_t(f) + 2 * std::size_t(j)] << 8); }
  std::set<int> listed() const {
    std::set<int> r;
    for (int f = 0; f < formations(); ++f)
      for (int p : formation_plays(f)) r.insert(p);
    return r;
  }
  std::map<int, std::string> names_with(const std::map<int, Made>& m, std::map<int, std::string> n) const {
    for (const auto& e : m) n.insert({e.first, stored_name(e.first)});
    return n;
  }
  // The file's play table, formation lists and default audibles. With nothing added or removed: the original's.
  // Otherwise offence and defence come first, new plays after them, special teams last (their order among
  // themselves stays), and a play that is in no list any more leaves the table: the computer coaches pick from it.
  bool build_table(std::vector<std::uint8_t>& b, std::vector<int>& order) const {
    if (made.empty() && removed.empty()) {
      for (int p = 0; p < plays(); ++p) order.push_back(p);
      return true;
    }
    for (int pass = 0; pass < 2; ++pass)
      for (int p : listed())
        if ((play_side(p) == kSpecial) == (pass == 1)) order.push_back(p);
    if (order.size() > kMost) return false;
    const std::uint32_t table = play(0);
    std::memset(&b[table], 0, 96 * kMost);
    std::map<int, int> place;
    for (std::size_t i = 0; i < order.size(); ++i) {
      const std::uint32_t from = play(base(order[i])), to = table + 96 * std::uint32_t(i);
      place[order[i]] = int(i);
      std::memcpy(&b[to], &d_[from], 96);
      auto moved = [&](std::uint32_t o) {  // a pointer counts from its own place
        std::uint32_t w = u(from + o);
        if (w) w += from - to, std::memcpy(&b[to + o], &w, 4);
      };
      moved(0);
      for (std::uint32_t k = 0; k < kPlayers; ++k) moved(12 + 8 * k);
    }
    const std::uint32_t count = std::uint32_t(order.size());
    std::memcpy(&b[0x58], &count, 4);
    for (int f = 0; f < formations(); ++f) {
      const std::vector<int> was = original_plays(f), now = formation_plays(f);
      if (now.size() > std::size_t(kListMost)) return false;
      std::map<int, int> audible;  // the first three plays' quick calls, 3 = none
      for (std::size_t j = 0; j < was.size(); ++j) audible[was[j]] = list(f, int(j)) >> 9 & 3;
      auto kind = [&](int p) { return u(play(base(p)) + 4) & 0x800000u; };
      for (int p : was)
        if (audible[p] != 3 && removed.count({f, p}))
          for (int q : now)
            if (!audible.count(q) || audible[q] == 3)
              if (kind(q) == kind(p)) { audible[q] = audible[p]; break; }
      for (int j = 0; j < kListMost; ++j) {
        std::uint16_t w = std::uint16_t(list(f, std::min<int>(j, kListMost - 1)) | 0x1FF);
        if (std::size_t(j) < now.size()) {
          const auto a = audible.find(now[std::size_t(j)]);
          w = std::uint16_t(0x8000 | (a == audible.end() ? 3 : a->second) << 9 | place[now[std::size_t(j)]]);
        } else if (std::size_t(j) < was.size()) w = 0x7FF | 0x8000;
        std::memcpy(&b[0x247C + 80 * std::size_t(f) + 2 * std::size_t(j)], &w, 2);
      }
      for (std::uint32_t i = 0; i < 10; ++i) {  // 0x6C: ten default audibles {formation, place in its list}
        const std::uint32_t o = 0x6C + 2 * i;
        if (d_[o] != f || d_[o + 1] >= was.size()) continue;
        const int p = was[d_[o + 1]];
        auto at = std::find(now.begin(), now.end(), p);
        if (at == now.end()) at = std::find_if(now.begin(), now.end(), [&](int q) { return kind(q) == kind(p); });
        b[o + 1] = std::uint8_t(at == now.end() ? 0 : at - now.begin());
      }
    }
    return true;
  }

  std::uint32_t spot_at(int f, int k) const { return form(f) + 28 + 14 * std::uint32_t(k); }
  Spots stored_spots(int f, int k) const {
    Spots s;
    std::memcpy(s.data(), &d_[spot_at(f, k)], sizeof s);
    return s;
  }

  // Where the new names go: the renamed plays' old places and the free end of the file, the longest name first.
  bool place_names(const std::map<int, std::string>& want, std::map<int, std::uint32_t>& at) const {
    at.clear();
    if (want.empty()) return true;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> room;  // from, to
    for (const auto& e : want) {
      if (e.first >= kNewPlay) continue;
      const std::uint32_t o = ptr(play(e.first));
      room.push_back({o, o + std::uint32_t(stored_name(e.first).size()) * 2 + 2});
    }
    std::uint32_t end = kBookBytes;
    while (end > ptr(0x50) && !d_[end - 1]) --end;
    end = (end + 1) / 2 * 2 + 2;  // the last name's own end mark
    if (end < kBookBytes) room.push_back({end, kBookBytes});
    std::sort(room.begin(), room.end());
    std::vector<std::pair<std::uint32_t, std::uint32_t>> gaps;
    for (const auto& r : room)
      if (!gaps.empty() && r.first <= gaps.back().second) gaps.back().second = std::max(gaps.back().second, r.second);
      else gaps.push_back(r);
    std::vector<int> order;
    for (const auto& e : want) order.push_back(e.first);
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return want.at(a).size() > want.at(b).size(); });
    for (int p : order) {
      const std::uint32_t n = std::uint32_t(want.at(p).size()) * 2 + 2;
      const auto g = std::find_if(gaps.begin(), gaps.end(), [&](const auto& r) { return r.second - r.first >= n; });
      if (g == gaps.end()) return false;
      at[p] = g->first;
      g->first += n;
    }
    return true;
  }
  static void replace_defense(Job& j, std::uint32_t assign, std::uint8_t op, std::uint32_t v) {
    Step stance, s;
    stance.op = kOpStance2; stance.v = 0x80400000u;  // at his own spot
    s.op = op; s.flags = 6; s.v = v;
    j.assign = (j.assign & 0xFF000000u) | assign;
    j.steps = {stance, s};
  }
  bool adopt(std::vector<std::uint8_t>& b) {
    if (b.size() != kBookBytes || std::memcmp(b.data(), "PLAY\x90\x33\x01\x00\x90\x33\x01\x00", 12)) return false;
    d_.swap(b);
    return sane();
  }
  bool sane() const {
    if (u(0x54) > 50 || u(0x58) > 270) return false;
    const std::uint32_t p = ptr(0x80), s = ptr(0x88), t = ptr(0x50);
    if (p >= kBookBytes || s >= kBookBytes || t > kBookBytes || t < s || p + u(0x58) * 96 > kBookBytes) return false;
    if (s + u(0x60) * 8 > t) return false;
    for (int i = 0; i < plays(); ++i)
      if (const std::uint32_t o = ptr(play(i)); o < t || o + 2 > kBookBytes) return false;
    for (int i = 0; i < plays(); ++i)
      for (int k = 0; k < kPlayers; ++k) {
        const std::uint32_t o = slot(i, k), n = u(o) & 15, at = ptr(o + 4);
        if (n && (at < s || at + n * 8 > t)) return false;
      }
    return true;
  }
  std::uint32_t u(std::uint32_t o) const { std::uint32_t v = 0; if (o + 4 <= kBookBytes) std::memcpy(&v, &d_[o], 4); return v; }
  int s16(std::uint32_t o) const { return std::int16_t(d_[o] | (d_[o + 1] << 8)); }
  std::uint32_t ptr(std::uint32_t o) const { return o + u(o) - 1; }
  std::uint32_t form(int f) const { return 0x154 + 180 * std::uint32_t(f); }
  std::uint32_t play(int p) const { return ptr(0x80) + 96 * std::uint32_t(p); }
  std::uint32_t slot(int p, int k) const { return play(p) + 8 + 8 * std::uint32_t(k); }
  Job stored(int p, int k) const {
    Job j;
    const std::uint32_t o = slot(base(p), k), n = u(o) & 15;
    j.assign = u(o);
    j.steps.resize(n);
    if (n) std::memcpy(j.steps.data(), &d_[ptr(o + 4)], n * 8);
    return j;
  }
  std::string text(std::uint32_t o) const {
    std::string r;
    for (; o + 2 <= kBookBytes && (d_[o] | d_[o + 1]); o += 2) r += d_[o + 1] == 0 && d_[o] < 128 ? char(d_[o]) : '?';
    return r;
  }
};

}  // namespace plays
