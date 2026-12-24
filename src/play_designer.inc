// The launcher's play designer (part of launcher.cpp, inside its namespace): the PLAYBOOK page (which book the game
// uses, new books) and the designer itself, which takes over the page area. Books are files of play_library.hpp in
// <exe>\playbooks. Changes are saved as they are made.
struct BookInfo { std::string name, team; int changed = 0, moved = 0; };

struct Designer {
  bool open = false;
  bool own = false;        // in a window of its own, opened from the game's menu (nfl_designer_run)
  NflSettings* s = nullptr;
  plays::Book book;
  int side = plays::kOffense, formation = 0, play = -1, player = -1;
  struct State {
    std::map<std::pair<int, int>, plays::Job> edits;
    std::map<int, std::string> names;
    std::map<std::pair<int, int>, plays::Book::Spots> spots;
    std::map<int, plays::Book::Made> made;
    std::set<std::pair<int, int>> removed;
    bool operator==(const State& o) const { return edits == o.edits && names == o.names && spots == o.spots && made == o.made && removed == o.removed; }
  };
  std::vector<State> undo;
  int typing = -1;  // the play whose name is being typed
  char playName[plays::Book::kNameMost + 1] = "";
  bool dirty = false, saveFailed = false, savedNow = false;  // savedNow: since this book was opened
  int drag = -1;           // route: the leg whose end is held; defence: 0
  plays::Vec dragOff;
  bool showPlay = false;   // scroll the list to the shown play
  bool moving = false;     // the players' spots are being changed, not their jobs
  int dragLook = -1;       // the place held (plays::Book::kLineUp...), -1 = none
  plays::Book::Spots dragFrom{};
  std::string message;
  // the PLAYBOOK page
  std::vector<BookInfo> books;
  bool listed = false;
  std::string listedFor, askDelete;
  char newName[32] = "";
  int newTeam = 27;        // San Francisco
};
Designer g_d;

std::string books_dir() { return exe_dir() + "playbooks"; }
std::string book_path(const std::string& name) { return books_dir() + "\\" + name + ".pb"; }
const char* team_name(const std::string& code) {
  for (const auto& t : plays::kTeams)
    if (code == t.code) return t.name;
  return code.c_str();
}

// The books in use (NflSettings::playbooks): "SF test|49ers".
std::vector<std::string> books_in_use(const NflSettings& s) {
  std::vector<std::string> v;
  const std::string all = s.playbooks;
  for (std::size_t p = 0; p < all.size();) {
    const std::size_t q = std::min(all.find('|', p), all.size());
    if (q > p) v.push_back(all.substr(p, q - p));
    p = q + 1;
  }
  return v;
}
void set_books_in_use(NflSettings& s, const std::vector<std::string>& v) {
  std::string all;
  for (const std::string& n : v) all += (all.empty() ? "" : "|") + n;
  if (all.size() < sizeof s.playbooks) std::snprintf(s.playbooks, sizeof s.playbooks, "%s", all.c_str());
}
bool book_in_use(const NflSettings& s, const std::string& name) {
  const std::vector<std::string> v = books_in_use(s);
  return std::find(v.begin(), v.end(), name) != v.end();
}
void stop_using_book(NflSettings& s, const std::string& name) {
  std::vector<std::string> v = books_in_use(s);
  v.erase(std::remove(v.begin(), v.end(), name), v.end());
  set_books_in_use(s, v);
}
// Another book of the same team makes way.
void use_book(const std::string& gameDir, NflSettings& s, const std::string& name, const std::string& team) {
  if (book_in_use(s, name)) return;
  std::vector<std::string> v, was = books_in_use(s);
  for (const std::string& n : was) {
    plays::Book b;
    if (b.load(gameDir, book_path(n), n) && b.team != team) v.push_back(n);
  }
  v.push_back(name);
  set_books_in_use(s, v);
}

void list_books(const std::string& gameDir) {
  g_d.books.clear();
  g_d.listed = true;
  g_d.listedFor = gameDir;
  std::error_code ec;
  for (const auto& e : std::filesystem::directory_iterator(books_dir(), ec)) {
    if (e.path().extension() != ".pb") continue;
    plays::Book b;
    const std::string n = e.path().stem().string();
    if (b.load(gameDir, book_path(n), n)) g_d.books.push_back({n, b.team, b.changed_plays(), b.changed_formations()});
  }
  std::sort(g_d.books.begin(), g_d.books.end(), [](const BookInfo& a, const BookInfo& b) { return a.name < b.name; });
}

void designer_save() {
  if (!g_d.dirty) return;
  g_d.dirty = false;
  SDL_CreateDirectory(books_dir().c_str());
  g_d.saveFailed = !g_d.book.save(book_path(g_d.book.name));
  g_d.savedNow = !g_d.saveFailed;
  std::fprintf(stderr, "[designer] %s %s: %d jobs changed, %d plays renamed, %d plays changed, %d formations changed\n", g_d.saveFailed ? "could not save" : "saved",
               g_d.book.name.c_str(), int(g_d.book.edits.size()), int(g_d.book.names.size()), g_d.book.changed_plays(), g_d.book.changed_formations());
  if (g_d.own && !g_d.saveFailed) {  // the game runs with these: it reads them with the next game or practice
    NflSettings now;
    nfl_settings_load(&now);
    if (book_in_use(now, g_d.book.name)) return;
    use_book(game_dir_of(&now), now, g_d.book.name, g_d.book.team);
    nfl_settings_save(&now);
    *g_d.s = now;
  }
}

void designer_pick_formation(int f) {
  g_d.formation = f;
  const std::vector<int> ps = g_d.book.formation_plays(f);
  g_d.play = ps.empty() ? -1 : ps[0];
  g_d.player = -1;
}
void designer_pick_side(int side) {
  g_d.side = side;
  for (int f = 0; f < g_d.book.formations(); ++f)
    if (g_d.book.formation_side(f) == side) { designer_pick_formation(f); return; }
}
void designer_open() {
  g_d.open = true;
  g_d.undo.clear();
  g_d.dirty = g_d.saveFailed = g_d.savedNow = false;
  g_d.message.clear();
  g_d.moving = false;
  g_d.dragLook = -1;
  designer_pick_side(plays::kOffense);
}
void push_undo() {
  g_d.undo.push_back({g_d.book.edits, g_d.book.names, g_d.book.spots, g_d.book.made, g_d.book.removed});
  if (g_d.undo.size() > 200) g_d.undo.erase(g_d.undo.begin());
}
void drop_idle_undo() {  // a step that changed nothing
  if (!g_d.undo.empty() && g_d.undo.back() == Designer::State{g_d.book.edits, g_d.book.names, g_d.book.spots, g_d.book.made, g_d.book.removed}) g_d.undo.pop_back();
}
void undo_step() {
  g_d.book.edits = g_d.undo.back().edits;
  g_d.book.names = g_d.undo.back().names;
  g_d.book.spots = g_d.undo.back().spots;
  g_d.book.made = g_d.undo.back().made;
  g_d.book.removed = g_d.undo.back().removed;
  g_d.undo.pop_back();
  g_d.message.clear();
  g_d.dirty = true;
  const std::vector<int> l = g_d.book.formation_plays(g_d.formation);  // the shown play may be gone again
  if (std::find(l.begin(), l.end(), g_d.play) == l.end()) g_d.play = l.empty() ? -1 : l[0], g_d.player = -1;
}
// A plain run for this formation, to be changed.
void new_run() {
  Designer& d = g_d;
  if (const char* why = d.book.why_no_run(d.formation)) { d.message = why; return; }
  push_undo();
  const int n = d.book.add_run(d.formation);
  if (n < 0) { drop_idle_undo(); d.message = "This playbook is full. Reset or remove a play you no longer need."; return; }
  d.play = n;
  d.player = d.book.runner(n);
  d.moving = false;
  d.showPlay = d.dirty = true;
  d.message.clear();
}
// A change of a run (it may touch several players): kept if the book has room for it.
template <class F> void change_run(F&& f) {
  const auto was = g_d.book.edits;
  f(g_d.book);
  if (!g_d.book.room_for(0)) { g_d.book.edits = was; g_d.message = "This playbook is full. Reset a play you no longer need."; return; }
  g_d.message.clear();
  if (g_d.book.edits != was) g_d.dirty = true;
}
// A copy of the shown play, to be changed. It goes to the end of the formation's list.
void new_play() {
  Designer& d = g_d;
  if (const char* why = d.book.full(d.formation)) { d.message = why; return; }
  push_undo();
  const int n = d.book.add_play(d.formation, d.play);
  if (n < 0) { drop_idle_undo(); d.message = "This playbook is full. Reset or remove a play you no longer need."; return; }
  d.play = n;
  d.player = -1;
  d.moving = false;
  d.showPlay = d.dirty = true;
  d.message.clear();
}
void remove_play() {
  Designer& d = g_d;
  if (!d.book.removable(d.formation, d.play)) {
    d.message = d.side == plays::kDefense ? "Every defense keeps at least three front calls and three coverage calls." : "Every formation keeps at least three plays.";
    return;
  }
  push_undo();
  const std::vector<int> l = d.book.formation_plays(d.formation);
  const auto at = std::size_t(std::find(l.begin(), l.end(), d.play) - l.begin());
  d.book.remove_play(d.formation, d.play);
  d.play = at + 1 < l.size() ? l[at + 1] : l[at - 1];
  d.player = -1;
  d.dirty = true;
  d.message.clear();
}
void set_job(int k, const plays::Job& j) {
  const int more = int(j.steps.size()) - (g_d.book.changed(g_d.play, k) ? int(g_d.book.job(g_d.play, k).steps.size()) : 0);
  if (!g_d.book.room_for(more)) { g_d.message = "This playbook is full. Reset a play you no longer need."; return; }
  g_d.message.clear();
  g_d.book.set(g_d.play, k, j);
  g_d.dirty = true;
}

// Can this player's job be changed here?
bool editable(int k) {
  const plays::Job j = g_d.book.job(g_d.play, k);
  if (g_d.side != plays::kOffense) return plays::Book::defense_op(j) != 0;
  if (plays::Book::route_start(j) >= 0 || g_d.book.block_free(g_d.play, k)) return true;
  const int r = g_d.book.runner(g_d.play);
  return r >= 0 && (k == r || (k == 0 && g_d.book.handoff_free(g_d.play)));
}
// Has he a circle to drag in a run: the ball carrier's way, a blocker's block?
bool run_handle(int k) {
  return g_d.side == plays::kOffense && (g_d.book.runner(g_d.play) == k || g_d.book.block_free(g_d.play, k));
}
plays::Vec run_place(int k) {
  return g_d.book.runner(g_d.play) == k ? g_d.book.carry_place(g_d.formation, g_d.play) : g_d.book.block_place(g_d.formation, g_d.play, k);
}
const char* const kBlockNames[plays::kBlockKinds] = {"Drive block", "Zone block", "Hook block", "Pull", "Lead block", "Block downfield"};
const char* const kBlockNotes[plays::kBlockKinds] = {
    "He drives the man in front of him back. Drag the circle to push him to one side.", "He steps that way and takes whoever comes into his area, together with the rest of the line.",
    "He gets around his man and seals him off from the run.", "He leaves the line and runs behind it to the circle, then blocks there.",
    "He runs to the circle ahead of the ball carrier and blocks there.", "He goes upfield and blocks a linebacker or defensive back."};
const char* handoff_name(int kind) {
  static const char* const n[] = {"Handoff", "Toss", "Reverse", "Shovel pass", "Draw", "Counter", "Toss counter", "Sprint draw", "Stretch"};
  return kind >= 0 && kind < 9 ? n[kind] : "Run";
}
std::string player_name(int k) {
  static const char* const line[] = {"Quarterback", "Left tackle", "Right tackle", "Center", "Left guard", "Right guard"};
  if (k <= 5) return line[k];
  const char ic = g_d.book.icon(g_d.formation, k);
  std::string s = g_d.book.can_carry(g_d.formation, k) ? "Back" : "Receiver";
  if (ic) s += std::string(" ") + ic;
  return s;
}

const char* const kDirNames[plays::kDirs] = {"Straight", "Seam (30\xC2\xB0 inside)", "Post (45\xC2\xB0 inside)", "Slant (60\xC2\xB0 inside)", "In", "Out", "Corner (45\xC2\xB0 outside)",
                                              "Comeback", "Curl", "Swing", "Sit, turn out", "Sit, turn in"};

// "12 ft left" as the field shows it (x + is the offence's left).
std::string spot_text(plays::Vec p, bool def) {
  char t[64];
  const int x = int(std::lround(p.x / plays::kFoot)), y = std::abs(int(std::lround(p.y / plays::kFoot)));
  int n = x ? std::snprintf(t, sizeof t, "%d ft %s", std::abs(x), x > 0 ? "left" : "right") : std::snprintf(t, sizeof t, "Over the ball");
  if (y) std::snprintf(t + n, sizeof t - std::size_t(n), ", %d ft %s", y, def ? "deep" : "back");
  else std::snprintf(t + n, sizeof t - std::size_t(n), ", on the line");
  return t;
}
// "12 ft left, 3 ft upfield": where a run or a block goes.
std::string place_text(plays::Vec p) {
  char t[64];
  const int x = int(std::lround(p.x / plays::kFoot)), y = int(std::lround(p.y / plays::kFoot));
  int n = x ? std::snprintf(t, sizeof t, "%d ft %s", std::abs(x), x > 0 ? "left" : "right") : std::snprintf(t, sizeof t, "Over the ball");
  if (y) std::snprintf(t + n, sizeof t - std::size_t(n), ", %d ft %s", std::abs(y), y > 0 ? "upfield" : "back");
  return t;
}
std::string change_text(int plays, int formations) {
  char t[80];
  int n = std::snprintf(t, sizeof t, "%d play%s", plays, plays == 1 ? "" : "s");
  if (formations) n += std::snprintf(t + n, sizeof t - std::size_t(n), " and %d formation%s", formations, formations == 1 ? "" : "s");
  std::snprintf(t + n, sizeof t - std::size_t(n), " changed");
  return t;
}
// Does he have a motion place of his own to show? (Not for the defence: its two are the shifts and move with him.)
bool shows_motion(int k, int look) {
  return g_d.side == plays::kOffense && g_d.book.movable(g_d.formation, k) && g_d.book.has_motion(g_d.formation, k, look);
}

int side_of(plays::Vec s) { return s.x > 15.24f ? 1 : -1; }

// Where each leg ends (the game's play art, 00182110), from the player's spot.
std::vector<plays::Vec> route_points(plays::Vec at, const std::vector<plays::Step>& legs) {
  using namespace plays;
  const int side = side_of(at);
  std::vector<Vec> r{at};
  for (const Step& s : legs) {
    const int d = leg_dir(s);
    const float len = float(leg_feet(s)) * kFoot;
    if (dir_straight(d)) { const Vec v = dir_vec(d, side); at.x += v.x * len; at.y += v.y * len; }
    else if (d == kComeback) { at.x += 61.0f * side; at.y -= 122.0f; }
    else if (d == kCurl) { at.x -= 122.0f * side * 0.75f; at.y -= 61.0f; }
    else if (d == kSitOut) { at.y += len; at.x += 61.0f * side; }
    else if (d == kSitIn) { at.x -= 61.0f * side; at.y -= 122.0f; }
    else if (d == kSwing) at.x += std::clamp(len, -640.0f, 640.0f);  // + = the offence's left (seen in the game)
    r.push_back(at);
  }
  return r;
}

// Whom a man defender covers. The receivers are counted from the left as this field shows them (the offence's left);
// where they really stand depends on the offence's own play, so the five marks behind the line are only an order.
struct ManChoice { int who; const char* name; const char* mark; };
const ManChoice kManChoices[] = {
    {plays::kManAuto, "Automatic", ""},           {10, "Receiver 1 (far left)", ""},  {9, "Receiver 2", ""}, {8, "Receiver 3", ""}, {7, "Receiver 4", ""},
    {6, "Receiver 5 (far right)", ""},            {plays::kManWide, "Nearest wide receiver", "WR"},
    {plays::kManTight, "Nearest tight end", "TE"}, {plays::kManBack, "Nearest back", "RB"},   {plays::kManBest, "Their best receiver", "BEST"}};
const char* man_name(int who) {
  for (const ManChoice& c : kManChoices) if (c.who == who) return c.name;
  return "A set player";  // 1-5, not in any of the game's books
}
const char* man_mark(int who) {
  for (const ManChoice& c : kManChoices) if (c.who == who) return c.mark;
  return "";
}
plays::Vec man_spot(int who) { return {float(who - 8) * 7.0f * plays::kYard, -2.4f * plays::kYard}; }
bool man_counted(int who) { return who >= plays::kManRight && who <= plays::kManLeft; }
// A receiver picked by hand is covered also when a team mate took him first (the backs choose before the others).
void choose_man(plays::Job& j, int who) { plays::Book::set_man(j, who, man_counted(who) || who == plays::kManBest); }

const float kRushTip = -230.0f;  // where a blitz arrow ends, behind the line

void small_button_style() { ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(9 * g_s, 4 * g_s)); }

// ---- The field -------------------------------------------------------------------------------------------------
struct FieldView {
  ImVec2 a, b;        // on screen
  float scale = 1, los = 0;
  float mid = 0;      // the field's middle, from the ball
  float eye = 0;      // what is in the middle of the view
  ImVec2 to(plays::Vec v) const { return ImVec2((a.x + b.x) * 0.5f - (v.x - eye) * scale, los - v.y * scale); }
  plays::Vec from(ImVec2 p) const { return {((a.x + b.x) * 0.5f - p.x) / scale + eye, (los - p.y) / scale}; }
};
FieldView field_view(ImVec2 a, ImVec2 b) {
  FieldView v;
  v.a = a; v.b = b;
  const float back = g_d.side == plays::kDefense ? 4.0f : 9.5f;             // yards shown behind the line
  const float deep = g_d.side == plays::kDefense ? 33.0f : 28.0f;
  v.scale = std::min((b.x - a.x) / (37.0f * plays::kYard), (b.y - a.y) / ((back + deep) * plays::kYard));
  v.los = b.y - back * plays::kYard * v.scale;
  return v;
}

void arrow(ImDrawList* dl, ImVec2 a, ImVec2 b, ImU32 c, float w) {
  const float dx = b.x - a.x, dy = b.y - a.y, n = std::sqrt(dx * dx + dy * dy);
  if (n < 1) return;
  const float ux = dx / n, uy = dy / n, s = 9 * g_s;
  dl->AddLine(a, ImVec2(b.x - ux * s * 0.6f, b.y - uy * s * 0.6f), c, w);
  dl->AddTriangleFilled(b, ImVec2(b.x - ux * s - uy * s * 0.6f, b.y - uy * s + ux * s * 0.6f),
                        ImVec2(b.x - ux * s + uy * s * 0.6f, b.y - uy * s - ux * s * 0.6f), c);
}

void draw_field_lines(ImDrawList* dl, const FieldView& v) {
  dl->AddRectFilled(v.a, v.b, U32(Rgb(0x1d, 0x4f, 0x27)));
  ImFont* f = pick(g_bold, kBodySizes, 13 * g_s);
  for (int y = -15; y <= 110; y += 5) {
    const float sy = v.los - y * plays::kYard * v.scale;
    if (sy < v.a.y || sy > v.b.y) continue;
    dl->AddLine(ImVec2(v.a.x, sy), ImVec2(v.b.x, sy), U32(y == 0 ? kGold : Rgb(255, 255, 255, 0.28f)), (y == 0 ? 2.5f : 1.2f) * g_s);
    if (y > 0) {
      char t[8];
      std::snprintf(t, sizeof t, "%d", y);
      text_at(dl, f, ImVec2(v.a.x + 6 * g_s, sy - f->FontSize - 1), Rgb(255, 255, 255, 0.55f), t);
    }
  }
  for (int y = -15; y <= 110; ++y) {  // hash marks (the Xbox game's NFL hashes: 18.5 feet apart)
    const float sy = v.los - y * plays::kYard * v.scale;
    if (sy < v.a.y || sy > v.b.y) continue;
    for (int s : {-1, 1}) {
      const float sx = v.to({v.mid + s * 9.25f * plays::kFoot, 0}).x;
      dl->AddLine(ImVec2(sx - 4 * g_s, sy), ImVec2(sx + 4 * g_s, sy), U32(Rgb(255, 255, 255, 0.3f)), 1.0f * g_s);
    }
  }
}

ImU32 job_color(int k, bool sel) {
  if (sel) return U32(kGold);
  return U32(g_d.book.changed(g_d.play, k) ? Rgb(0x7f, 0xe0, 0xff) : Rgb(0xff, 0xff, 0xff, 0.88f));
}

#include "play_tester.inc"

void designer_field(ImVec2 a, ImVec2 b) {
  using namespace plays;
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const bool live = g_t.live;
  const FieldView v = live ? live_view(a, b) : field_view(a, b);
  ImGui::SetCursorScreenPos(a);
  ImGui::InvisibleButton("##field", ImVec2(b.x - a.x, b.y - a.y));
  const bool hover = !live && ImGui::IsItemHovered(), pressed = !live && ImGui::IsItemActivated();
  dl->PushClipRect(a, b, true);
  draw_field_lines(dl, v);
  if (g_d.play < 0) { dl->PopClipRect(); return; }
  const ImVec2 m = ImGui::GetIO().MousePos;
  auto near_to = [&](ImVec2 p, float r) { const float dx = p.x - m.x, dy = p.y - m.y; return dx * dx + dy * dy < r * r; };
  const float dot = std::clamp(46.0f * v.scale, 8 * g_s, 13 * g_s);

  // Moving players: the selected player's motion places first, then the nearest player who can move.
  if (g_d.moving) {
    Book& bk = g_d.book;
    const int f = g_d.formation;
    if (pressed) {
      int look = -1;
      for (int l = Book::kMotionA; l <= Book::kMotionB && g_d.player >= 0; ++l)
        if (shows_motion(g_d.player, l) && near_to(v.to(bk.spot(f, g_d.player, l)), 14 * g_s)) look = l;
      if (look < 0) {
        int best = -1;
        float bd = 22 * g_s * 22 * g_s;
        for (int k = 0; k < kPlayers; ++k) {
          const ImVec2 p = v.to(bk.spot(f, k));
          const float dx = p.x - m.x, dy = p.y - m.y;
          if (dx * dx + dy * dy < bd) bd = dx * dx + dy * dy, best = k;
        }
        g_d.player = best;
        if (best >= 0 && bk.movable(f, best)) look = Book::kLineUp;
      }
      if (look >= 0) {
        push_undo();
        g_d.dragLook = look;
        g_d.dragFrom = bk.spots_of(f, g_d.player);
        const Vec at = bk.spot(f, g_d.player, look), w = v.from(m);
        g_d.dragOff = {at.x - w.x, at.y - w.y};
      }
    }
    if (g_d.dragLook >= 0 && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      g_d.dragLook = -1;
      drop_idle_undo();
    } else if (g_d.dragLook >= 0 && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 3 * g_s)) {
      const Vec w = v.from(m), to = bk.fit_spot(f, {w.x + g_d.dragOff.x, w.y + g_d.dragOff.y});
      const Vec was = bk.spot(f, g_d.player, g_d.dragLook);
      if ((to.x != was.x || to.y != was.y) && bk.spot_free(f, g_d.player, to))
        bk.set_spot(f, g_d.player, g_d.dragLook, to, g_d.dragFrom), g_d.dirty = true;
    }
  }

  // The selected player's handles first, then the players.
  bool given = g_d.moving;
  if (pressed && !given && g_d.side == kDefense && g_d.player >= 0 && editable(g_d.player)) {
    Job j = g_d.book.job(g_d.play, g_d.player);
    for (int who = kManRight; who <= kManLeft && !given && Book::defense_op(j) == kOpMan; ++who)
      if (near_to(v.to(man_spot(who)), 15 * g_s)) {
        given = true;
        if (!Book::man_only(j) || man_who(j.steps.back()) != who) push_undo(), choose_man(j, who), set_job(g_d.player, j);
      }
  }
  if (pressed && !given) {
    int hit = -1;
    if (g_d.player >= 0 && editable(g_d.player)) {
      const Job j = g_d.book.job(g_d.play, g_d.player);
      const Vec at = g_d.book.spot(g_d.formation, g_d.player);
      if (run_handle(g_d.player)) {
        const Vec c = run_place(g_d.player);
        if (near_to(v.to(c), 16 * g_s)) {
          hit = 0;
          const Vec w = v.from(m);
          g_d.dragOff = {c.x - w.x, c.y - w.y};
        }
      } else if (g_d.side == kOffense) {
        const auto pts = route_points(at, Book::legs(j));
        const auto legs = Book::legs(j);
        for (std::size_t i = legs.size(); i-- > 0 && hit < 0;)
          if (dir_straight(leg_dir(legs[i])) && near_to(v.to(pts[i + 1]), 14 * g_s)) {
            hit = int(i);
            const Vec w = v.from(m);
            g_d.dragOff = {pts[i + 1].x - w.x, pts[i + 1].y - w.y};
          }
      } else {
        const Step& s = j.steps.back();
        const Vec c = Book::defense_op(j) == kOpZone ? Vec{zone_left(s) * kFoot, zone_deep(s) * kFoot} : Vec{lane_x(rush_lane(s)), kRushTip};
        if (Book::defense_op(j) != kOpMan && near_to(v.to(c), 18 * g_s)) {
          hit = 0;
          const Vec w = v.from(m);
          g_d.dragOff = {c.x - w.x, c.y - w.y};
        }
      }
    }
    if (hit >= 0) { g_d.drag = hit; push_undo(); }
    else {
      int best = -1;
      float bd = 22 * g_s * 22 * g_s;
      for (int k = 0; k < kPlayers; ++k) {
        const ImVec2 p = v.to(g_d.book.spot(g_d.formation, k));
        const float dx = p.x - m.x, dy = p.y - m.y;
        if (dx * dx + dy * dy < bd) bd = dx * dx + dy * dy, best = k;
      }
      g_d.player = best;
    }
  }
  if (g_d.drag >= 0) {
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
      g_d.drag = -1;
      drop_idle_undo();
    } else if (g_d.player >= 0 && (ImGui::IsMouseDragging(ImGuiMouseButton_Left, 3 * g_s))) {
      Vec w = v.from(m);
      w.x += g_d.dragOff.x; w.y += g_d.dragOff.y;
      Job j = g_d.book.job(g_d.play, g_d.player);
      if (run_handle(g_d.player)) {
        const int f = g_d.formation, p = g_d.play, k = g_d.player;
        const Vec to{std::clamp(w.x, -52 * kFoot, 52 * kFoot), std::clamp(w.y, -24 * kFoot, 60 * kFoot)};
        const int x = int(std::lround(to.x / kFoot)), y = int(std::lround(to.y / kFoot));
        const Vec is = run_place(k);
        if (x != int(std::lround(is.x / kFoot)) || y != int(std::lround(is.y / kFoot)))
          change_run([&](Book& b) { if (b.runner(p) == k) b.set_carry(p, x, y); else b.set_block_place(f, p, k, to); });
        j = g_d.book.job(p, k);
      } else if (g_d.side == kOffense) {  // the nearest direction the game knows, whole yards
        const Vec at = g_d.book.spot(g_d.formation, g_d.player);
        auto legs = Book::legs(j);
        const Vec from = route_points(at, legs)[std::size_t(g_d.drag)];
        const float dx = w.x - from.x, dy = w.y - from.y;
        int best = 0;
        float bl = 0, bd = 1e30f;
        for (int d = kUp; d <= kCorner; ++d) {
          const Vec u = dir_vec(d, side_of(at));
          const float len = std::max(dx * u.x + dy * u.y, 0.0f), ex = dx - u.x * len, ey = dy - u.y * len;
          if (ex * ex + ey * ey < bd) bd = ex * ex + ey * ey, best = d, bl = len;
        }
        const int yards = std::clamp(int(std::lround(bl / kYard)), 1, 40);
        set_leg(legs[std::size_t(g_d.drag)], best, yards * 3);
        Book::set_legs(j, legs);
      } else if (Book::defense_op(j) == kOpZone) {
        Book::set_zone(j, int(std::lround(w.x / kYard)) * 3, int(std::lround(w.y / kYard)) * 3);
      } else if (Book::defense_op(j) == kOpRush) {
        Book::set_rush(j, lane_at(w.x));
      }
      if (!(j == g_d.book.job(g_d.play, g_d.player))) set_job(g_d.player, j);
    }
  }

  // zones under everything else
  if (g_d.side == kDefense)
    for (int k = 0; k < kPlayers; ++k) {
      const Job j = g_d.book.job(g_d.play, k);
      if (Book::defense_op(j) != kOpZone) continue;
      const Step& s = j.steps.back();
      const bool sel = k == g_d.player;
      const int deep = zone_deep(s);
      const ImVec2 c = v.to({zone_left(s) * kFoot, deep * kFoot}), r(float(deep >= 40 ? 6.5 : 4.5) * kYard * v.scale, float(deep >= 40 ? 4.0 : 2.8) * kYard * v.scale);
      const ImVec4 base = deep >= 40 ? Rgb(0x3b, 0x7d, 0xd8, sel ? 0.55f : 0.30f) : Rgb(0xe0, 0xc0, 0x30, sel ? 0.50f : 0.26f);
      dl->AddEllipseFilled(c, r, U32(base), 0, 40);
      dl->AddEllipse(c, r, job_color(k, sel), 0, 40, (sel ? 2.4f : 1.2f) * g_s);
    }

  ImFont* f = pick(g_bold, kBodySizes, 13 * g_s);
  // the receivers in their order, when somebody covers man to man
  if (g_d.side == kDefense) {
    bool any = false, choosing = false;
    for (int k = 0; k < kPlayers; ++k) {
      const Job j = g_d.book.job(g_d.play, k);
      if (Book::defense_op(j) != kOpMan) continue;
      choosing |= k == g_d.player;
      any |= k == g_d.player || man_counted(man_who(j.steps.back()));
    }
    for (int who = kManRight; any && who <= kManLeft; ++who) {
      const ImVec2 q = v.to(man_spot(who));
      const float h = 9 * g_s;
      dl->AddRectFilled(ImVec2(q.x - h, q.y - h), ImVec2(q.x + h, q.y + h), U32(Rgb(0x1c, 0x3f, 0x86)), 3 * g_s);
      dl->AddRect(ImVec2(q.x - h, q.y - h), ImVec2(q.x + h, q.y + h), U32(choosing ? kGold : Rgb(255, 255, 255, 0.6f)), 3 * g_s, 0, (choosing ? 1.8f : 1.0f) * g_s);
      const char t[2] = {char('0' + 11 - who), 0};
      const ImVec2 ts = f->CalcTextSizeA(f->FontSize, FLT_MAX, 0, t);
      text_at(dl, f, ImVec2(q.x - ts.x * 0.5f, q.y - ts.y * 0.5f), kWhite, t);
      if (hover && choosing && near_to(q, 15 * g_s)) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    }
  }
  for (int pass = 0; pass < 2; ++pass)  // the selected player last, on top
    for (int k = 0; k < kPlayers; ++k) {
      const bool sel = k == g_d.player;
      if (sel != (pass == 1)) continue;
      const Job j = g_d.book.job(g_d.play, k);
      const Vec at = g_d.book.spot(g_d.formation, k);
      const ImVec2 p = v.to(at);
      const ImU32 c = job_color(k, sel);
      const float w = (sel ? 3.4f : 2.2f) * g_s;
      if (g_d.side == kOffense) {
        const auto legs = Book::all_legs(j);
        const auto pts = route_points(at, legs);
        for (std::size_t i = 0; i < legs.size(); ++i) {
          const ImVec2 s0 = v.to(pts[i]), s1 = v.to(pts[i + 1]);
          if (i + 1 == legs.size()) arrow(dl, s0, s1, c, w);
          else dl->AddLine(s0, s1, c, w);
          if (sel && !g_d.moving && dir_straight(leg_dir(legs[i])) && editable(k)) {
            dl->AddCircleFilled(s1, 6.5f * g_s, U32(kBg));
            dl->AddCircle(s1, 6.5f * g_s, c, 0, 2.4f * g_s);
          }
        }
        const bool blocks = legs.empty() && k != 0 && g_d.book.block_free(g_d.play, k), runs = g_d.book.runner(g_d.play) == k;
        if (runs) {  // to the quarterback, to the place, upfield
          const Vec to = run_place(k), qb = g_d.book.spot(g_d.formation, 0);
          const ImU32 rc = sel ? c : g_d.book.changed(g_d.play, k) ? c : U32(Rgb(0xff, 0x8a, 0x5e));
          const float wide = (sel ? 4.0f : 3.2f) * g_s;
          ImVec2 from = p;
          if (const int h = g_d.book.handoff(g_d.play); k && h != kToss && h != kTossCounter) {
            from = v.to({qb.x + (to.x > 0 ? 2.5f : -2.5f) * kFoot, std::max(qb.y - 5 * kFoot, at.y + 3 * kFoot)});
            dl->AddLine(p, from, rc, wide);
          }
          const ImVec2 c0 = v.to(to), c1 = v.to({to.x, std::max(to.y, 0.0f) + 5 * kYard});
          dl->AddLine(from, c0, rc, wide);
          arrow(dl, c0, c1, rc, wide);
          if (sel && !g_d.moving) dl->AddCircleFilled(c0, 7 * g_s, U32(kBg)), dl->AddCircle(c0, 7 * g_s, c, 0, 2.4f * g_s);
        } else if (blocks) {  // to the block, a bar across its end
          const Vec to = run_place(k);
          const ImVec2 e = v.to(to);
          float dx = e.x - p.x, dy = e.y - p.y;
          const float n = std::sqrt(dx * dx + dy * dy);
          if (n > dot) {
            dx /= n; dy /= n;
            const ImU32 bc = sel || g_d.book.changed(g_d.play, k) ? c : U32(Rgb(255, 255, 255, 0.6f));
            const bool deep = block_kind(j.steps.back()) == kDownfield;
            dl->AddLine(ImVec2(p.x + dx * dot, p.y + dy * dot), e, deep && !sel ? U32(Rgb(255, 255, 255, 0.35f)) : bc, 2 * g_s);
            dl->AddLine(ImVec2(e.x - dy * 7 * g_s, e.y + dx * 7 * g_s), ImVec2(e.x + dy * 7 * g_s, e.y - dx * 7 * g_s), deep && !sel ? U32(Rgb(255, 255, 255, 0.35f)) : bc, 2.4f * g_s);
          }
          if (sel && !g_d.moving) dl->AddCircleFilled(e, 6 * g_s, U32(kBg)), dl->AddCircle(e, 6 * g_s, c, 0, 2.2f * g_s);
        } else if (legs.empty() && k != 0) {  // blocks for a pass: a short bar in front of him
          dl->AddLine(ImVec2(p.x, p.y - dot), ImVec2(p.x, p.y - dot - 8 * g_s), U32(Rgb(255, 255, 255, 0.45f)), 2 * g_s);
          dl->AddLine(ImVec2(p.x - 6 * g_s, p.y - dot - 8 * g_s), ImVec2(p.x + 6 * g_s, p.y - dot - 8 * g_s), U32(Rgb(255, 255, 255, 0.45f)), 2 * g_s);
        }
      } else {
        const int op = Book::defense_op(j);
        if (op == kOpRush) {
          const float lx = rush_lane(j.steps.back()) <= 16 ? lane_x(rush_lane(j.steps.back())) : at.x;
          const ImVec2 q = v.to({lx, 0}), e = v.to({lx, kRushTip});
          const ImU32 red = sel ? c : g_d.book.changed(g_d.play, k) ? c : U32(Rgb(0xff, 0x6a, 0x5e));
          dl->AddLine(p, q, red, w);
          arrow(dl, q, e, red, w);
        } else if (op == kOpZone) {
          const Step& s = j.steps.back();
          dl->AddLine(p, v.to({zone_left(s) * kFoot, zone_deep(s) * kFoot}), c, w * 0.7f);
        } else if (op == kOpMan) {
          const int who = man_who(j.steps.back());
          if (man_counted(who)) {
            const ImVec2 q = v.to(man_spot(who));
            const float dx = q.x - p.x, dy = q.y - p.y, n = std::max(std::sqrt(dx * dx + dy * dy), 1.0f);
            dl->AddLine(p, ImVec2(q.x - dx / n * 11 * g_s, q.y - dy / n * 11 * g_s), c, w * 0.7f);
          } else if (const char* t = man_mark(who); *t) {
            const ImVec2 ts = f->CalcTextSizeA(f->FontSize, FLT_MAX, 0, t);
            text_at(dl, f, ImVec2(p.x - ts.x * 0.5f, p.y - dot - ts.y - 2 * g_s), sel ? kGold : Rgb(255, 255, 255, 0.8f), t);
          }
        }
      }
      for (int l = Book::kMotionA; l <= Book::kMotionB && g_d.moving && sel; ++l)  // where he goes in motion
        if (shows_motion(k, l)) {
          const ImVec2 q = v.to(g_d.book.spot(g_d.formation, k, l));
          const float dx = q.x - p.x, dy = q.y - p.y, n = std::sqrt(dx * dx + dy * dy);
          for (float s = dot; s + 5 * g_s < n - 7 * g_s; s += 10 * g_s)
            dl->AddLine(ImVec2(p.x + dx / n * s, p.y + dy / n * s), ImVec2(p.x + dx / n * (s + 5 * g_s), p.y + dy / n * (s + 5 * g_s)), U32(kGold), 1.8f * g_s);
          dl->AddCircleFilled(q, 7 * g_s, U32(kBg));
          dl->AddCircle(q, 7 * g_s, U32(kGold), 0, 2.0f * g_s);
        }
      const char icon[2] = {g_d.side == kOffense ? g_d.book.icon(g_d.formation, k) : '\0', 0};
      const bool can = g_d.moving ? g_d.book.movable(g_d.formation, k) : editable(k);
      const ImVec4 fill = sel ? kRed : can ? (g_d.side == kOffense ? Rgb(0x1c, 0x3f, 0x86) : Rgb(0x7a, 0x1a, 0x1a)) : Rgb(0x40, 0x46, 0x4e);
      dl->AddCircleFilled(p, dot, U32(fill));
      dl->AddCircle(p, dot, !sel && g_d.moving && g_d.book.spot_changed(g_d.formation, k) ? U32(Rgb(0x7f, 0xe0, 0xff)) : c, 0, 1.6f * g_s);
      const char* t = icon[0] ? icon : g_d.side == kOffense ? (k == 0 ? "QB" : "") : Book::defense_op(j) == kOpMan ? "M" : "";
      if (*t) {
        const ImVec2 ts = f->CalcTextSizeA(f->FontSize, FLT_MAX, 0, t);
        text_at(dl, f, ImVec2(p.x - ts.x * 0.5f, p.y - ts.y * 0.5f), kWhite, t);
      }
    }
  if (live) draw_live(dl, v);
  // what the held line comes to
  if ((g_d.drag >= 0 || g_d.dragLook >= 0) && g_d.player >= 0) {
    char t[64] = "";
    const Job j = g_d.book.job(g_d.play, g_d.player);
    if (g_d.dragLook >= 0) {
      std::snprintf(t, sizeof t, "%s", spot_text(g_d.book.spot(g_d.formation, g_d.player, g_d.dragLook), g_d.side == kDefense).c_str());
    } else if (run_handle(g_d.player)) {
      std::snprintf(t, sizeof t, "%s", place_text(run_place(g_d.player)).c_str());
    } else if (g_d.side == kOffense) {
      const auto l = Book::legs(j);
      if (g_d.drag < int(l.size())) std::snprintf(t, sizeof t, "%s, %d yd", kDirNames[leg_dir(l[std::size_t(g_d.drag)])], leg_feet(l[std::size_t(g_d.drag)]) / 3);
    } else if (Book::defense_op(j) == kOpZone) {
      const Step& s = j.steps.back();
      std::snprintf(t, sizeof t, "%s, %d yd deep", zone_kind(zone_left(s), zone_deep(s)).name, zone_deep(s) / 3);
    }
    if (*t) {
      const ImVec2 ts = f->CalcTextSizeA(f->FontSize, FLT_MAX, 0, t);
      const ImVec2 q(std::clamp(m.x + 16 * g_s, a.x, b.x - ts.x - 14 * g_s), std::max(m.y - 26 * g_s, a.y));
      dl->AddRectFilled(q, ImVec2(q.x + ts.x + 12 * g_s, q.y + ts.y + 6 * g_s), U32(Rgb(0, 0, 0, 0.8f)), 3 * g_s);
      text_at(dl, f, ImVec2(q.x + 6 * g_s, q.y + 3 * g_s), kWhite, t);
    }
  }
  if (hover && g_d.drag < 0) {
    bool over = false;
    for (int k = 0; k < kPlayers && !over; ++k) over = near_to(v.to(g_d.book.spot(g_d.formation, k)), 14 * g_s);
    if (over) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
  }
  dl->PopClipRect();
}

// ---- The play's name, on top of the panel -----------------------------------------------------------------------
void designer_name() {
  Designer& d = g_d;
  ImGui::TextColored(kGold, "PLAY NAME");
  ImGui::PushID(d.play);
  if (d.typing != d.play) std::snprintf(d.playName, sizeof d.playName, "%s", d.book.play_name(d.play).c_str());
  ImGui::SetNextItemWidth(-1);
  const bool typed = ImGui::InputTextWithHint("##playname", d.book.stored_name(d.play).c_str(), d.playName, sizeof d.playName,
                                              ImGuiInputTextFlags_CallbackCharFilter | ImGuiInputTextFlags_AutoSelectAll,
                                              [](ImGuiInputTextCallbackData* c) -> int { return !plays::Book::name_char(c->EventChar); });
  if (ImGui::IsItemActivated()) push_undo();
  if (typed) {
    const std::string was = d.book.play_name(d.play);
    d.message.clear();
    if (!d.book.set_name(d.play, d.playName)) d.message = "No room for more long names. Shorten or reset one.";
    else if (d.book.play_name(d.play) != was) d.dirty = true;
  }
  d.typing = ImGui::IsItemActive() ? d.play : -1;
  if (ImGui::IsItemDeactivated()) drop_idle_undo();
  ImGui::PopID();
  if (d.book.is_new(d.play)) {
    if (d.book.from_nothing(d.play)) note("Your own run.");
    else note(("Your own play, copied from " + d.book.stored_name(d.book.base(d.play)) + ".").c_str());
    if (d.book.play_name(d.play).size() > 20) note("Over 20 letters: the ends may be cut off on the game's play card.");
  } else if (d.book.renamed(d.play)) {
    if (d.book.play_name(d.play).size() > 20) note("Over 20 letters: the ends may be cut off on the game's play card.");
    note(("Was: " + d.book.stored_name(d.play)).c_str());
    if (ImGui::Button("ORIGINAL NAME", ImVec2(-1, 0))) push_undo(), d.book.set_name(d.play, ""), d.dirty = true;
  }
  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();
}

// ---- The panel while players are moved --------------------------------------------------------------------------
void spots_panel() {
  using namespace plays;
  Designer& d = g_d;
  const int f = d.formation, k = d.player;
  const int n = int(d.book.formation_plays(f).size());
  ImGui::PushTextWrapPos(ImGui::GetContentRegionMax().x);
  ImGui::TextColored(kGold, "MOVING PLAYERS");
  char t[96];
  std::snprintf(t, sizeof t, "This moves them in all %d plays of %s.", n, d.book.formation_name(f).c_str());
  note(t);
  ImGui::Spacing();
  if (k < 0) {
    ImGui::TextColored(kWhite, "Drag a player");
    note(d.side == kOffense ? "Blue players can move. The quarterback and the five linemen stay where they are."
                            : "Every defender can move. Before the snap the game still shifts some of them to face the receivers they cover.");
  } else {
    const char ic = d.side == kOffense ? d.book.icon(f, k) : 0;
    char who[48];
    if (ic) std::snprintf(who, sizeof who, "RECEIVER %c", ic);
    else std::snprintf(who, sizeof who, "%s", d.side == kDefense ? "DEFENDER" : k == 0 ? "QUARTERBACK" : k <= 5 ? "LINEMAN" : "BACK");
    ImGui::PushFont(pick(g_bold, kBodySizes, 18 * g_s));
    ImGui::TextUnformatted(who);
    ImGui::PopFont();
    if (!d.book.movable(f, k)) note("He stays: the snap and the blocking are made for his place.");
    else {
      ImGui::TextColored(kGold, "LINES UP");
      ImGui::TextUnformatted(spot_text(d.book.spot(f, k), d.side == kDefense).c_str());
      bool motion = false;
      for (int l : {int(Book::kMotionA), int(Book::kMotionB)}) motion |= shows_motion(k, l);
      if (motion) note("The gold circles are where he goes when you send him in motion. Drag them too.");
      if (d.book.spot_changed(f, k) && ImGui::Button("RESET THIS PLAYER", ImVec2(-1, 0))) push_undo(), d.book.reset_spot(f, k), d.dirty = true;
    }
  }
  if (d.side == kOffense && d.book.formation_changed(f) && d.book.on_line(f) != 7) {
    std::snprintf(t, sizeof t, "%d players are on the line. Football rules want seven; the game doesn't call it.", d.book.on_line(f));
    ImGui::TextColored(kGold, "%s", t);
  }
  if (d.book.formation_changed(f) && ImGui::Button("RESET FORMATION", ImVec2(-1, 0))) push_undo(), d.book.reset_formation(f), d.dirty = true;
  if (!d.message.empty()) ImGui::TextColored(kGold, "%s", d.message.c_str());
  ImGui::PopTextWrapPos();
}

// ---- Runs: how the back gets the ball, who he is, whom he follows ------------------------------------------------
void run_panel(int k) {
  using namespace plays;
  Designer& d = g_d;
  const int f = d.formation, p = d.play, r = d.book.runner(p), kind = d.book.handoff(p);
  const bool free = d.book.handoff_free(p);
  if (r > 0) {
    ImGui::TextColored(kGold, "HOW HE GETS THE BALL");
    if (free) {
      ImGui::SetNextItemWidth(-1);
      if (ImGui::BeginCombo("##how", handoff_name(kind))) {
        for (int n : {int(kHandoff), int(kToss), int(kStretch), int(kCounter), int(kDraw)})
          if (ImGui::Selectable(handoff_name(n), n == kind) && n != kind) push_undo(), change_run([&](Book& b) { b.set_handoff(p, n); });
        ImGui::EndCombo();
      }
      note(kind == kToss ? "The quarterback pitches it to him on the way outside." : kind == kDraw ? "The quarterback drops back as if to pass, then hands it over."
           : kind == kCounter ? "The back waits a moment and steps the other way first." : kind == kStretch ? "The quarterback runs out with him. For runs around the end." : "The quarterback hands it to him behind the line.");
      std::vector<int> can;
      for (int n = 6; n < kPlayers; ++n) if (n == r || d.book.can_carry(f, n)) can.push_back(n);
      if (can.size() > 1) {
        ImGui::TextColored(kGold, "BALL CARRIER");
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##carrier", player_name(r).c_str())) {
          for (int n : can) {
            ImGui::PushID(n);
            if (ImGui::Selectable(player_name(n).c_str(), n == r) && n != r) {
              push_undo();
              change_run([&](Book& b) { b.set_runner(f, p, n); });
              if (d.book.runner(p) == n && d.player == r) d.player = n;
            }
            ImGui::PopID();
          }
          ImGui::EndCombo();
        }
      }
    } else ImGui::TextColored(kWhite, "%s", handoff_name(kind));
  }
  if (k != r || d.book.runner(p) != r) return;
  ImGui::TextColored(kGold, "RUNS TO");
  const Step c = d.book.job(p, r).steps.back();
  const int after = carry_follows(c);
  ImGui::TextUnformatted(place_text(d.book.carry_place(f, p)).c_str());
  note("Drag the circle. From there he turns upfield. When you run with him yourself, you can go where you like.");
  ImGui::TextColored(kGold, "FOLLOWS");
  ImGui::SetNextItemWidth(-1);
  if (ImGui::BeginCombo("##follow", after < 0 ? "Nobody" : player_name(after).c_str(), ImGuiComboFlags_HeightLargest)) {
    if (ImGui::Selectable("Nobody", after < 0) && after >= 0) {
      const Vec at = d.book.carry_place(f, p);
      push_undo();
      change_run([&](Book& b) { b.set_carry(p, int(std::lround(at.x / kFoot)), int(std::lround(at.y / kFoot))); });
    }
    for (int n = 1; n < kPlayers; ++n) {
      if (n == r || !d.book.block_free(p, n)) continue;
      ImGui::PushID(n);
      if (ImGui::Selectable(player_name(n).c_str(), n == after) && n != after) push_undo(), change_run([&](Book& b) { b.set_follow(p, n); b.fit_hole(f, p); });
      ImGui::PopID();
    }
    ImGui::EndCombo();
  }
  if (after >= 0) note("He runs behind this player's block. Move the block and the run moves with it.");
}
void block_panel(int k) {
  using namespace plays;
  Designer& d = g_d;
  const int f = d.formation, p = d.play, kind = block_kind(d.book.job(p, k).steps.back());
  ImGui::TextColored(kGold, "BLOCK");
  ImGui::SetNextItemWidth(-1);
  if (ImGui::BeginCombo("##block", kBlockNames[kind], ImGuiComboFlags_HeightLargest)) {
    for (int n = 0; n < kBlockKinds; ++n)
      if (ImGui::Selectable(kBlockNames[n], n == kind) && n != kind) push_undo(), change_run([&](Book& b) { b.set_block(f, p, k, n, b.run_side(f, p)); });
    ImGui::EndCombo();
  }
  const int now = block_kind(d.book.job(p, k).steps.back());
  if (now == kPull || now == kLead) ImGui::TextUnformatted(place_text(run_place(k)).c_str());
  note(kBlockNotes[now]);
}

// ---- The panel at the right: the chosen player ------------------------------------------------------------------
void designer_panel() {
  using namespace plays;
  Designer& d = g_d;
  if (d.moving && d.play >= 0) { spots_panel(); return; }
  ImGui::PushTextWrapPos(ImGui::GetContentRegionMax().x);
  if (d.play < 0) { note("Pick a play on the left."); ImGui::PopTextWrapPos(); return; }
  designer_name();
  if (d.player < 0) {
    ImGui::TextColored(kWhite, "Click a player");
    note(d.side == kOffense && d.book.is_run(d.play) ? "This is a run. Click the ball carrier to change where he runs, or a blocker to change his block."
         : d.side == kOffense ? "Blue players run routes: click one, then drag the circles on the route."
                            : "Red players have a job in this call: click one to send him on a rush, give him a zone or choose the receiver he covers.");
    if (d.side == kDefense)
      note("A defense in the game is a front call plus a coverage call. The grey players get their job from the other one.");
  } else {
    const int k = d.player;
    Job j = d.book.job(d.play, k);
    const char ic = d.side == kOffense ? d.book.icon(d.formation, k) : 0;
    char who[48];
    if (d.side == kOffense && d.book.runner(d.play) == k) std::snprintf(who, sizeof who, "BALL CARRIER");
    else if (d.side == kOffense && d.book.is_run(d.play)) {
      std::snprintf(who, sizeof who, "%s", player_name(k).c_str());
      for (char* c = who; *c; ++c) *c = char(std::toupper(static_cast<unsigned char>(*c)));
    } else if (ic) std::snprintf(who, sizeof who, "RECEIVER %c", ic);
    else if (d.side == kDefense) std::snprintf(who, sizeof who, "DEFENDER");
    else std::snprintf(who, sizeof who, "%s", k == 0 ? "QUARTERBACK" : k <= 5 ? "LINEMAN" : "BACK");
    ImGui::PushFont(pick(g_bold, kBodySizes, 18 * g_s));
    ImGui::TextUnformatted(who);
    ImGui::PopFont();
    if (!editable(k)) {
      note(d.side == kOffense && !Book::all_legs(j).empty() ? "He blocks first or pauses on his route. That kind of route can't be changed yet."
           : d.side == kOffense && d.book.is_run(d.play) ? (d.book.runner(d.play) < 0 ? "This is a trick play with more than one ball carrier. The ball's way can't be changed, only the blocks."
                                                                                      : "This part of the run can't be changed.")
           : d.side == kOffense ? "He passes or protects the passer. In a pass play only the routes can be changed."
                              : "His job comes from the other half of the defense (the front or the coverage call).");
    } else if (d.side == kOffense && Book::route_start(j) < 0) {
      if (d.book.block_free(d.play, k)) block_panel(k);
      else run_panel(k);
    } else if (d.side == kOffense) {
      auto legs = Book::legs(j);
      bool ch = false;
      for (std::size_t i = 0; i < legs.size() && !ch; ++i) {
        ImGui::PushID(int(i));
        const int dir = leg_dir(legs[i]);
        ImGui::SetNextItemWidth(-ImGui::GetFrameHeight() - ImGui::GetStyle().ItemSpacing.x);
        const char* shown = dir == kSwing ? (leg_feet(legs[i]) > 0 ? "Swing left" : "Swing right") : kDirNames[std::min(dir, int(kDirs) - 1)];
        if (ImGui::BeginCombo("##dir", shown, ImGuiComboFlags_HeightLargest)) {
          const bool last = i + 1 == legs.size();
          for (int n = 0; n < kDirs; ++n) {
            if (n == kSwing) {
              if (last && i == 0 && ImGui::Selectable("Swing left")) push_undo(), set_leg(legs[i], kSwing, +63), ch = true;
              if (last && i == 0 && ImGui::Selectable("Swing right")) push_undo(), set_leg(legs[i], kSwing, -63), ch = true;
              continue;
            }
            if (!dir_straight(n) && !last) continue;  // the turns end a route
            if (ImGui::Selectable(kDirNames[n], n == dir) && n != dir) {
              static const int usual[kDirs] = {0, 0, 0, 0, 0, 0, 0, 3, 30, 0, 3, 6};
              push_undo();
              const int feet = dir_straight(n) ? (dir_straight(dir) ? leg_feet(legs[i]) : 30) : usual[n];
              set_leg(legs[i], n, feet);
              ch = true;
            }
          }
          ImGui::EndCombo();
        }
        if (legs.size() > 1) {
          ImGui::SameLine();
          if (ImGui::Button("x", ImVec2(ImGui::GetFrameHeight(), 0))) {
            push_undo();
            legs.erase(legs.begin() + std::ptrdiff_t(i));
            ch = true;
          }
        }
        if (!ch && dir_straight(dir)) {
          int yards = int(std::lround(leg_feet(legs[i]) / 3.0));
          ImGui::SetNextItemWidth(-1);
          const bool moved = ImGui::SliderInt("##yd", &yards, 1, 40, "%d yards", ImGuiSliderFlags_AlwaysClamp);
          if (ImGui::IsItemActivated()) push_undo();
          if (moved) set_leg(legs[i], dir, yards * 3), ch = true;
        }
        ImGui::PopID();
      }
      if (!ch && legs.size() < 4) {
        const int ld = leg_dir(legs.back());
        if (dir_straight(ld)) {
          if (ImGui::Button("ADD A CUT", ImVec2(-1, 0))) {
            push_undo();
            legs.push_back(new_leg(ld == kUp ? kIn : kUp, 30));
            ch = true;
          }
        }
      }
      if (ch) { Book::set_legs(j, legs); set_job(k, j); }
    } else {
      const int op = Book::defense_op(j);
      const float w = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x * 2) / 3;
      const Vec at = d.book.spot(d.formation, k);
      auto job_button = [&](const char* t, bool on) {
        if (on) ImGui::PushStyleColor(ImGuiCol_Button, kRed), ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kRed);
        const bool r = ImGui::Button(t, ImVec2(w, 0));
        if (on) ImGui::PopStyleColor(2);
        return r && !on;
      };
      if (job_button("RUSH", op == kOpRush)) {
        push_undo();
        Book::set_rush(j, lane_at(at.x));
        set_job(k, j);
      }
      ImGui::SameLine();
      if (job_button("ZONE", op == kOpZone)) {
        push_undo();
        Book::set_zone(j, int(std::lround(at.x / kYard)) * 3, at.y > 900 ? 54 : 24);
        set_job(k, j);
      }
      ImGui::SameLine();
      if (job_button("MAN", op == kOpMan)) {
        push_undo();
        choose_man(j, kManAuto);
        set_job(k, j);
      }
      j = d.book.job(d.play, k);
      if (Book::defense_op(j) == kOpMan) {
        const bool plain = Book::man_only(j);
        const int who = man_who(j.steps.back());
        if (!plain) note("This call joins man coverage with another job. Choosing a receiver makes it plain man to man.");
        ImGui::TextColored(kGold, "COVERS");
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##who", man_name(who), ImGuiComboFlags_HeightLargest)) {
          for (const ManChoice& m : kManChoices)
            if (ImGui::Selectable(m.name, plain && m.who == who) && !(plain && m.who == who)) {
              push_undo();
              choose_man(j, m.who);
              set_job(k, j);
            }
          ImGui::EndCombo();
        }
        if (plain && who != kManAuto) {
          bool two = man_double(j.steps.back());
          if (ImGui::Checkbox("Allow double team", &two)) push_undo(), Book::set_man(j, who, two), set_job(k, j);
        }
        note(man_counted(who) ? "Receivers are counted from the left as the offense lines up, backs included. Click a number on the field to choose."
             : who == kManAuto ? "The game matches him up with a receiver before the snap. Click a number on the field to choose one."
                               : "The game picks him before the snap, as the offense lines up.");
        if (who != kManAuto) note(man_double(j.steps.back()) ? "He covers his man even if a teammate has him too." : "If a teammate takes that man first, the game finds him another. Corners and safeties choose first.");
      }
      if (Book::defense_op(j) == kOpZone) {
        const Step& s = j.steps.back();
        ImGui::TextColored(kGold, "%s", zone_kind(zone_left(s), zone_deep(s)).name);
        ImGui::TextColored(kGrey, "%d yards deep", zone_deep(s) / 3);
        note("Drag the zone on the field.");
      }
      if (Book::defense_op(j) == kOpRush) note("Drag the arrow's head sideways to choose the gap.");
    }
    if (d.book.changed(d.play, d.player) && !d.book.from_nothing(d.play)) {
      ImGui::Spacing();
      if (ImGui::Button("RESET THIS PLAYER", ImVec2(-1, 0))) push_undo(), d.book.reset_player(d.play, d.player), d.dirty = true;
    }
  }
  if (d.book.play_changed(d.play) && !d.book.is_new(d.play) && ImGui::Button("RESET THIS PLAY", ImVec2(-1, 0))) push_undo(), d.book.reset_play(d.play), d.dirty = true;
  if (!d.message.empty()) ImGui::TextColored(kGold, "%s", d.message.c_str());
  ImGui::PopTextWrapPos();
}

// ---- The designer over the whole page area ----------------------------------------------------------------------
void draw_designer(Launcher& l, ImVec2 a, ImVec2 b) {
  Designer& d = g_d;
  ImDrawList* dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(a, b, U32(kPanel));
  dl->AddRectFilled(a, ImVec2(b.x, a.y + 3 * g_s), U32(kRed));
  const float pad = 14 * g_s, listW = 210 * g_s, panelW = 226 * g_s, barH = 40 * g_s;
  const ImVec2 all = b;
  const float stripH = g_t.link ? 74 * g_s : 0;
  if (g_t.link) b.y -= stripH, tester_watch();
  ImGui::PushFont(pick(g_body, kBodySizes, 15 * g_s));
  small_button_style();
  // the bar: back, the book, undo, saved
  ImGui::SetCursorScreenPos(ImVec2(a.x + pad, a.y + 10 * g_s));
  bool back = ImGui::Button(d.own ? "DONE" : "< BACK");
  ImGui::SameLine();
  if (ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z, false) && !d.undo.empty() && d.drag < 0 && d.dragLook < 0 && !ImGui::GetIO().WantTextInput) undo_step();
  ImGui::BeginDisabled(d.undo.empty());
  if (ImGui::Button("UNDO")) undo_step();
  ImGui::EndDisabled();
  ImGui::SameLine(0, 18 * g_s);
  ImGui::TextColored(kWhite, "%s", d.book.name.c_str());
  ImGui::SameLine();
  ImGui::TextColored(kGrey, "from %s, %s", team_name(d.book.team), change_text(d.book.changed_plays(), d.book.changed_formations()).c_str());
  ImGui::SameLine();
  ImGui::TextColored(d.saveFailed ? kGold : kOk, "%s", d.saveFailed ? "Could not save" : d.dirty ? "" : !d.own ? "Saved" : d.savedNow ? "Saved: in your next game or practice" : "Changes save by themselves");

  // left: side, formation, plays
  const float y0 = a.y + barH + 12 * g_s;
  ImGui::SetCursorScreenPos(ImVec2(a.x + pad, y0));
  ImGui::BeginChild("##plays", ImVec2(listW, b.y - y0 - pad), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
  {
    const float w = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
    for (int s : {int(plays::kOffense), int(plays::kDefense)}) {
      if (s) ImGui::SameLine();
      const bool on = d.side == s;
      if (on) ImGui::PushStyleColor(ImGuiCol_Button, kRed);
      if (ImGui::Button(s ? "DEFENSE" : "OFFENSE", ImVec2(w, 0)) && !on) designer_pick_side(s);
      if (on) ImGui::PopStyleColor();
    }
    ImGui::SetNextItemWidth(-1);
    auto formation_label = [&](int f) { return (d.book.formation_changed(f) ? "* " : "") + d.book.formation_name(f); };
    if (ImGui::BeginCombo("##formation", formation_label(d.formation).c_str(), ImGuiComboFlags_HeightLarge)) {
      for (int f = 0; f < d.book.formations(); ++f) {
        if (d.book.formation_side(f) != d.side) continue;
        ImGui::PushID(f);
        if (ImGui::Selectable(formation_label(f).c_str(), f == d.formation)) designer_pick_formation(f);
        ImGui::PopID();
      }
      ImGui::EndCombo();
    }
    const bool mv = d.moving;
    if (mv) ImGui::PushStyleColor(ImGuiCol_Button, kRed);
    if (ImGui::Button(mv ? "DONE MOVING" : "MOVE PLAYERS", ImVec2(-1, 0))) d.moving = !mv, d.player = -1;
    if (mv) ImGui::PopStyleColor();
    if (ImGui::Button("NEW PLAY", ImVec2(w, 0)) && d.play >= 0) new_play();
    ImGui::SetItemTooltip("Copies the play that is shown");
    ImGui::SameLine();
    ImGui::BeginDisabled(d.side != plays::kOffense);
    if (ImGui::Button("NEW RUN", ImVec2(w, 0))) new_run();
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("A plain running play for this formation, to be changed");
    if (ImGui::Button("REMOVE", ImVec2(-1, 0)) && d.play >= 0) remove_play();
    ImGui::SetItemTooltip("Takes the play that is shown out of this formation");
    ImGui::BeginChild("##list", ImVec2(0, 0), ImGuiChildFlags_None);
    // a defense: the front calls (what the line does) first, then the coverage calls
    std::vector<int> list = d.book.formation_plays(d.formation);
    int split = -1;
    if (d.side == plays::kDefense) {
      const auto mid = std::stable_partition(list.begin(), list.end(), [&](int p) { return !d.book.coverage(p); });
      if (mid != list.end()) split = *mid;
      if (mid != list.begin()) ImGui::TextColored(kGold, "FRONT CALLS");
    }
    for (int p : list) {
      if (p == split) ImGui::TextColored(kGold, "COVERAGE CALLS");
      ImGui::PushID(p);
      const bool c = d.book.play_changed(p);
      if (c) ImGui::PushStyleColor(ImGuiCol_Text, Rgb(0x7f, 0xe0, 0xff));
      if (ImGui::Selectable(((c ? "* " : "") + d.book.play_name(p)).c_str(), p == d.play)) d.play = p, d.player = -1;
      if (d.side == plays::kOffense && d.book.is_run(p)) {
        const float tw = ImGui::CalcTextSize("run").x;
        ImGui::SameLine(ImGui::GetContentRegionMax().x - tw - 2 * g_s);
        ImGui::TextColored(kGrey, "run");
      }
      if (p == d.play && d.showPlay) ImGui::SetScrollHereY(), d.showPlay = false;
      if (c) ImGui::PopStyleColor();
      ImGui::PopID();
    }
    if (const std::vector<int> gone = d.book.removed_plays(d.formation); !gone.empty()) {
      ImGui::TextColored(kGold, "REMOVED");
      note("Click one to put it back.");
      for (int p : gone) {
        ImGui::PushID(p);
        ImGui::PushStyleColor(ImGuiCol_Text, kGrey);
        if (ImGui::Selectable(d.book.play_name(p).c_str(), false)) {
          push_undo();
          if (d.book.restore_play(d.formation, p)) d.play = p, d.player = -1, d.dirty = true, d.message.clear();
          else drop_idle_undo(), d.message = d.book.full(d.formation);
        }
        ImGui::PopStyleColor();
        ImGui::PopID();
      }
    }
    ImGui::EndChild();
  }
  ImGui::EndChild();
  // right: the player
  ImGui::SetCursorScreenPos(ImVec2(b.x - pad - panelW, y0));
  ImGui::BeginChild("##player", ImVec2(panelW, b.y - y0 - pad), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
  designer_panel();
  ImGui::EndChild();
  // the middle: the field
  designer_field(ImVec2(a.x + pad * 2 + listW, y0), ImVec2(b.x - pad * 2 - panelW, b.y - pad));
  if (g_t.link) tester_strip(l.game.dir, ImVec2(a.x + pad, all.y - stripH - 4 * g_s), ImVec2(all.x - pad, all.y - 10 * g_s));
  ImGui::PopStyleVar();
  ImGui::PopFont();
  if (d.dirty && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) designer_save();
  if (back) { designer_save(); d.open = false; d.listed = false; }
}

// The game's menu asked for a team's plays: its book in use, else another made from it, else a copy of the game's own
// (which becomes a file, and the one in use, with the first change).
bool designer_for_team(const std::string& gameDir, const std::string& code, int side) {
  Designer& d = g_d;
  designer_save();
  g_t.loaded = false;  // (the other team's book may be the one edited until now)
  g_t.message.clear();
  if (d.open && d.book.team == code) {
    if (d.side != side) designer_pick_side(side);
    return true;
  }
  nfl_settings_load(d.s);
  std::vector<std::string> names = books_in_use(*d.s);
  list_books(gameDir);
  for (const BookInfo& b : d.books) names.push_back(b.name);
  bool found = false;
  for (const std::string& n : names)
    if (!found && d.book.load(gameDir, book_path(n), n)) found = d.book.team == code;
  if (!found) {
    const char* nick = nfl_designer_team(code.c_str());
    std::string name = nick ? nick : code;
    for (int i = 2; file_exists(book_path(name)); ++i) name = std::string(nick ? nick : code) + " " + std::to_string(i);
    if (!d.book.from_team(gameDir, code)) return false;
    d.book.name = name;
  }
  designer_open();
  designer_pick_side(side);
  std::fprintf(stderr, "[designer] %s: %s \"%s\"\n", code.c_str(), found ? "book" : "new book", d.book.name.c_str());
  return true;
}

// ---- The PLAYBOOK page ------------------------------------------------------------------------------------------
void page_book(Launcher& l) {
  NflSettings& s = *l.s;
  Designer& d = g_d;
  heading("PLAYBOOK IN THE GAME");
  if (!l.game.ok) { note("The game files come first: see the GAME page."); return; }
  if (!d.listed || d.listedFor != l.game.dir) list_books(l.game.dir);
  auto row = [&](const char* id, const char* title, const std::string& line, bool on) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x - (*id ? 190 * g_s : 0), h = 40 * g_s;
    ImGui::PushID(id);
    const bool hit = ImGui::InvisibleButton("##row", ImVec2(w, h));
    ImGui::PopID();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), U32(on ? kRedDark : ImGui::IsItemHovered() ? Rgb(0x30, 0x34, 0x40) : Rgb(0x23, 0x26, 0x2f)), 3 * g_s);
    if (on) dl->AddRect(p, ImVec2(p.x + w, p.y + h), U32(kRedHi), 3 * g_s, 0, 2 * g_s);
    ImFont* f = pick(g_bold, kBodySizes, 17 * g_s);
    ImFont* sm = pick(g_body, kBodySizes, 14 * g_s);
    text_at(dl, f, ImVec2(p.x + 12 * g_s, p.y + (h - f->FontSize) * 0.5f), kWhite, title);
    const ImVec2 ts = f->CalcTextSizeA(f->FontSize, FLT_MAX, 0, title);
    text_at(dl, sm, ImVec2(p.x + 24 * g_s + ts.x, p.y + (h - sm->FontSize) * 0.5f), kGrey, line.c_str());
    return hit;
  };
  bool found = false;
  for (const BookInfo& b : d.books) found |= book_in_use(s, b.name);
  if (row("", "The game's own playbooks", "", !found)) s.playbooks[0] = 0;
  std::string edit, remove;
  for (const BookInfo& b : d.books) {
    char line[96];
    std::snprintf(line, sizeof line, "from %s, %s", team_name(b.team), change_text(b.changed, b.moved).c_str());
    if (row(b.name.c_str(), b.name.c_str(), line, book_in_use(s, b.name))) {
      if (book_in_use(s, b.name)) stop_using_book(s, b.name);
      else use_book(l.game.dir, s, b.name, b.team);
    }
    ImGui::PushID(b.name.c_str());
    ImGui::SameLine();
    if (ImGui::Button("EDIT", ImVec2(74 * g_s, 40 * g_s))) edit = b.name;
    ImGui::SameLine();
    if (ImGui::Button(d.askDelete == b.name ? "SURE?" : "DELETE", ImVec2(94 * g_s, 40 * g_s))) {
      if (d.askDelete == b.name) remove = b.name;
      else d.askDelete = b.name;
    }
    ImGui::PopID();
  }
  if (found) {
    note("One book for each team can be in use; click a book again to stop using it.");
    static const int v[] = {0, 1};
    static const char* const lab[] = {"THEIR OWN TEAMS", "EVERY TEAM"};
    static const char* const ln[] = {"Only the teams they were made from", "Teams without one get the first"};
    tiles("teams", &s.playbook_all, v, lab, ln, 2);
  }
  ImGui::Dummy(ImVec2(1, 8 * g_s));
  heading("NEW PLAYBOOK");
  ImGui::SetNextItemWidth(230 * g_s);
  ImGui::InputTextWithHint("##name", "Name", d.newName, sizeof d.newName, ImGuiInputTextFlags_CallbackCharFilter,
                           [](ImGuiInputTextCallbackData* c) -> int {
                             const ImWchar ch = c->EventChar;
                             return !((ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch == ' ' || ch == '-' || ch == '_');
                           });
  ImGui::SameLine();
  ImGui::SetNextItemWidth(200 * g_s);
  if (ImGui::BeginCombo("##team", (std::string("From ") + plays::kTeams[d.newTeam].name).c_str(), ImGuiComboFlags_HeightLarge)) {
    for (int i = 0; i < int(std::size(plays::kTeams)); ++i)
      if (ImGui::Selectable(plays::kTeams[i].name, i == d.newTeam)) d.newTeam = i;
    ImGui::EndCombo();
  }
  ImGui::SameLine();
  std::string name = d.newName;
  while (!name.empty() && name.back() == ' ') name.pop_back();
  while (!name.empty() && name.front() == ' ') name.erase(0, 1);
  const bool taken = !name.empty() && file_exists(book_path(name));
  ImGui::BeginDisabled(name.empty() || taken);
  if (ImGui::Button("CREATE")) {
    if (d.book.from_team(l.game.dir, plays::kTeams[d.newTeam].code)) {
      d.book.name = name;
      use_book(l.game.dir, s, name, d.book.team);
      d.newName[0] = 0;
      designer_open();
      d.dirty = true;  // (the new file)
    } else d.message = "Could not read that team's playbook.";
  }
  ImGui::EndDisabled();
  if (taken) ImGui::TextColored(kGold, "There is already a playbook with that name.");
  else note("Starts as a copy of a team's playbook. The game's own files are never changed.");
  if (!edit.empty() && d.book.load(l.game.dir, book_path(edit), edit)) designer_open();
  if (!remove.empty()) {
    std::remove(book_path(remove).c_str());
    stop_using_book(s, remove);
    d.askDelete.clear();
    d.listed = false;
  }
}
