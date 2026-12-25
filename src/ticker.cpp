// The scores ticker under the game's picture (ticker=1 in nfl2k5.ini, NFL_TICKER=1): this week's real NFL games, laid out like
// the BottomLine of ESPN's broadcasts from 2014 to 2018. A thread gets the scores from the address that ESPN's own scoreboard page
// uses, and the logos from ESPN's picture server; nothing of them is kept on disk or comes with the port. Drawn on the thread
// that presents (gfx_d3d11.c), which leaves ticker_height() lines free under the picture.
// Testing: NFL_TICKER_FILE=<json> in place of the address, read every 2 seconds.
#include <winsock2.h>
#include <d3d11.h>
#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <wincodec.h>
#include <winhttp.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {

// ---- JSON ------------------------------------------------------------------------------------------------
struct Json {
  std::string s;                       // a string's text, a number's or true / false as written
  std::vector<std::pair<std::string, Json>> in;   // an object's members; an array's, without names
  const Json& operator[](const char* k) const { for (auto& m : in) if (m.first == k) return m.second; return none(); }
  const Json& at(std::size_t i) const { return i < in.size() ? in[i].second : none(); }
  int num() const { return std::atoi(s.c_str()); }
  bool yes() const { return s == "true"; }
  static const Json& none() { static const Json n; return n; }
};
struct Parser {
  const char *p, *end;
  void space() { while (p < end && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) ++p; }
  static void utf8(std::string& o, unsigned c) {
    if (c < 0x80) o += char(c);
    else if (c < 0x800) { o += char(0xC0 | c >> 6); o += char(0x80 | (c & 63)); }
    else { o += char(0xE0 | c >> 12); o += char(0x80 | (c >> 6 & 63)); o += char(0x80 | (c & 63)); }
  }
  bool text(std::string& o) {
    for (++p; p < end && *p != '"'; ++p) {
      if (*p != '\\') { o += *p; continue; }
      if (++p >= end) return false;
      if (*p == 'u') {
        if (end - p < 5) return false;
        utf8(o, unsigned(std::strtoul(std::string(p + 1, 4).c_str(), nullptr, 16)));
        p += 4;
      } else o += *p == 'n' || *p == 't' || *p == 'r' ? ' ' : *p;
    }
    return p < end && *p++ == '"';
  }
  bool value(Json& j, int depth) {
    space();
    if (p >= end || depth > 40) return false;
    if (*p == '"') return text(j.s);
    if (*p != '{' && *p != '[') {
      while (p < end && !std::strchr(",]} \r\n\t", *p)) j.s += *p++;
      return !j.s.empty();
    }
    const bool obj = *p == '{';
    const char close = obj ? '}' : ']';
    ++p; space();
    if (p < end && *p == close) { ++p; return true; }
    for (;;) {
      j.in.emplace_back();
      auto& m = j.in.back();
      space();
      if (obj) {
        if (p >= end || *p != '"' || !text(m.first)) return false;
        space();
        if (p >= end || *p++ != ':') return false;
      }
      if (!value(m.second, depth + 1)) return false;
      space();
      if (p >= end) return false;
      if (*p == close) { ++p; return true; }
      if (*p++ != ',') return false;
    }
  }
};

// ---- What is shown ---------------------------------------------------------------------------------------
enum { kPre, kLive, kFinal };
struct Side { std::string name, abbr, score, record, logo, id; ImU32 color = 0; bool winner = false; };
struct Game {
  std::string id, status;
  int state = kPre;
  time_t kickoff = 0;
  Side side[2];                        // away, home
  int ball = -1;
  bool red_zone = false;
  std::vector<std::string> lines;
};
struct Picture { int w = 0, h = 0; std::vector<std::uint8_t> px; };
struct Shared {
  std::mutex m;
  std::vector<Game> games;
  std::string week, scored;            // scored: the game whose score has just changed
  int version = 0;                     // 0 = nothing has come yet
  bool failed = false;
  ULONGLONG good = 0;
  std::map<std::string, Picture> pictures;   // loaded, for the drawing side to take
};
Shared& S = *new Shared;               // (never destroyed: the thread runs until the process ends)

constexpr char kScores[] = "https://site.api.espn.com/apis/site/v2/sports/football/nfl/scoreboard";
constexpr char kPictures[] = "https://a.espncdn.com/";
constexpr char kMark[] = "https://a.espncdn.com/redesign/assets/img/logos/logo-espn-82x20@2x.png";

std::string upper(std::string s) { for (char& c : s) if (c >= 'a' && c <= 'z') c -= 32; return s; }

std::string when(const std::string& iso, bool set, time_t* at) {
  std::tm t{};
  if (std::sscanf(iso.c_str(), "%d-%d-%dT%d:%d", &t.tm_year, &t.tm_mon, &t.tm_mday, &t.tm_hour, &t.tm_min) != 5) return "";
  t.tm_year -= 1900; t.tm_mon -= 1;
  *at = _mkgmtime(&t);
  std::tm l{};
  if (*at < 0 || localtime_s(&l, at)) return "";
  static const char* const day[] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
  char b[48];
  if (set) std::snprintf(b, sizeof b, "%s %d:%02d %s", day[l.tm_wday], (l.tm_hour + 11) % 12 + 1, l.tm_min, l.tm_hour < 12 ? "AM" : "PM");
  else std::snprintf(b, sizeof b, "%s TBD", day[l.tm_wday]);
  return b;
}

Game read_game(const Json& e) {
  Game g;
  const Json &c = e["competitions"].at(0), &st = c["status"], &type = st["type"], &now = c["situation"];
  g.id = e["id"].s;
  const std::string& state = type["state"].s;
  g.state = state == "in" ? kLive : state == "post" ? kFinal : kPre;
  for (auto& m : c["competitors"].in) {
    const Json &t = m.second, &team = t["team"];
    const int k = t["homeAway"].s == "home";
    Side& s = g.side[k];
    s.id = t["id"].s;
    s.name = team["shortDisplayName"].s;
    s.abbr = team["abbreviation"].s;
    if (s.name.empty()) s.name = s.abbr;
    s.score = t["score"].s;
    s.winner = t["winner"].yes();
    s.logo = !team["logoDark"].s.empty() ? team["logoDark"].s : team["logo"].s;
    s.record = t["records"].at(0)["summary"].s;
    const unsigned rgb = unsigned(std::strtoul(team["color"].s.c_str(), nullptr, 16));
    s.color = IM_COL32(rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255, 255);
    if (!s.id.empty() && now["possession"].s == s.id) g.ball = k;
  }
  const std::string time = when(e["date"].s, type["name"].s != "STATUS_TBD" && c["timeValid"].s != "false", &g.kickoff);
  if (g.state == kPre) {
    const std::string& n = type["name"].s;
    g.status = n == "STATUS_SCHEDULED" || n == "STATUS_TBD" || n.empty() ? time : upper(type["shortDetail"].s);
  } else {
    g.status = upper(type["shortDetail"].s);
    const std::size_t dash = g.status.find(" - ");     // "4:12 - 3RD": as on the air, the quarter first
    if (g.state == kLive && dash != std::string::npos) g.status = g.status.substr(dash + 3) + "  " + g.status.substr(0, dash);
  }
  const std::size_t most = g.state == kLive ? 4 : g.state == kFinal ? 3 : 2;   // (a full week goes round in about two minutes)
  auto line = [&](const std::string& s) { if (!s.empty() && g.lines.size() < most) g.lines.push_back(s.substr(0, 400)); };
  if (g.state == kLive) {
    g.red_zone = now["isRedZone"].yes();
    line(now["downDistanceText"].s);
    line(now["lastPlay"]["text"].s);
  }
  if (g.state == kFinal) line(c["headlines"].at(0)["shortLinkText"].s);
  if (g.state == kPre) {
    const std::string& tv = c["broadcast"].s;
    std::string s = g.side[0].name + " (" + g.side[0].record + ") at " + g.side[1].name + " (" + g.side[1].record + ")";
    if (!tv.empty()) s += "  on " + tv;
    line(s);
  }
  std::string best;
  for (auto& m : c["leaders"].in) {
    const Json &kind = m.second, &l = kind["leaders"].at(0);
    const std::string &who = l["athlete"]["shortName"].s, &what = l["displayValue"].s, &team = l["team"]["id"].s;
    if (who.empty() || what.empty()) continue;
    const std::string abbr = team == g.side[0].id ? g.side[0].abbr + " " : team == g.side[1].id ? g.side[1].abbr + " " : "";
    line((g.state == kPre ? "Season " + kind["shortDisplayName"].s + ": " : "") + abbr + who + "  " + what);
  }
  if (g.lines.empty()) line(c["venue"]["fullName"].s);
  if (g.lines.empty()) g.lines.push_back(" ");
  return g;
}

bool read_scores(const std::string& body, std::vector<Game>& games, std::string& week) {
  Json j;
  Parser p{body.data(), body.data() + body.size()};
  if (!p.value(j, 0) || (j["events"].in.empty() && j["leagues"].in.empty())) return false;
  for (auto& e : j["events"].in) {
    Game g = read_game(e.second);
    if (!g.id.empty() && !g.side[0].name.empty() && !g.side[1].name.empty()) games.push_back(std::move(g));
  }
  static const int order[] = {2, 0, 1};      // on now, then over, then to come
  std::stable_sort(games.begin(), games.end(), [](const Game& a, const Game& b) {
    return a.state != b.state ? order[a.state] < order[b.state] : a.kickoff < b.kickoff;
  });
  const int n = j["week"]["number"].num(), type = j["season"]["type"].num();
  static const char* const post[] = {"PLAYOFFS", "WILD CARD", "DIVISIONAL", "CONF. FINALS", "PRO BOWL", "SUPER BOWL"};
  week = type == 1 ? "PRESEASON" : type == 3 ? post[n >= 1 && n <= 5 ? n : 0] : n ? "WEEK " + std::to_string(n) : "";
  return true;
}

// ---- Getting it (the thread) -----------------------------------------------------------------------------
bool get(const std::string& url, std::string& body, std::size_t most) {
  static const HINTERNET net = [] {
    const HINTERNET s = WinHttpOpen(L"Mozilla/5.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0);
    if (s) {
      DWORD zip = WINHTTP_DECOMPRESSION_FLAG_ALL;
      WinHttpSetTimeouts(s, 8000, 8000, 8000, 8000);
      WinHttpSetOption(s, WINHTTP_OPTION_DECOMPRESSION, &zip, sizeof zip);
    }
    return s;
  }();
  body.clear();
  const std::wstring u(url.begin(), url.end());
  wchar_t host[256];
  URL_COMPONENTS c{};
  c.dwStructSize = sizeof c;
  c.lpszHostName = host;
  c.dwHostNameLength = 256;
  c.dwUrlPathLength = 1;
  if (!net || !WinHttpCrackUrl(u.c_str(), 0, 0, &c) || c.nScheme != INTERNET_SCHEME_HTTPS) return false;
  bool ok = false;
  const HINTERNET n = WinHttpConnect(net, host, c.nPort, 0);
  const HINTERNET r = n ? WinHttpOpenRequest(n, L"GET", c.lpszUrlPath, nullptr, nullptr, nullptr, WINHTTP_FLAG_SECURE) : nullptr;
  if (r) {
    DWORD off = WINHTTP_DISABLE_COOKIES, code = 0, size = sizeof code, got = 0;
    WinHttpSetOption(r, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof off);
    if (WinHttpSendRequest(r, nullptr, 0, nullptr, 0, 0, 0) && WinHttpReceiveResponse(r, nullptr) &&
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &code, &size, nullptr) && code == 200) {
      char b[16384];
      while (WinHttpReadData(r, b, sizeof b, &got)) {
        if (!got) { ok = true; break; }
        if (body.size() + got > most) break;
        body.append(b, got);
      }
    }
    WinHttpCloseHandle(r);
  }
  if (n) WinHttpCloseHandle(n);
  return ok;
}

bool decode(const std::string& file, Picture& out) {
  static IWICImagingFactory* wic = nullptr;
  if (!wic && FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return false;
  IWICStream* s = nullptr;
  IWICBitmapDecoder* d = nullptr;
  IWICBitmapFrameDecode* f = nullptr;
  IWICFormatConverter* v = nullptr;
  UINT w = 0, h = 0;
  bool ok = SUCCEEDED(wic->CreateStream(&s)) && SUCCEEDED(s->InitializeFromMemory((BYTE*)file.data(), DWORD(file.size()))) &&
            SUCCEEDED(wic->CreateDecoderFromStream(s, nullptr, WICDecodeMetadataCacheOnDemand, &d)) && SUCCEEDED(d->GetFrame(0, &f)) &&
            SUCCEEDED(wic->CreateFormatConverter(&v)) &&
            SUCCEEDED(v->Initialize(f, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) &&
            SUCCEEDED(v->GetSize(&w, &h)) && w && h && w <= 1024 && h <= 1024;
  if (ok) {
    out.w = int(w); out.h = int(h);
    out.px.resize(std::size_t(w) * h * 4);
    ok = SUCCEEDED(v->CopyPixels(nullptr, w * 4, UINT(out.px.size()), out.px.data()));
  }
  if (v) v->Release();
  if (f) f->Release();
  if (d) d->Release();
  if (s) s->Release();
  return ok;
}

bool load_picture(const std::string& url) {
  std::string from = url, file;
  if (url.compare(0, sizeof kPictures - 1, kPictures)) return true;
  if (url != kMark) {                    // the size we need, not 500x500
    const std::string path = url.substr(sizeof kPictures - 2);
    if (path.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789/_.-") != std::string::npos) return true;
    from = std::string(kPictures) + "combiner/i?img=" + path + "&h=128&w=128";
  }
  Picture p;
  if (!get(from, file, 1 << 20) || !decode(file, p)) { std::fprintf(stderr, "[ticker] no picture from %s\n", from.c_str()); return false; }
  if (url == kMark) for (std::size_t i = 0; i < p.px.size(); i += 4) p.px[i] = p.px[i + 1] = p.px[i + 2] = 255;    // white, as on the bar
  std::lock_guard<std::mutex> l(S.m);
  S.pictures[url] = std::move(p);
  return true;
}

void run() {
  CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  const char* file = std::getenv("NFL_TICKER_FILE");
  std::map<std::string, std::string> before;   // scores
  std::set<std::string> tried;
  for (int fails = 0;;) {
    std::string body, week;
    std::vector<Game> games;
    bool ok;
    if (file && *file) {
      std::ifstream f(file, std::ios::binary);
      body.assign(std::istreambuf_iterator<char>(f), {});
      ok = !body.empty();
    } else ok = get(kScores, body, 8 << 20);
    ok = ok && read_scores(body, games, week);
    const time_t now = std::time(nullptr);
    int wait = 900;                        // seconds to the next look
    std::vector<std::string> logos;
    if (ok) {
      std::string scored;
      for (const Game& g : games) {
        const std::string s = g.side[0].score + "-" + g.side[1].score;
        std::string& b = before[g.id];
        if (!b.empty() && b != s && g.state == kLive) scored = g.id;
        b = s;
        if (g.state == kLive) wait = std::min(wait, 30);
        if (g.state == kPre) wait = std::min(wait, g.kickoff <= now ? 60 : int(std::min<time_t>(900, g.kickoff - now + 20)));
        for (const Side& t : g.side) if (!t.logo.empty()) logos.push_back(t.logo);
      }
      std::lock_guard<std::mutex> l(S.m);
      if (!S.version) std::fprintf(stderr, "[ticker] %zu games, %s\n", games.size(), week.c_str());
      S.games = std::move(games);
      S.week = week;
      if (!scored.empty()) S.scored = scored;
      S.failed = false;
      S.good = GetTickCount64();
      ++S.version;
      fails = 0;
    } else {
      if (!fails++) std::fprintf(stderr, "[ticker] no scores\n");
      wait = std::min(600, 30 * fails);
      std::lock_guard<std::mutex> l(S.m);
      S.failed = true;
    }
    if (ok) {
      logos.insert(logos.begin(), kMark);
      for (const std::string& u : logos) if (!tried.count(u) && load_picture(u)) tried.insert(u);    // (one that failed: again next time)
    }
    Sleep(DWORD(file && *file ? 2 : std::max(wait, 20)) * 1000);
  }
}

// ---- Drawing ---------------------------------------------------------------------------------------------
struct View {
  ImGuiContext* ctx = nullptr;
  ImFont *bold = nullptr, *plain = nullptr;
  int made = 0, version = 0;
  std::map<std::string, std::pair<ID3D11ShaderResourceView*, ImVec2>> tex;
  std::vector<Game> games;
  std::string week;
  bool failed = false, late = false;
  Game cur, old;                       // the one shown, the one leaving
  std::string line, old_line;
  std::size_t line_n = 0;
  double game_at = -10, line_at = -10;
};

ID3D11ShaderResourceView* texture(ID3D11Device* dev, ID3D11DeviceContext* ctx, const Picture& p) {
  D3D11_TEXTURE2D_DESC d{};
  d.Width = UINT(p.w); d.Height = UINT(p.h);
  d.MipLevels = 0; d.ArraySize = 1;
  d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  d.SampleDesc.Count = 1;
  d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
  d.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
  ID3D11Texture2D* t = nullptr;
  ID3D11ShaderResourceView* v = nullptr;
  if (FAILED(dev->CreateTexture2D(&d, nullptr, &t))) return nullptr;
  ctx->UpdateSubresource(t, 0, nullptr, p.px.data(), UINT(p.w) * 4, 0);
  if (SUCCEEDED(dev->CreateShaderResourceView(t, nullptr, &v))) ctx->GenerateMips(v);
  t->Release();
  return v;
}

float width(ImFont* f, float size, const std::string& s) { return f->CalcTextSizeA(size, 1e6f, 0, s.c_str()).x; }

void picture(View& v, ImDrawList* dl, const std::string& url, ImVec2 mid, float w, float h, ImU32 tint) {
  const auto i = v.tex.find(url);
  if (i == v.tex.end() || !i->second.first) return;
  const float k = std::min(w / i->second.second.x, h / i->second.second.y);
  const ImVec2 half(i->second.second.x * k / 2, i->second.second.y * k / 2);
  dl->AddImage(ImTextureID(reinterpret_cast<std::uintptr_t>(i->second.first)), ImVec2(mid.x - half.x, mid.y - half.y),
               ImVec2(mid.x + half.x, mid.y + half.y), ImVec2(0, 0), ImVec2(1, 1), tint);
}

struct Bar { float x, y, w, h, row; };       // the content's left, the bar's top, the content's width, the bar's and a row's height
constexpr float kTag = 0.105f, kA = 0.110f, kB = 0.359f, kStatus = 0.608f, kMarkAt = 0.862f, kSideW = 0.244f;

void draw_game(View& v, ImDrawList* dl, const Bar& b, const Game& g, float y) {
  const float size = b.row * 0.86f, ty = y + (b.row - size) / 2, pad = b.row * 0.22f;
  const ImU32 dark = IM_COL32(28, 30, 34, 255), red = IM_COL32(168, 14, 28, 255);
  for (int k = 0; k < 2; ++k) {
    const Side& s = g.side[k];
    const float x = b.x + b.w * (k ? kB : kA), r = x + b.w * kSideW, box = b.row * 1.75f;
    dl->AddRectFilled(ImVec2(x, y), ImVec2(x + box, y + b.row), s.color);
    dl->AddRectFilledMultiColor(ImVec2(x, y), ImVec2(x + box, y + b.row), IM_COL32(255, 255, 255, 46), IM_COL32(255, 255, 255, 46), 0, 0);
    picture(v, dl, s.logo, ImVec2(x + box / 2, y + b.row / 2), box * 0.94f, b.row * 1.04f, IM_COL32_WHITE);
    dl->AddRectFilledMultiColor(ImVec2(x + box, y), ImVec2(r, y + b.row), IM_COL32(246, 246, 248, 255), IM_COL32(246, 246, 248, 255),
                                IM_COL32(200, 202, 207, 255), IM_COL32(200, 202, 207, 255));
    const ImU32 ink = g.state == kFinal && s.winner ? red : dark;
    const std::string right = g.state == kPre ? s.record : s.score;
    const float small_ = g.state == kPre ? size * 0.74f : size, rw = width(v.bold, small_, right);
    dl->AddText(v.bold, small_, ImVec2(std::floor(r - pad - rw), y + (b.row - small_) / 2), g.state == kPre ? IM_COL32(92, 95, 102, 255) : ink, right.c_str());
    float room = r - pad * 2 - rw - (x + box + pad);
    if (g.state == kLive && g.ball == k) {
      const float cx = r - pad * 1.8f - rw - b.row * 0.25f, cy = y + b.row / 2;
      dl->AddEllipseFilled(ImVec2(cx, cy), ImVec2(b.row * 0.25f, b.row * 0.155f), IM_COL32(120, 62, 28, 255), -0.45f);
      dl->AddLine(ImVec2(cx - b.row * 0.10f, cy + b.row * 0.045f), ImVec2(cx + b.row * 0.10f, cy - b.row * 0.045f), IM_COL32(245, 245, 245, 255), std::max(1.0f, b.row * 0.045f));
      room -= b.row * 0.6f;
    }
    const std::string& name = width(v.bold, size, s.name) <= room ? s.name : s.abbr;
    dl->AddText(v.bold, size, ImVec2(x + box + pad, ty), ink, name.c_str());
  }
  const float x = b.x + b.w * kStatus, r = b.x + b.w * (kMarkAt - 0.005f);
  dl->AddRectFilledMultiColor(ImVec2(x, y), ImVec2(r, y + b.row), IM_COL32(10, 10, 12, 255), IM_COL32(10, 10, 12, 255), IM_COL32(26, 27, 30, 255), IM_COL32(26, 27, 30, 255));
  float fs = size * 0.94f;
  const float sw = width(v.bold, fs, g.status), most = r - x - pad * 2;
  if (sw > most) fs *= most / sw;
  dl->AddText(v.bold, fs, ImVec2(x + pad, y + (b.row - fs) / 2),
              g.state != kLive ? IM_COL32(236, 237, 240, 255) : g.red_zone ? IM_COL32(255, 92, 84, 255) : IM_COL32(255, 212, 60, 255), g.status.c_str());
}

// How long a line is there, and how far it has moved to show its end.
double line_time(float over, float speed) { return over > 0 ? 2.2 + over / speed + 1.6 : 3.6; }
float line_shift(double t, float over, float speed) { return over > 0 ? std::clamp(float(t - 2.2) * speed, 0.0f, over) : 0.0f; }

double seconds() {
  static LARGE_INTEGER f, first;
  LARGE_INTEGER n;
  QueryPerformanceCounter(&n);
  if (!f.QuadPart) { QueryPerformanceFrequency(&f); first = n; }
  return double(n.QuadPart - first.QuadPart) / double(f.QuadPart);
}

}  // namespace

extern "C" int ticker_height(int h) {
  static const bool on = [] { const char* e = std::getenv("NFL_TICKER"); return e && std::atoi(e); }();
  return on && h >= 240 ? int(h * 0.094f + 0.5f) : 0;
}

extern "C" void ticker_draw(ID3D11Device* dev, ID3D11DeviceContext* dc, int w, int h) {
  const int bar = ticker_height(h);
  if (!bar) return;
  static View& v = *new View;
  ImGuiContext* const other = ImGui::GetCurrentContext();
  if (!v.ctx) {
    std::thread(run).detach();
    v.ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(v.ctx);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui_ImplDX11_Init(dev, dc);
  }
  ImGui::SetCurrentContext(v.ctx);
  ImGuiIO& io = ImGui::GetIO();
  if (v.made != h) {
    v.made = h;
    ImGui_ImplDX11_InvalidateDeviceObjects();
    io.Fonts->Clear();
    const char* windir = std::getenv("WINDIR");
    auto add = [&](const char* file, float size) {
      const std::string p = std::string(windir ? windir : "C:\\Windows") + "\\Fonts\\" + file;
      static const ImWchar range[] = {0x20, 0x17F, 0x2010, 0x2026, 0};
      if (GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES)
        if (ImFont* f = io.Fonts->AddFontFromFileTTF(p.c_str(), size, nullptr, range)) return f;
      ImFontConfig d;
      d.SizePixels = size;
      return io.Fonts->AddFontDefault(&d);
    };
    v.bold = add("arialbd.ttf", bar * 0.35f);
    v.plain = add("arial.ttf", bar * 0.30f);
  }

  const double now = seconds();
  std::string scored;
  {
    std::lock_guard<std::mutex> l(S.m);
    if (v.version != S.version) {
      v.version = S.version;
      v.games = S.games;
      v.week = S.week;
      scored.swap(S.scored);
      for (const Game& g : v.games) if (g.id == v.cur.id) v.cur = g;       // the new score at once
    }
    v.failed = S.failed;
    v.late = S.failed && S.version && GetTickCount64() - S.good > 300000;
    for (auto& p : S.pictures) v.tex[p.first] = {texture(dev, dc, p.second), ImVec2(float(p.second.w), float(p.second.h))};
    S.pictures.clear();
  }

  const float W = float(w), bh = float(bar), top = float(h - bar), side = std::max(W * 0.025f, (W - bh * 20) / 2);
  const Bar b{std::floor(side), top, W - 2 * std::floor(side), bh, std::floor(bh * 0.40f)};
  const float y1 = std::floor(top + bh * 0.09f), y2 = std::floor(y1 + b.row + bh * 0.03f), fs = bh * 0.30f, speed = bh * 1.3f;
  const float lx = b.x + b.w * kA, lr = b.x + b.w * (kMarkAt - 0.005f), room = lr - lx - bh * 0.1f;

  auto next_line = [&](const std::string& s) { v.old_line = v.line; v.line = s; v.line_at = now; };
  if (!v.games.empty()) {
    const float over = width(v.plain, fs, v.line) - room;
    const bool none = v.cur.id.empty(), gone = std::none_of(v.games.begin(), v.games.end(), [&](const Game& g) { return g.id == v.cur.id; });
    if (none || gone || !scored.empty() || now - v.line_at > line_time(over, speed)) {
      if (none || gone || !scored.empty() || ++v.line_n >= v.cur.lines.size()) {
        std::size_t i = 0;
        if (!scored.empty()) { while (i < v.games.size() && v.games[i].id != scored) ++i; }
        else if (!none && !gone) { while (v.games[i].id != v.cur.id) ++i; ++i; }
        const Game& g = v.games[i % v.games.size()];
        if (g.id != v.cur.id) { v.old = v.cur; v.cur = g; v.game_at = now; }
        v.line_n = 0;
      }
      next_line(v.cur.lines[v.line_n]);
    }
  }

  io.DisplaySize = ImVec2(W, float(h));
  io.DeltaTime = 1.0f / 60;
  ImGui_ImplDX11_NewFrame();
  ImGui::NewFrame();
  ImDrawList* dl = ImGui::GetForegroundDrawList();
  const ImU32 up = IM_COL32(58, 60, 66, 255), low = IM_COL32(20, 21, 24, 255);
  dl->AddRectFilledMultiColor(ImVec2(0, top), ImVec2(W, float(h)), up, up, low, low);
  dl->AddRectFilled(ImVec2(0, top), ImVec2(W, top + std::max(1.0f, bh * 0.018f)), IM_COL32(120, 123, 132, 255));
  // left: the league and the week; right: whose scores they are
  const float tr = b.x + b.w * kTag;
  dl->AddRectFilledMultiColor(ImVec2(0, y1), ImVec2(tr, y1 + b.row), IM_COL32(10, 10, 12, 255), IM_COL32(10, 10, 12, 255), IM_COL32(26, 27, 30, 255), IM_COL32(26, 27, 30, 255));
  auto tag = [&](ImFont* f, float size, float y, ImU32 c, const std::string& s) {
    const float tw = width(f, size, s), most = tr - bh * 0.12f - 2;
    if (tw > most) size *= most / tw;
    dl->AddText(f, size, ImVec2(std::floor(tr - bh * 0.1f - std::min(tw, most)), y + (b.row - size) / 2), c, s.c_str());
  };
  tag(v.bold, b.row * 0.86f, y1, IM_COL32(240, 241, 244, 255), "NFL");
  tag(v.bold, bh * 0.215f, y2, v.late ? IM_COL32(255, 212, 60, 255) : IM_COL32(170, 173, 182, 255), v.late ? "DELAYED" : v.week);
  dl->AddRectFilled(ImVec2(b.x + b.w * kMarkAt, y1), ImVec2(b.x + b.w * kMarkAt + std::max(1.0f, bh * 0.012f), y2 + b.row), IM_COL32(90, 93, 100, 255));
  picture(v, dl, kMark, ImVec2(b.x + b.w * (kMarkAt + 1) / 2, top + bh * 0.5f), b.w * (1 - kMarkAt) * 0.78f, bh * 0.42f, IM_COL32(214, 216, 222, 255));

  const auto ease = [](double t) { const float x = std::clamp(float(t / 0.35), 0.0f, 1.0f); return x * x * (3 - 2 * x); };
  if (v.games.empty()) {
    const char* say = !v.version ? (v.failed ? "The scores can't be reached right now." : "Getting the scores...") : "No NFL games this week.";
    dl->AddText(v.plain, fs, ImVec2(lx + bh * 0.05f, y1 + (b.row - fs) / 2), IM_COL32(232, 233, 236, 255), say);
  } else {
    float k = ease(now - v.game_at);
    dl->PushClipRect(ImVec2(lx, y1), ImVec2(lr, y1 + b.row), true);
    if (k < 1 && !v.old.id.empty()) draw_game(v, dl, b, v.old, y1 - k * b.row);
    draw_game(v, dl, b, v.cur, y1 + (1 - k) * b.row);
    dl->PopClipRect();
    k = ease(now - v.line_at);
    const float ly = y2 + (b.row - fs) / 2, tx = lx + bh * 0.05f;
    dl->PushClipRect(ImVec2(lx, y2), ImVec2(lr, y2 + b.row), true);
    const ImU32 c = IM_COL32(232, 233, 236, 255);
    if (k < 1) dl->AddText(v.plain, fs, ImVec2(tx - std::max(0.0f, width(v.plain, fs, v.old_line) - room), ly - k * b.row), c, v.old_line.c_str());
    dl->AddText(v.plain, fs, ImVec2(tx - line_shift(now - v.line_at, width(v.plain, fs, v.line) - room, speed), ly + (1 - k) * b.row), c, v.line.c_str());
    dl->PopClipRect();
  }
  ImGui::Render();
  ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());  // (puts the device's state back)
  ImGui::SetCurrentContext(other);
}
