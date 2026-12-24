// TEST in the play designer (part of launcher.cpp, inside its namespace; README "Test a play"): the strip under the
// field (the other team, its play, TEST) and the field while the game plays it. The game's half: play_test.inc.
struct Tester {
  NflDesignerLink* link = nullptr;  // only in the window opened from the game
  DWORD game = 0;
  std::string opp;         // the other team
  plays::Book book;        // its book, as the game will read it
  bool loaded = false;
  int formation = -1, play = -1, front = -1, cover = -1;  // theirs
  int with = -1;           // own defence: the half of the call that isn't shown
  bool waiting = false, live = false;
  long asked = 0;
  double askedAt = 0, seenAt = 0, startedAt = 0;
  int side = 0, shownFormation = -1, shownPlay = -1;      // ours, being tested
  std::string message;
  long read = 0;
  int snap = -1;
  NflLive now{};
  std::vector<plays::Vec> trail[2][plays::kPlayers], ball;
  float scroll = 0;        // the live view moves upfield with the ball
};
Tester g_t;

// The book the game takes for a team (play_book.inc play_book_for): its own in use, "every team"'s first, the original.
bool book_for_game(const std::string& gameDir, const std::string& code, plays::Book& out) {
  NflSettings now;
  nfl_settings_load(&now);
  std::string first;
  for (const std::string& n : books_in_use(now)) {
    if (!out.load(gameDir, book_path(n), n)) continue;
    if (out.team == code) return true;
    if (first.empty()) first = n;
  }
  if (now.playbook_all && !first.empty()) return out.load(gameDir, book_path(first), first);
  return out.from_team(gameDir, code);
}

std::vector<int> half_calls(const plays::Book& b, int f, bool coverage) {
  std::vector<int> v = b.formation_plays(f);
  v.erase(std::remove_if(v.begin(), v.end(), [&](int p) { return b.coverage(p) != coverage; }), v.end());
  return v;
}
void keep_in(int& p, const std::vector<int>& l) {
  if (std::find(l.begin(), l.end(), p) == l.end()) p = l.empty() ? -1 : l[0];
}

// Everything chosen is something that exists.
void tester_fit(const std::string& gameDir) {
  Tester& t = g_t;
  const Designer& d = g_d;
  if (t.opp.empty() || t.opp == d.book.team) t.opp = d.book.team == "OAK" ? "SF" : "OAK", t.loaded = false;
  if (!t.loaded) {
    t.loaded = true;
    t.formation = t.play = t.front = t.cover = -1;
    if (!book_for_game(gameDir, t.opp, t.book)) { t.message = "Could not read that team's playbook."; return; }
  }
  const int side = d.side == plays::kOffense ? plays::kDefense : plays::kOffense;
  if (t.formation < 0 || t.formation >= t.book.formations() || t.book.formation_side(t.formation) != side) {
    t.formation = -1;
    for (int f = 0; f < t.book.formations() && t.formation < 0; ++f) if (t.book.formation_side(f) == side) t.formation = f;
  }
  if (t.formation < 0) return;
  if (side == plays::kOffense) keep_in(t.play, t.book.formation_plays(t.formation));
  else keep_in(t.front, half_calls(t.book, t.formation, false)), keep_in(t.cover, half_calls(t.book, t.formation, true));
  if (d.side == plays::kDefense && d.play >= 0) keep_in(t.with, half_calls(d.book, d.formation, !d.book.coverage(d.play)));
}

void tester_start(const std::string& gameDir) {
  Tester& t = g_t;
  Designer& d = g_d;
  t.message.clear();
  tester_fit(gameDir);
  if (d.play < 0 || t.formation < 0) return;
  NflSettings now;
  nfl_settings_load(&now);
  if (now.playbook_all && !book_in_use(now, d.book.name)) d.dirty = true;  // (else this team would play from another's book)
  designer_save();
  if (d.saveFailed) return;
  NflDesignerLink& l = *t.link;
  int all = 0;
  auto index = [&](const plays::Book& b, int p) { const int i = p < 0 ? -1 : b.file_index(p); all = std::min(all, i); return i; };
  if (d.side == plays::kOffense) {
    l.play = index(d.book, d.play);
    l.front = index(t.book, t.front);
    l.cover = index(t.book, t.cover);
  } else {
    const bool c = d.book.coverage(d.play);
    l.play = index(t.book, t.play);
    l.front = index(d.book, c ? t.with : d.play);
    l.cover = index(d.book, c ? d.play : t.with);
  }
  if (all < 0) { t.message = "One of the plays isn't in the saved playbook."; return; }
  l.formation[d.side != plays::kOffense] = d.formation;
  l.formation[d.side == plays::kOffense] = t.formation;
  std::snprintf(l.own, sizeof l.own, "%s", d.book.team.c_str());
  std::snprintf(l.opp, sizeof l.opp, "%s", t.opp.c_str());
  l.test_side = d.side != plays::kOffense;
  t.side = d.side;
  t.shownFormation = d.formation;
  t.shownPlay = d.play;
  t.asked = InterlockedIncrement(&l.test);
  t.askedAt = now_s();
  t.waiting = true;
}

// Once a frame: the game's answer, and what it wrote about the players since the last time.
void tester_watch() {
  Tester& t = g_t;
  if (!t.link) return;
  if (t.waiting) {
    const bool late = now_s() - t.askedAt > 2.5;
    if (t.link->answered == t.asked) {
      t.waiting = false;
      if (t.link->answer == NFL_TEST_STARTED) {
        t.live = true;
        t.seenAt = t.startedAt = now_s();
        for (auto& s : t.trail) for (auto& p : s) p.clear();
        t.ball.clear();
        t.scroll = 0;
        std::pair<DWORD, HWND> f{t.game, nullptr};  // the controller goes to the window in front
        EnumWindows(find_game_window, reinterpret_cast<LPARAM>(&f));
        if (f.second) SetForegroundWindow(f.second);
      } else {
        t.message = t.link->answer == NFL_TEST_MATCH ? "A match is on. Quit it to the main menu first, then TEST."
                                                     : "Go to the game's main menu first, then TEST.";
      }
    } else if (late && InterlockedCompareExchange(&t.link->answered, t.asked, t.asked - 1) != t.asked) {
      t.waiting = false;  // (it won't start later, out of the blue)
      t.message = "Go to the game's main menu first, then TEST.";
    }
  }
  const long n = t.link->frames;
  for (long i = std::max(t.read, n - (NFL_LIVE_KEPT - 4)); i < n; ++i) {
    const NflLive v = t.link->live[i & (NFL_LIVE_KEPT - 1)];
    if (v.state == 14 && v.snap != t.snap) {
      t.snap = v.snap;
      for (auto& s : t.trail) for (auto& p : s) p.clear();
      t.ball.clear();
    }
    if (v.state == 14) {
      auto add = [](std::vector<plays::Vec>& l, float x, float y) {
        const plays::Vec p{x * plays::kFoot, y * plays::kFoot};
        if (l.empty() || std::hypot(p.x - l.back().x, p.y - l.back().y) > 12) if (l.size() < 5000) l.push_back(p);
      };
      for (int s = 0; s < 2; ++s)
        for (int k = 0; k < plays::kPlayers; ++k)
          if (v.on[s] >> k & 1) add(t.trail[s][k], v.at[s][k][0], v.at[s][k][1]);
      add(t.ball, v.ball[0], v.ball[1]);
    }
    t.now = v;
    if (v.state) t.seenAt = now_s();
  }
  t.read = n;
  const Designer& d = g_d;
  if (t.live && (now_s() - t.seenAt > 6 || d.side != t.side || d.formation != t.shownFormation || d.play != t.shownPlay)) t.live = false;
}

FieldView live_view(ImVec2 a, ImVec2 b) {
  Tester& t = g_t;
  FieldView v;
  v.a = a; v.b = b;
  const float back = 11.0f, deep = 28.0f;  // yards
  v.scale = std::min((b.x - a.x) / (55.0f * plays::kYard)  /* the whole width */, (b.y - a.y) / ((back + deep) * plays::kYard));
  const float seen = (b.y - a.y) / v.scale, ball = t.now.ball[1] * plays::kFoot;
  const float want = t.now.state >= 14 ? std::max(0.0f, ball - (seen - back * plays::kYard) + 9 * plays::kYard) : 0.0f;
  t.scroll += (want - t.scroll) * std::min(1.0f, ImGui::GetIO().DeltaTime * 5);
  v.los = b.y - back * plays::kYard * v.scale + t.scroll * v.scale;
  v.mid = v.eye = -t.now.spot_x * plays::kFoot;
  return v;
}

// The 22 players and the ball where the game has them now, and their ways since the snap.
void draw_live(ImDrawList* dl, const FieldView& v) {
  using namespace plays;
  const Tester& t = g_t;
  dl->AddRectFilled(v.a, v.b, U32(Rgb(0x16, 0x3d, 0x1e, 0.66f)));  // the drawn play stays behind it, faintly
  for (int s : {-1, 1}) {  // the sidelines
    const float x = v.to({v.mid + s * 80 * kFoot, 0}).x;
    if (x > v.a.x && x < v.b.x) {
      dl->AddRectFilled(ImVec2(s > 0 ? v.a.x : x, v.a.y), ImVec2(s > 0 ? x : v.b.x, v.b.y), U32(Rgb(0, 0, 0, 0.35f)));
      dl->AddLine(ImVec2(x, v.a.y), ImVec2(x, v.b.y), U32(Rgb(255, 255, 255, 0.8f)), 3 * g_s);
    }
  }
  ImFont* f = pick(g_bold, kBodySizes, 13 * g_s);
  if (!t.now.state) return;
  const int own = t.side == kOffense ? 0 : 1;
  const float over = t.now.state == 14 ? 1.0f : t.now.state > 14 ? 0.6f : 0.35f;
  static const ImVec4 fill[2] = {Rgb(0x2a, 0x62, 0xd6), Rgb(0xc4, 0x2a, 0x2a)};
  auto way = [&](const std::vector<Vec>& l, ImVec4 c, float w) {
    std::vector<ImVec2> p;
    p.reserve(l.size());
    for (const Vec& q : l) p.push_back(v.to(q));
    if (p.size() > 1) dl->AddPolyline(p.data(), int(p.size()), U32(c), 0, w);
  };
  for (int o = 0; o < 2; ++o) {
    const int s = o ? own : 1 - own;  // ours on top
    for (const auto& l : t.trail[s])
      way(l, s ? Rgb(0xff, 0x7a, 0x6e, (s == own ? 0.9f : 0.5f) * over) : Rgb(0x8a, 0xb8, 0xff, (s == own ? 0.9f : 0.5f) * over), (s == own ? 2.6f : 1.6f) * g_s);
  }
  way(t.ball, Rgb(0xff, 0xd2, 0x60, 0.8f * over), 1.6f * g_s);
  const float dot = std::clamp(46.0f * v.scale, 7 * g_s, 12 * g_s);
  const Book& offence = own == 0 ? g_d.book : t.book;
  const int of = own == 0 ? g_d.formation : t.formation;
  for (int o = 0; o < 2; ++o) {
    const int s = o ? own : 1 - own;
    for (int k = 0; k < kPlayers; ++k) {
      if (!(t.now.on[s] >> k & 1)) continue;
      const ImVec2 p = v.to({t.now.at[s][k][0] * kFoot, t.now.at[s][k][1] * kFoot});
      dl->AddCircleFilled(p, dot, U32(fill[s]));
      dl->AddCircle(p, dot, U32(s == own ? Rgb(255, 255, 255) : Rgb(255, 255, 255, 0.45f)), 0, (s == own ? 2.0f : 1.2f) * g_s);
      char n[3] = "";
      if (!s && k == 0) std::snprintf(n, sizeof n, "QB");
      else if (!s && of >= 0) n[0] = offence.icon(of, k);
      if (*n) {
        const ImVec2 ts = f->CalcTextSizeA(f->FontSize, FLT_MAX, 0, n);
        text_at(dl, f, ImVec2(p.x - ts.x * 0.5f, p.y - ts.y * 0.5f), kWhite, n);
      }
    }
  }
  const float up = 1 + std::clamp(t.now.ball[2] - 4, 0.0f, 25.0f) * 0.05f;  // a high ball is nearer to the eye
  const ImVec2 q = v.to({t.now.ball[0] * kFoot, t.now.ball[1] * kFoot});
  dl->AddEllipseFilled(q, ImVec2(3.6f * g_s * up, 5.8f * g_s * up), U32(Rgb(0x9a, 0x55, 0x1e)), 0, 24);
  dl->AddEllipse(q, ImVec2(3.6f * g_s * up, 5.8f * g_s * up), U32(kWhite), 0, 24, 1.3f * g_s);
}

std::string live_text() {
  const Tester& t = g_t;
  char s[96];
  switch (t.now.state) {
    case 0: return t.seenAt > t.startedAt ? "The practice is over" : "The practice starts...";
    case 12: return "The teams go to the line";
    case 13:
      std::snprintf(s, sizeof s, "%s   Play clock %d", t.side == plays::kOffense ? "Set. Snap the ball in the game (A)." : "Set. The other team snaps the ball.", int(std::ceil(t.now.clock)));
      return s;
    case 14: return "The ball is in play";
    default: return "The play is over";
  }
}

// The strip under the field.
void tester_strip(const std::string& gameDir, ImVec2 a, ImVec2 b) {
  Tester& t = g_t;
  Designer& d = g_d;
  tester_fit(gameDir);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(a, b, U32(Rgb(0x23, 0x26, 0x2f)), 3 * g_s);
  const float pad = 8 * g_s, gap = 6 * g_s, testW = 110 * g_s, row = ImGui::GetFrameHeight();
  const bool def = d.side == plays::kDefense;
  float x = a.x + pad;
  const float y = a.y + pad;
  const float room = b.x - a.x - testW - pad * 3 - gap * 3 - 66 * g_s;  // for the four lists
  ImGui::PushID("tester");
  auto label = [&](const char* s, float w) {
    ImGui::SetCursorScreenPos(ImVec2(x, y));
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(kGold, "%s", s);
    x += w;
  };
  auto place = [&](float share) { ImGui::SetCursorScreenPos(ImVec2(x, y)); ImGui::SetNextItemWidth(room * share); x += room * share + gap; };
  auto plays_list = [&](const char* id, const plays::Book& bk, int& p, const std::vector<int>& l) {
    if (!ImGui::BeginCombo(id, p < 0 ? "-" : bk.play_name(p).c_str(), ImGuiComboFlags_HeightLarge)) return;
    for (int q : l) {
      ImGui::PushID(q);
      if (ImGui::Selectable(bk.play_name(q).c_str(), q == p)) p = q;
      if (q == p && ImGui::IsWindowAppearing()) ImGui::SetScrollHereY();
      ImGui::PopID();
    }
    ImGui::EndCombo();
  };
  label("AGAINST", 66 * g_s);
  place(0.23f);
  if (ImGui::BeginCombo("##opp", team_name(t.opp), ImGuiComboFlags_HeightLarge)) {
    for (const auto& k : plays::kTeams)
      if (d.book.team != k.code && ImGui::Selectable(k.name, t.opp == k.code)) t.opp = k.code, t.loaded = false;
    ImGui::EndCombo();
  }
  tester_fit(gameDir);
  place(0.23f);
  if (ImGui::BeginCombo("##oppform", t.formation < 0 ? "-" : t.book.formation_name(t.formation).c_str(), ImGuiComboFlags_HeightLarge)) {
    for (int f = 0; f < t.book.formations(); ++f) {
      if (t.book.formation_side(f) != (def ? plays::kOffense : plays::kDefense)) continue;
      ImGui::PushID(f);
      if (ImGui::Selectable(t.book.formation_name(f).c_str(), f == t.formation)) t.formation = f;
      ImGui::PopID();
    }
    ImGui::EndCombo();
  }
  tester_fit(gameDir);
  if (t.formation >= 0 && def) {
    place(0.27f);
    plays_list("##oppplay", t.book, t.play, t.book.formation_plays(t.formation));
    place(0.27f);
    if (d.play >= 0) {
      const bool c = d.book.coverage(d.play);
      plays_list("##with", d.book, t.with, half_calls(d.book, d.formation, !c));
      ImGui::SetItemTooltip(c ? "Your front call that goes with this coverage" : "Your coverage call that goes with this front");
    }
  } else if (t.formation >= 0) {
    place(0.27f);
    plays_list("##oppfront", t.book, t.front, half_calls(t.book, t.formation, false));
    ImGui::SetItemTooltip("Their front call (what the line does)");
    place(0.27f);
    plays_list("##oppcover", t.book, t.cover, half_calls(t.book, t.formation, true));
    ImGui::SetItemTooltip("Their coverage call");
  }
  // below: what goes on
  const float y2 = y + row + gap;
  const bool can = t.now.state != 0;
  if (t.live || can) {
    ImGui::SetCursorScreenPos(ImVec2(a.x + pad, y2));
    if (ImGui::Button(t.live ? "EDIT THE PLAY" : "LIVE VIEW", ImVec2(130 * g_s, 0))) {
      if (!t.live) {  // back to what the game plays
        if (d.side != t.side) designer_pick_side(t.side);
        d.formation = t.shownFormation, d.play = t.shownPlay, d.player = -1, d.showPlay = true;
        const std::vector<int> l = d.formation >= 0 ? d.book.formation_plays(d.formation) : std::vector<int>();
        if (std::find(l.begin(), l.end(), d.play) != l.end()) t.live = true, d.moving = false;
        else designer_pick_side(d.side);
      } else t.live = false;
    }
    ImGui::SameLine(0, 12 * g_s);
  } else ImGui::SetCursorScreenPos(ImVec2(a.x + pad, y2));
  ImGui::AlignTextToFramePadding();
  if (!t.message.empty()) ImGui::TextColored(kGold, "%s", t.message.c_str());
  else if (t.waiting) ImGui::TextColored(kWhite, "Starting...");
  else if (t.live) ImGui::TextColored(kWhite, "%s", live_text().c_str());
  else if (def && d.play >= 0) ImGui::TextColored(kGrey, "The last list is your %s call. TEST puts both plays on the field in the game.", d.book.coverage(d.play) ? "front" : "coverage");
  else ImGui::TextColored(kGrey, "Their team, formation, front and coverage. TEST puts both plays on the field in the game.");
  ImGui::SetCursorScreenPos(ImVec2(b.x - pad - testW, y));
  ImGui::PushStyleColor(ImGuiCol_Button, kRed);
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kRedHi);
  ImGui::PushFont(pick(g_bold, kBodySizes, 20 * g_s));
  ImGui::BeginDisabled(t.waiting || d.play < 0 || t.formation < 0);
  if (ImGui::Button(t.live ? "AGAIN" : "TEST", ImVec2(testW, b.y - pad - y))) tester_start(gameDir);
  ImGui::EndDisabled();
  ImGui::PopFont();
  ImGui::PopStyleColor(2);
  ImGui::PopID();
}
