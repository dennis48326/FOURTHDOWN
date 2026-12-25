// The launcher's ONLINE page (launcher.cpp): host a match or join one. The connection (net_link.h) opened here stays open
// while the game loads; netplay.inc starts the match with it.

extern "C" void netplay_me(NlPlayer* me, const char* name, const char* game_dir);  // netplay.inc

struct Online {
  std::string asked;         // the server ld_... was last asked about
  double typed = 0;          // when the server's address changed
  std::future<int> opening;  // reads the game files, looks the address up
  bool failed = false;       // the last nl_open
  double connectedAt = -1;
  std::string join, own;
  char port[8] = "", joinBuf[128] = "";
  bool filled = false;
} g_o;

bool online_opening() {
  if (!g_o.opening.valid()) return false;
  if (g_o.opening.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return true;
  g_o.failed = !g_o.opening.get();
  return false;
}
bool online_session() {
  const NlState st = nl_state();
  return st == NL_WAITING || st == NL_CALLING || st == NL_CONNECTED;
}
bool online_busy() { return online_opening() || online_session(); }

// The address to the front of the ones played before, five at most.
void remember_address(NflSettings& s, const std::string& a) {
  std::vector<std::string> v{a};
  std::string all = s.online_recent, out;
  for (std::size_t p = 0; p < all.size();) {
    const std::size_t q = std::min(all.find('|', p), all.size());
    const std::string one = all.substr(p, q - p);
    if (!one.empty() && one != a && v.size() < 5) v.push_back(one);
    p = q + 1;
  }
  for (const std::string& one : v) out += (out.empty() ? "" : "|") + one;
  if (out.size() < sizeof s.online_recent) std::snprintf(s.online_recent, sizeof s.online_recent, "%s", out.c_str());
}

void online_open(Launcher& l, bool host) {
  NflSettings& s = *l.s;
  g_o.connectedAt = -1;
  g_o.failed = false;
  std::string a = g_o.joinBuf;
  a.erase(std::remove_if(a.begin(), a.end(), [](unsigned char c) { return c <= ' ' || c == '|'; }), a.end());
  if (!host && a.empty()) return;
  g_o.join = host ? "" : a;
  if (host) {
    char own[512];
    nl_own_addresses(own, sizeof own);
    g_o.own = own;
  }
  nfl_settings_save(&s);
  const std::string name = s.online_name, dir = l.game.dir;
  const int port = s.online_port;
  g_o.opening = std::async(std::launch::async, [=] {
    NlPlayer me;
    netplay_me(&me, name.c_str(), dir.c_str());
    std::fprintf(stderr, "[launcher] online: %s, game %08X, data %08X\n", host ? "host" : a.c_str(), me.game, me.data);
    return nl_open(host ? port : 0, host ? nullptr : a.c_str(), &me);
  });
}

void online_close() {
  if (g_o.opening.valid()) g_o.opening.get();
  nl_close();
  g_o.connectedAt = -1;
}

void big_line(const ImVec4& c, const char* text) {
  ImGui::PushFont(pick(g_bold, kBodySizes, 24 * g_s));
  ImGui::TextColored(c, "%s", text);
  ImGui::PopFont();
}

// Who the player is on the server: his Discord account, or just the name above. True = the name is the server's.
bool server_account(NflSettings& s, float label) {
  char name[16] = "", why[256] = "";
  const std::string server = s.online_server;
  if (server != g_o.asked) {
    if (server.empty()) { g_o.asked = server; ld_stop(); return false; }
    if (!g_o.typed) g_o.typed = now_s();
    if (ImGui::IsAnyItemActive()) g_o.typed = now_s();
    if (now_s() - g_o.typed < 0.8) return false;
    g_o.typed = 0;
    g_o.asked = server;
    ld_ask(server.c_str());
  }
  if (server.empty()) return false;
  const LdState st = ld_state();
  ld_explain(why, sizeof why);
  if (st == LD_LINKED) {
    ld_name(name, sizeof name);
    if (std::strcmp(s.online_name, name)) {
      std::snprintf(s.online_name, sizeof s.online_name, "%s", name);
      nfl_settings_save(&s);
    }
  }
  ImGui::AlignTextToFramePadding();
  ImGui::TextColored(kGrey, "Account");
  ImGui::SameLine(label);
  const auto again = [&](const char* text) { if (ImGui::Button(text)) ld_ask(server.c_str()); ImGui::SameLine(0, 24 * g_s); };
  switch (st) {
    case LD_ASKING: ImGui::TextColored(kGreyDim, "Asking the server..."); break;
    case LD_NAMES: ImGui::TextColored(kGreyDim, "This server goes by the name above"); break;
    case LD_UNLINKED:
      if (ImGui::Button("  SIGN IN WITH DISCORD  ")) { nfl_settings_save(&s); ld_link(server.c_str()); }
      ImGui::SameLine(0, 24 * g_s);
      ImGui::TextColored(why[0] ? kGold : kGreyDim, "%s", why[0] ? why : "Once on this PC. It opens your browser.");
      break;
    case LD_BROWSER:
      if (ImGui::Button("  CANCEL  ")) { ld_ask(server.c_str()); break; }
      ImGui::SameLine();
      if (ImGui::Button("  OPEN THE PAGE AGAIN  ")) ld_open_browser();
      ImGui::SameLine(0, 24 * g_s);
      ImGui::TextColored(kGold, "Go on in your browser");
      break;
    case LD_LINKING: ImGui::TextColored(kGreyDim, "The server asks Discord..."); break;
    case LD_LINKED:
      ImGui::TextColored(kOk, "Discord: %s", name);
      ImGui::SameLine(0, 24 * g_s);
      if (ImGui::Button("  SIGN OUT  ")) ld_unlink(server.c_str());
      break;
    case LD_FAILED:
      again("  TRY AGAIN  ");
      ImGui::TextColored(kGold, "%s", why);
      break;
    default: again("  CHECK  "); ImGui::NewLine(); break;
  }
  return st == LD_LINKED;
}

void page_online(Launcher& l) {
  NflSettings& s = *l.s;
  const float label = 130 * g_s;
  if (!g_o.filled) {
    g_o.filled = true;
    std::snprintf(g_o.port, sizeof g_o.port, "%d", s.online_port);
  }
  if (online_opening()) {
    heading("PLAY ONLINE");
    note("Checking the game files...");
    return;
  }
  char line[256], why[256];
  if (online_session()) {
    const NlState st = nl_state();
    heading(nl_is_host() ? "HOST A MATCH" : "JOIN A MATCH");
    if (st == NL_CONNECTED) {
      NlPlayer peer;
      char name[17] = "";
      nl_peer(&peer);
      for (int i = 0; i < 16; ++i) name[i] = char(peer.name[i]);
      std::snprintf(line, sizeof line, "Connected to %s", name);
      big_line(kOk, line);
      if (nl_ping() >= 0) ImGui::TextColored(kGrey, "Ping %d ms", nl_ping());
      else ImGui::TextColored(kGrey, "Ping ...");
      ImGui::Spacing();
      std::snprintf(line, sizeof line, "The game starts in %d...", std::max(1, int(std::ceil(g_o.connectedAt + 4 - now_s()))));
      ImGui::TextUnformatted(line);
      note("Go on to the main menu as usual. When both of you are there, the match begins by itself.");
    } else if (st == NL_WAITING) {
      big_line(kWhite, "Waiting for the other player");
      note("Give the other player this address:");
      for (std::size_t p = 0, n = 0; p < g_o.own.size() && n < 3; ++n) {
        const std::size_t q = std::min(g_o.own.find('\n', p), g_o.own.size());
        const std::string one = g_o.own.substr(p, q - p) + (nl_port() == NL_PORT ? "" : ":" + std::to_string(nl_port()));
        p = q + 1;
        ImGui::PushID(int(n));
        big_line(kGold, one.c_str());
        ImGui::SameLine(300 * g_s);
        if (ImGui::Button(" COPY ")) ImGui::SetClipboardText(one.c_str());
        ImGui::PopID();
      }
      if (g_o.own.empty()) ImGui::TextColored(kGold, "This PC is not connected to a network.");
      std::snprintf(line, sizeof line, "It works on your own network. If Windows asks, let the game through its firewall (UDP port %d).", nl_port());
      note(line);
      nl_explain(why, sizeof why);
      if (why[0]) ImGui::TextColored(kGold, "%s", why);
    } else {
      std::snprintf(line, sizeof line, "Calling %s ...", g_o.join.c_str());
      big_line(kWhite, line);
      note("The other player has to be hosting already.");
    }
    ImGui::Dummy(ImVec2(1, 10 * g_s));
    if (ImGui::Button("  CANCEL  ")) online_close();
    return;
  }

  heading("PLAY ONLINE");
  ImGui::AlignTextToFramePadding();
  ImGui::TextColored(kGrey, "Your name");
  ImGui::SameLine(label);
  ImGui::SetNextItemWidth(240 * g_s);
  static bool theirs = false;              // (the server's name for us, from Discord)
  ImGui::BeginDisabled(theirs);
  ImGui::InputText("##name", s.online_name, sizeof s.online_name, ImGuiInputTextFlags_CallbackCharFilter,
                   [](ImGuiInputTextCallbackData* d) { return d->EventChar < 32 || d->EventChar > 126 ? 1 : 0; });
  ImGui::EndDisabled();
  ImGui::SameLine();
  ImGui::TextColored(kGreyDim, theirs ? "Your Discord name" : "The other player sees it");
  const bool ready = l.game.ok && s.online_name[0];

  ImGui::AlignTextToFramePadding();
  ImGui::TextColored(kGrey, "Server");
  ImGui::SameLine(label);
  ImGui::SetNextItemWidth(280 * g_s);
  ImGui::InputTextWithHint("##server", "none", s.online_server, sizeof s.online_server, ImGuiInputTextFlags_CharsNoBlank);
  ImGui::SameLine(0, 24 * g_s);
  const bool play = s.online_server[0] && (theirs || ld_state() == LD_NAMES);
  ImGui::TextColored(play ? kGold : kGreyDim, play ? "KICKOFF, then XBOX LIVE in the main menu" : "For the game's XBOX LIVE menu");
  theirs = server_account(s, label);
  ImGui::Dummy(ImVec2(1, 6 * g_s));

  heading("HOST");
  ImGui::AlignTextToFramePadding();
  ImGui::TextColored(kGrey, "Quarters");
  ImGui::SameLine(label);
  ImGui::SetNextItemWidth(130 * g_s);
  std::snprintf(line, sizeof line, "%d minute%s", s.online_quarter, s.online_quarter == 1 ? "" : "s");
  if (ImGui::BeginCombo("##quarter", line)) {
    for (int m = 1; m <= 15; ++m) {
      std::snprintf(line, sizeof line, "%d minute%s", m, m == 1 ? "" : "s");
      if (ImGui::Selectable(line, s.online_quarter == m)) s.online_quarter = m;
    }
    ImGui::EndCombo();
  }
  ImGui::SameLine(0, 24 * g_s);
  ImGui::TextColored(kGrey, "Port");
  ImGui::SameLine();
  ImGui::SetNextItemWidth(90 * g_s);
  if (ImGui::InputText("##port", g_o.port, 6, ImGuiInputTextFlags_CharsDecimal)) {
    const int p = std::atoi(g_o.port);
    if (p >= 1024 && p <= 65535) s.online_port = p;
  }
  ImGui::SameLine(0, 24 * g_s);
  ImGui::BeginDisabled(!ready);
  if (ImGui::Button("  HOST A MATCH  ")) online_open(l, true);
  ImGui::EndDisabled();
  ImGui::Dummy(ImVec2(1, 6 * g_s));

  heading("JOIN");
  ImGui::AlignTextToFramePadding();
  ImGui::TextColored(kGrey, "Address");
  ImGui::SameLine(label);
  ImGui::SetNextItemWidth(280 * g_s);
  bool go = ImGui::InputTextWithHint("##address", "192.168.1.20", g_o.joinBuf, sizeof g_o.joinBuf, ImGuiInputTextFlags_EnterReturnsTrue);
  ImGui::SameLine(0, 24 * g_s);
  ImGui::BeginDisabled(!ready || !g_o.joinBuf[0]);
  if (ImGui::Button("  JOIN  ") || (go && ready)) online_open(l, false);
  ImGui::EndDisabled();
  if (s.online_recent[0]) {
    ImGui::AlignTextToFramePadding();
  ImGui::TextColored(kGrey, "Recent");
    const std::string all = s.online_recent;
    float x = label;
    for (std::size_t p = 0; p < all.size();) {
      const std::size_t q = std::min(all.find('|', p), all.size());
      const std::string one = all.substr(p, q - p);
      p = q + 1;
      const float w = ImGui::CalcTextSize(one.c_str()).x + 2 * ImGui::GetStyle().FramePadding.x;
      if (x > label && x + w > ImGui::GetContentRegionMax().x) break;
      ImGui::SameLine(x);
      if (ImGui::Button(one.c_str())) std::snprintf(g_o.joinBuf, sizeof g_o.joinBuf, "%s", one.c_str());
      x += w + ImGui::GetStyle().ItemSpacing.x;
    }
  }
  nl_explain(why, sizeof why);
  if (why[0]) {
    ImGui::PushStyleColor(ImGuiCol_Text, kGold);
    ImGui::PushTextWrapPos(ImGui::GetContentRegionMax().x);
    ImGui::TextUnformatted(why);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
  } else {
    note(!l.game.ok ? "Choose the game files on the GAME page first."
                    : "The match uses the game's standard options and the disc's rosters; the host's quarters and difficulty count. Custom plays are off. "
                      "Each player's address is visible to the other.");
  }
}

// Every frame, whatever page is shown: once connected, the game starts on both sides.
void online_frame(Launcher& l) {
  if (online_opening()) return;
  if (nl_state() != NL_CONNECTED) {
    g_o.connectedAt = -1;
    return;
  }
  if (g_o.connectedAt < 0) {
    g_o.connectedAt = now_s();
    l.page = PageOnline;
    if (!nl_is_host()) remember_address(*l.s, g_o.join);
  }
  if (now_s() - g_o.connectedAt > 4) l.kickoff = true;
}
