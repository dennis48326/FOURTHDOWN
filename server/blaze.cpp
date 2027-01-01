// See blaze.hpp.
#include "blaze.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <sstream>

// ---- The messages --------------------------------------------------------------------------------------------

namespace {

constexpr size_t kMost = 1 << 20;                      // bytes of a message from a game

struct Bytes {
  const std::string& b;
  size_t at = 0;
  bool ok = true;
  bool more() const { return at < b.size(); }
  uint8_t byte() { if (at >= b.size()) { ok = false; return 0; } return uint8_t(b[at++]); }
  uint8_t peek() const { return at < b.size() ? uint8_t(b[at]) : 0; }
  std::string take(uint64_t n) { if (n > b.size() - at) { ok = false; at = b.size(); return {}; } at += size_t(n); return b.substr(at - size_t(n), size_t(n)); }
  int64_t integer() {                                  // 6 bits and the sign, then 7 at a time
    const uint8_t first = byte();
    uint64_t v = first & 0x3F;
    int shift = 6;
    for (uint8_t c = first; c & 0x80 && ok;) { c = byte(); if (shift < 64) v |= uint64_t(c & 0x7F) << shift; shift += 7; }
    return first & 0x40 ? -int64_t(v) : int64_t(v);
  }
  std::string text() {
    std::string s = take(uint64_t(std::max<int64_t>(0, integer())));
    if (!s.empty() && !s.back()) s.pop_back();
    return s;
  }
};

std::string tag_of(uint32_t t) {
  std::string s;
  for (int k = 18; k >= 0; k -= 6) if (const int c = t >> k & 63) s += char(c + 32);
  return s;
}

void read_value(Bytes& r, Field& f, int kind, int depth);
void read_fields(Bytes& r, Field& f, int depth);
// A list of addresses. Each is a union, but says that it is a struct, and has the number of its kind in front of its fields.
void read_addresses(Bytes& r, Field& f, int depth) {
  f.kind = Field::List;
  f.n = r.byte();
  const int64_t count = r.integer();
  for (int64_t i = 0; i < count && r.ok; ++i) {
    Field one;
    one.kind = Field::Union;
    one.n = r.byte();
    one.in.emplace_back("VALU", Field{});
    read_fields(r, one.in.back().second, depth + 1);
    f.in.emplace_back("", std::move(one));
  }
}
void read_fields(Bytes& r, Field& f, int depth) {      // up to the 0 at the end, or the end of the message
  f.kind = Field::Struct;
  while (r.ok && r.more()) {
    if (!r.peek()) { r.byte(); return; }
    uint32_t t = r.byte();
    t = t << 8 | r.byte();
    t = t << 8 | r.byte();
    const int kind = r.byte();
    f.in.emplace_back(tag_of(t), Field{});
    if (kind == Field::List && tag_of(t) == "HNET") read_addresses(r, f.in.back().second, depth + 1);
    else read_value(r, f.in.back().second, kind, depth + 1);
  }
}
void read_value(Bytes& r, Field& f, int kind, int depth) {
  if (depth > 20) { r.ok = false; return; }
  f.kind = Field::Kind(kind);
  switch (kind) {
    case Field::Number: f.n = r.integer(); break;
    case Field::Text: f.s = r.text(); break;
    case Field::Blob: f.s = r.take(uint64_t(std::max<int64_t>(0, r.integer()))); break;
    case Field::Struct: read_fields(r, f, depth); break;
    case Field::List: {
      f.n = r.byte();
      const int64_t count = r.integer();
      for (int64_t i = 0; i < count && r.ok; ++i) { f.in.emplace_back("", Field{}); read_value(r, f.in.back().second, int(f.n), depth + 1); }
      break;
    }
    case Field::Map: {
      f.more[0] = r.byte();
      f.n = r.byte();
      const int64_t count = r.integer();
      for (int64_t i = 0; i < count && r.ok; ++i) {
        Field k;
        read_value(r, k, int(f.more[0]), depth + 1);
        f.in.emplace_back(k.kind == Field::Text ? k.s : std::to_string(k.n), Field{});
        read_value(r, f.in.back().second, int(f.n), depth + 1);
      }
      break;
    }
    case Field::Union:
      f.n = r.byte();
      if (f.n != 0x7F) {
        uint32_t t = r.byte();
        t = t << 8 | r.byte();
        t = t << 8 | r.byte();
        const int k = r.byte();
        f.in.emplace_back(tag_of(t), Field{});
        read_value(r, f.in.back().second, k, depth + 1);
      }
      break;
    case Field::Generic:                               // a structure of any kind: whether there is one, the number of its kind, its fields
      if (r.byte()) { f.n = r.integer(); read_fields(r, f, depth); f.kind = Field::Generic; }
      break;
    case Field::Type: f.more[0] = r.integer(); f.n = r.integer(); break;
    case Field::Id: f.more[0] = r.integer(); f.more[1] = r.integer(); f.n = r.integer(); break;
    case Field::Real: {
      const std::string b = r.take(4);
      uint32_t v = 0;
      for (char c : b) v = v << 8 | uint8_t(c);
      float x;
      std::memcpy(&x, &v, 4);
      f.real = x;
      break;
    }
    default: r.ok = false;
  }
}

}  // namespace

bool tdf_read(const std::string& from, Field& to) {
  Bytes r{from};
  read_fields(r, to, 0);
  return r.ok;
}

const Field& Field::operator[](const std::string& path) const {
  static const Field none;
  const Field* f = this;
  for (size_t at = 0; at <= path.size();) {
    const size_t dot = std::min(path.find('.', at), path.size());
    const std::string one = path.substr(at, dot - at);
    const auto i = std::find_if(f->in.begin(), f->in.end(), [&](const auto& x) { return x.first == one; });
    if (i == f->in.end()) return none;
    f = &i->second;
    at = dot + 1;
  }
  return *f;
}

std::string Field::words(int depth) const {
  char t[96];
  std::string s;
  switch (kind) {
    case Number: return std::to_string(n);
    case Text: return "\"" + (this->s.size() > 300 ? this->s.substr(0, 300) + "..." : this->s) + "\"";
    case Blob: std::snprintf(t, sizeof t, "<%zu bytes>", this->s.size()); return t;
    case Type: std::snprintf(t, sizeof t, "%lld/%lld", (long long)more[0], (long long)n); return t;
    case Id: std::snprintf(t, sizeof t, "%lld/%lld/%lld", (long long)more[0], (long long)more[1], (long long)n); return t;
    case Real: std::snprintf(t, sizeof t, "%g", real); return t;
    case Struct: case List: case Map: case Union: case Generic:
      s = kind == List ? "[" : kind == Union ? "(" + std::to_string(n) + ")" : kind == Generic ? "<" + std::to_string(n) + ">{" : "{";
      for (const auto& [k, v] : in) { if (s.size() > 1) s += " "; if (!k.empty()) s += k + "="; s += v.words(depth + 1); }
      return s + (kind == List ? "]" : kind == Union ? "" : "}");
    default: return "?";
  }
}

bool name_before(const std::string& a, const std::string& b) {
  return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end(), [](unsigned char x, unsigned char y) { return std::tolower(x) < std::tolower(y); });
}

Tdf& Tdf::head(const char* tag, int kind) {
  uint32_t t = 0;
  for (int i = 0; i < 4; ++i) t = t << 6 | uint32_t(*tag ? (*tag++ - 32) & 63 : 0);
  b += char(t >> 16);
  b += char(t >> 8);
  b += char(t);
  b += char(kind);
  return *this;
}
Tdf& Tdf::integer(int64_t v) {
  uint64_t u = v < 0 ? 0 - uint64_t(v) : uint64_t(v);
  uint8_t c = uint8_t(u & 0x3F) | (v < 0 ? 0x40 : 0);
  u >>= 6;
  if (u) c |= 0x80;
  b += char(c);
  while (u) { c = u & 0x7F; u >>= 7; if (u) c |= 0x80; b += char(c); }
  return *this;
}
Tdf& Tdf::text(const std::string& v) { integer(int64_t(v.size()) + 1); b += v; b += '\0'; return *this; }
Tdf& Tdf::num(const char* tag, int64_t v) { return head(tag, Field::Number).integer(v); }
Tdf& Tdf::str(const char* tag, const std::string& v) { return head(tag, Field::Text).text(v); }
Tdf& Tdf::texts(const char* tag, const std::map<std::string, std::string>& v) {
  if (v.empty()) return *this;
  head(tag, Field::Map);
  b += char(Field::Text);
  b += char(Field::Text);
  integer(int64_t(v.size()));
  std::vector<std::pair<std::string, std::string>> all(v.begin(), v.end());
  std::sort(all.begin(), all.end(), [](const auto& x, const auto& y) { return name_before(x.first, y.first); });
  for (const auto& [k, x] : all) text(k).text(x);
  return *this;
}
Tdf& Tdf::numbers(const char* tag, const std::vector<int64_t>& v) {
  if (v.empty()) return *this;
  head(tag, Field::List);
  b += char(Field::Number);
  integer(int64_t(v.size()));
  for (int64_t x : v) integer(x);
  return *this;
}
Tdf& Tdf::words(const char* tag, const std::vector<std::string>& v) {
  if (v.empty()) return *this;
  head(tag, Field::List);
  b += char(Field::Text);
  integer(int64_t(v.size()));
  for (const std::string& x : v) text(x);
  return *this;
}
Tdf& Tdf::list(const char* tag, const std::vector<Tdf>& v) {
  if (v.empty()) return *this;
  head(tag, Field::List);
  b += char(Field::Struct);
  integer(int64_t(v.size()));
  for (const Tdf& x : v) { b += x.b; b += '\0'; }
  return *this;
}
Tdf& Tdf::map(const char* tag, const std::vector<std::pair<std::string, Tdf>>& v) {
  if (v.empty()) return *this;
  head(tag, Field::Map);
  b += char(Field::Text);
  b += char(Field::Struct);
  integer(int64_t(v.size()));
  auto all = v;
  std::sort(all.begin(), all.end(), [](const auto& x, const auto& y) { return name_before(x.first, y.first); });
  for (const auto& [k, x] : all) { text(k); b += x.b; b += '\0'; }
  return *this;
}
Tdf& Tdf::map(const char* tag, const std::map<int64_t, int64_t>& v) {
  if (v.empty()) return *this;
  head(tag, Field::Map);
  b += char(Field::Number);
  b += char(Field::Number);
  integer(int64_t(v.size()));
  for (const auto& [k, x] : v) { integer(k); integer(x); }
  return *this;
}

Tdf& Tdf::field(const char* tag, const Field& v) {
  if (v.kind == Field::Nothing) return *this;
  head(tag, v.kind);
  if (v.kind != Field::List || std::strcmp(tag, "HNET")) return value(v);
  b += char(Field::Struct);                            // (addresses: as in read_addresses)
  integer(int64_t(v.in.size()));
  for (const auto& [k, x] : v.in) {
    b += char(x.n);
    if (!x.in.empty()) value(x.in[0].second);          // (its 0 at the end too)
    else b += '\0';
  }
  return *this;
}
Tdf& Tdf::value(const Field& v) {
  const auto inside = [&] { for (const auto& [k, x] : v.in) field(k.c_str(), x); };
  switch (v.kind) {
    case Field::Number: integer(v.n); break;
    case Field::Text: text(v.s); break;
    case Field::Blob: integer(int64_t(v.s.size())); b += v.s; break;
    case Field::Struct: inside(); b += '\0'; break;
    case Field::List: case Field::Map:
      if (v.kind == Field::Map) b += char(v.more[0]);
      b += char(v.n);
      integer(int64_t(v.in.size()));
      for (const auto& [k, x] : v.in) {
        if (v.kind == Field::Map) { if (v.more[0] == Field::Text) text(k); else integer(std::strtoll(k.c_str(), nullptr, 10)); }
        value(x);
      }
      break;
    case Field::Union: b += char(v.n); if (v.n != 0x7F) inside(); break;
    case Field::Type: integer(v.more[0]); integer(v.n); break;
    case Field::Id: integer(v.more[0]); integer(v.more[1]); integer(v.n); break;
    case Field::Real: { const float x = float(v.real); uint32_t u; std::memcpy(&u, &x, 4); for (int k = 24; k >= 0; k -= 8) b += char(u >> k); break; }
    default: break;
  }
  return *this;
}

// ---- The connection ------------------------------------------------------------------------------------------
// A message: its size, which part of the server, which command, an error (2 bytes each); what it is (0 question, 1 answer,
// 2 news, 3 answer with an error; 4 bits), and the question's number; then the fields. Highest byte first.

namespace {
enum { kAnswer = 1, kNews = 2, kError = 3 };
enum { kAuthentication = 1, kGames = 4, kRooms = 21, kRedirector = 5, kStats = 7, kUtil = 9, kCensus = 10, kReports2010 = 12, kMessaging = 15, kReports = 28, kOptions = 2249, kTicker = 2262, kOnlinePass = 2268, kUserSessions = 0x7802 };
constexpr uint16_t kNoSuchCommand = 0x4003;
constexpr uint32_t kXbox = 4;                          // the kind of computer
}

void Blaze::in(const void* data, size_t n) {
  buffer_.append(static_cast<const char*>(data), n);
  while (!over && buffer_.size() >= 12) {
    const auto two = [&](size_t i) { return uint32_t(uint8_t(buffer_[i])) << 8 | uint8_t(buffer_[i + 1]); };
    size_t size = two(0), head = 12;
    Ask a{uint16_t(two(2)), uint16_t(two(4)), two(8) << 16 | two(10), {}};
    if (a.number & 0x00100000) {                       // a long one: two more bytes of its size
      if (buffer_.size() < 14) return;
      size |= size_t(two(12)) << 16;
      head = 14;
    }
    if (size > kMost) { over = true; return; }
    if (buffer_.size() < head + size) return;
    const std::string body = buffer_.substr(head, size);
    buffer_.erase(0, head + size);
    if (a.number >> 28) continue;                      // not a question
    if (!tdf_read(body, a.q)) {
      std::string hex;
      for (size_t i = 0; i < std::min<size_t>(body.size(), 1200); ++i) { char b[4]; std::snprintf(b, sizeof b, "%02x", uint8_t(body[i])); hex += b; }
      host_.note("cannot be read: " + std::to_string(a.component) + "/" + std::to_string(a.command) + ", as far as " + a.q.words() + ": " + hex);
      answer(a, {}, 1);
      continue;
    }
    host_.note("asks " + std::to_string(a.component) + "/" + std::to_string(a.command) + " " + a.q.words());
    handle(a);
  }
}
void Blaze::frame(uint16_t component, uint16_t command, uint16_t error, uint32_t what, const std::string& body) {
  const auto two = [&](uint32_t v) { out += char(v >> 8); out += char(v); };
  const bool big = body.size() > 0xFFFF;
  if (big) what |= 0x00100000;
  two(uint32_t(body.size() & 0xFFFF));
  two(component);
  two(command);
  two(error);
  two(what >> 16);
  two(what & 0xFFFF);
  if (big) two(uint32_t(body.size() >> 16));
  out += body;
}
void Blaze::answer(const Ask& a, const Tdf& t, uint16_t error) {
  frame(a.component, a.command, error, (a.number & 0x0FEFFFFF) | uint32_t(error ? kError : kAnswer) << 28, t.b);
}
void Blaze::tell(uint16_t component, uint16_t command, const Tdf& t) { frame(component, command, 0, uint32_t(kNews) << 28, t.b); }

void Blaze::handle(const Ask& a) {
  switch (a.component) {
    case kRedirector: return redirector(a);
    case kUtil: return util(a);
    case kAuthentication: return authentication(a);
    case kUserSessions: return user_sessions(a);
    case kOptions: return options(a);
    case kGames: return games(a);
    case kRooms: return rooms(a);
    case kTicker: return a.command == 2 ? answer(a, Tdf().num("MSGS", 0)) : a.command == 3 ? answer(a, {}) : unknown(a);
    case kOnlinePass: return a.command == 3 ? answer(a, {}) : unknown(a);
    case kStats: return stats(a);
    case kReports: case kReports2010: return reports(a);
    case kMessaging: return letters(a);
    case kCensus:                                      // the counts in the menus: 1 he wants them, 2 no more
      if (a.command != 1 && a.command != 2) return unknown(a);
      counts_ = in_ && a.command == 1;
      counted_ = 0;
      count_.clear();
      return answer(a, {});
    default: return unknown(a);
  }
}
// What there is no answer for here: that is what the game is told. (Not an empty answer: the game reads on in some of those as if
// something were in them, and stops.)
void Blaze::unknown(const Ask& a) {
  host_.note("  (no answer to that here)");
  answer(a, {}, kNoSuchCommand);
}

// Where the server is. The name does not matter: every connection of the game comes here.
void Blaze::redirector(const Ask& a) {
  if (a.command != 1) return unknown(a);
  Tdf t;
  t.one_of("ADDR", 0, "VALU").str("HOST", "blaze.ea.com").num("IP", 0).num("PORT", 10041).close();
  answer(a, t.num("SECU", 0).num("XDNS", 0));
}

// What a player may set for playing online. The game shows them, but which there are the server says: ea.txt has them as
// "[options <group>]" and "<name> = <what it is at first>", and "[views <group>]" with "<page> = <names>". It reads some of them without looking whether they are there.
void Blaze::options(const Ask& a) {
  std::vector<Tdf> all, texts, groups;
  for (const auto& [section, its] : host_.config()) {
    if (section.compare(0, 8, "options ")) continue;
    const std::string group = section.substr(8);
    std::vector<std::string> names;
    for (const auto& [name, first] : its) {
      names.push_back(name);
      if (first.size() > 1 && first.front() == '"' && first.back() == '"')      // (a text)
        texts.push_back(Tdf().str("DEF", first.substr(1, first.size() - 2)).str("HLAB", "").str("ID", name).str("LABL", name));
      else all.push_back(Tdf().num("DEF", std::atoi(first.c_str())).str("HLAB", "").str("ID", name).str("LABL", name));
    }
    std::vector<Tdf> views;                            // the pages with some of them
    if (const auto v = host_.config().find("views " + group); v != host_.config().end())
      for (const auto& [view, has] : v->second) {
        std::vector<Tdf> its_own;
        std::istringstream words(has);
        for (std::string one; words >> one;) its_own.push_back(Tdf().str("DEFS", "").str("HLAB", "").str("ID", one).str("VAL", ""));
        views.push_back(Tdf().str("ID", view).list("LVDS", its_own));
      }
    groups.push_back(Tdf().str("ID", group).words("LSET", names).list("LVWS", views));
  }
  if (a.command == 1) return answer(a, Tdf().list("LSIN", all).list("LSST", texts));
  if (a.command == 2) return answer(a, Tdf().list("LGRP", groups));
  unknown(a);
}

void Blaze::util(const Ask& a) {
  const int64_t now = int64_t(std::time(nullptr));
  Tdf t;
  switch (a.command) {
    case 1: {                                          // settings of one kind
      const auto& all = host_.config();
      const auto i = all.find(a.q["CFID"].s);
      if (i != all.end()) t.texts("CONF", i->second);
      else host_.note("  (no settings of that name)");
      return answer(a, t);
    }
    case 2: return answer(a, t.num("STIM", now));      // are you there?
    case 4: {                                          // texts by name, for what the game itself has no words for: [texts] in ea.txt
      static const Kept none;
      const auto& all = host_.config();
      const auto i = all.find("texts");
      const Kept& ours = i == all.end() ? none : i->second;
      std::map<std::string, std::string> found;
      for (const auto& [_, name] : a.q["LSID"].in) {
        const auto k = ours.find(name.s);
        if (k == ours.end()) host_.note("  (no text " + name.s + ")");
        found[name.s] = k == ours.end() ? "" : k->second;
      }
      return answer(a, t.texts("SMAP", found));
    }
    case 7: {                                          // hello
      const auto& all = host_.config();
      const auto i = all.find("BLAZE");
      static const Kept usual = {{"connIdleTimeout", "90s"}, {"defaultRequestTimeout", "60s"}, {"pingPeriod", "20s"},
                                 {"voipHeadsetUpdateRate", "1000"}, {"xlspConnectionIdleTimeout", "300"}};
      const std::string service = a.q["CDAT.SVCN"].s;
      t.num("ANON", 0).str("ASRC", "300294").numbers("CIDS", {1, 4, 7, 9, 10, 11, 15, 21, 25, 28, 0x7800, 0x7802, 0x7803});
      t.open("CONF").texts("CONF", i == all.end() ? usual : i->second).close();
      t.str("INST", service).num("MINR", 0).str("NASP", "cem_ea_id").str("PILD", "").str("PLAT", "xbox");
      t.open("QOSS").open("BWPS").str("PSA", "").num("PSP", 0).str("SNA", "").close().num("LNP", 0).num("SVID", 0x45410805).close();
      return answer(a, t.str("RSRC", "300294").str("SVER", "Blaze 3.19.08.0"));
    }
    case 8:                                            // signed in: where the rest is. Nothing of it is here
      t.open("PSS").str("ADRS", "").num("PORT", 0).close();
      t.open("TELE").str("ADRS", "").num("ANON", 0).str("DISA", "").str("FILT", "").num("LOC", 0).str("NOOK", "").num("PORT", 0).num("SDLY", 15000);
      t.str("SESS", "").str("SKEY", "").num("SPCT", 0).close();
      t.open("TICK").str("ADRS", "").num("PORT", 0).str("SKEY", "").close();
      return answer(a, t.open("UROP").num("TMOP", 0).num("UID", int64_t(xuid_)).close());
    case 10: {                                         // what the game has kept here
      const Kept& k = host_.kept(xuid_);
      const auto i = k.find("set." + a.q["KEY"].s);
      std::string his = i == k.end() ? "" : i->second;
      if (i == k.end())                                // [new player] in ea.txt: what it finds before it has kept any
        if (const auto n = host_.config().find("new player"); n != host_.config().end())
          if (const auto v = n->second.find(a.q["KEY"].s); v != n->second.end()) his = v->second;
      return answer(a, t.str("DATA", his).str("KEY", a.q["KEY"].s));
    }
    case 11: {
      Kept& k = host_.kept(xuid_);
      const std::string key = "set." + a.q["KEY"].s;
      if (key.size() < 100 && a.q["DATA"].s.size() <= 4000 && (k.count(key) || k.size() < 200)) { k[key] = a.q["DATA"].s; host_.changed(xuid_); }
      return answer(a, t);
    }
    case 12: {
      std::map<std::string, std::string> all;
      for (const auto& [k, v] : host_.kept(xuid_)) if (!k.compare(0, 4, "set.")) all[k.substr(4)] = v;
      return answer(a, t.texts("SMAP", all));
    }
    default: return unknown(a);
  }
}

// He is who Xbox Live says, and that is us.
Tdf Blaze::session() const {
  const int64_t now = int64_t(std::time(nullptr)), me = int64_t(xuid_);
  Tdf t;
  t.num("BUID", me).num("FRST", 0).str("KEY", "0").num("LLOG", now).str("MAIL", "");
  t.open("PDTL").str("DSNM", name_).num("LAST", now).num("PID", me).num("PLAT", kXbox).num("STAS", 2).num("XREF", me).close();
  return t.num("UID", me);
}
Tdf Blaze::extended() const {
  Tdf t;
  if (address_["ADDR"].kind == Field::Union) t.field("ADDR", address_["ADDR"]);
  else t.none_of("ADDR");
  t.str("BPS", "").str("CTY", "").map("DMAP", card()).num("HWFG", 0);
  if (address_["NQOS"].kind == Field::Struct) t.field("QDAT", address_["NQOS"]);
  else t.open("QDAT").num("DBPS", 0).num("NATT", 0).num("UBPS", 0).close();
  return t.num("UATT", 0);
}
void Blaze::authentication(const Ask& a) {
  const int64_t me = int64_t(xuid_), now = int64_t(std::time(nullptr));
  Tdf t;
  switch (a.command) {
    case 170: {
      in_ = true;                                      // the sign-in of an Xbox 360
      if (Blaze*& him = host_.world().here[xuid_]; him != this) { if (him) him->leave(); host_.world().here[xuid_] = this; }
      t.num("AGUP", 0).num("ANON", 0).num("NTOS", 0).open("SESS");
      t.b += session().b;
      answer(a, t.close().num("SPAM", 0).num("UNDR", 0));
      Tdf added, in;
      added.open("DATA");
      added.b += extended().b;
      added.close().open("USER").num("AID", me).num("ALOC", 0x656E5553).num("EXID", me).num("ID", me).str("NAME", name_).num("ORIG", 0).close();
      tell(kUserSessions, 2, added);
      in.num("ALOC", 0x656E5553).num("BUID", me).str("DSNM", name_).num("FRST", 0).str("KEY", "0").num("LAST", now).num("LLOG", now);
      in.str("MAIL", "").num("PID", me).num("PLAT", kXbox).num("UID", me).num("XREF", me);
      tell(kUserSessions, 8, in);
      return tell_extended();
    }
    case 30:                                           // his account with EA
      return answer(a, t.str("ASRC", "300294").str("CO", "US").str("DOB", "1980-01-01").str("LN", "en").str("MAIL", "").num("UID", me));
    case 29: case 32: case 48: return answer(a, t);    // what he has bought: nothing
    case 70: leave(); return answer(a, t);             // signs out
    default: return unknown(a);
  }
}

void Blaze::tell_extended() {
  Tdf t;
  t.open("DATA");
  t.b += extended().b;
  tell(kUserSessions, 1, t.close().num("SUBS", 1).num("USID", int64_t(xuid_)));
}
void Blaze::user_sessions(const Ask& a) {
  switch (a.command) {
    case 8: return answer(a, {});                      // what his box has
    case 20:                                           // where he is in his network, and how good that is
      address_ = a.q;
      answer(a, {});
      if (in_) tell_extended();                        // (his game waits for this after the sign-in; without it, it stops at the sign-out)
      return;
    case 13: {                                         // his friends, by name (LTYP 1) or number: those who have played the game here
      const bool named = a.q["LTYP"].n == 1;
      std::set<std::string> names;
      std::set<int64_t> numbers;
      for (const auto& [_, who] : a.q["ULST"].in) named ? void(names.insert(who["NAME"].s)) : void(numbers.insert(who["ID"].n ? who["ID"].n : who["EXID"].n));
      std::vector<Tdf> found;
      std::set<uint64_t> had;
      const auto one = [&](uint64_t xuid, const std::string& name) {
        if (!(named ? names.count(name) : numbers.count(int64_t(xuid))) || !had.insert(xuid).second) return;
        const auto here = host_.world().here.find(xuid);
        const bool online = here != host_.world().here.end();
        const int64_t x = int64_t(xuid);
        Tdf t;
        t.open("EDAT");
        t.b += online ? here->second->extended().b : Blaze(host_, xuid, name).extended().b;
        t.close().num("FLGS", online ? 1 : 0).open("USER").num("AID", x).num("ALOC", 0x656E5553).num("EXID", x).num("ID", x).str("NAME", name).num("ORIG", 0).close();
        found.push_back(t);
      };
      for (const auto& [xuid, b] : host_.world().here) one(xuid, b->name_);        // (somebody new has nothing kept yet)
      host_.everybody([&](uint64_t xuid, const std::string& name, const Kept&) { one(xuid, name); });
      return answer(a, Tdf().list("ULST", found));
    }
    default: return unknown(a);
  }
}

std::map<std::string, Kept> blaze_config(const std::string& text) {
  std::map<std::string, Kept> all;
  std::string section;
  for (size_t at = 0; at < text.size();) {
    const size_t end = std::min(text.find('\n', at), text.size());
    std::string line = text.substr(at, end - at);
    at = end + 1;
    const auto trim = [](std::string s) {
      const size_t a = s.find_first_not_of(" \t\r"), z = s.find_last_not_of(" \t\r");
      return a == std::string::npos ? std::string() : s.substr(a, z - a + 1);
    };
    line = trim(line);
    if (line.empty() || line[0] == '#') continue;
    if (line[0] == '[' && line.back() == ']') { section = line.substr(1, line.size() - 2); all[section]; continue; }
    const size_t is = line.find('=');
    if (is != std::string::npos) all[section][trim(line.substr(0, is))] = trim(line.substr(is + 1));
  }
  return all;
}
