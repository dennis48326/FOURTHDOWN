#include "games.hpp"
#include <istream>
#include <sstream>

bool read_game(std::istream& from, Game& g, std::string& why) {
  int at = 0;
  for (std::string line; std::getline(from, line);) {
    ++at;
    if (at == 1 && line.compare(0, 3, "\xEF\xBB\xBF") == 0) line.erase(0, 3);      // (Notepad's mark)
    while (!line.empty() && static_cast<unsigned char>(line.back()) <= ' ') line.pop_back();
    std::istringstream s(line);
    std::string what;
    if (!(s >> what) || what[0] == '#') continue;
    const auto rest = [&] { std::string r; std::getline(s >> std::ws, r); return r; };
    bool good = true;
    if (what == "title") good = bool(s >> std::hex >> g.title) && g.title;
    else if (what == "name") good = !(g.name = rest()).empty();
    else if (what == "console") { const std::string c = rest(); g.x360 = c == "360"; good = c == "360" || c == "xbox"; }
    else if (what == "board") {
      uint32_t n = 0;
      good = bool(s >> n) && n && !(g.boards[n] = rest()).empty();
    } else if (what == "matches") {
      good = bool(s >> g.matches);
      if (good && !(s >> std::ws).eof()) good = bool(s >> g.matches_board) && g.matches_board;
    } else if (what == "least") {
      uint32_t n = 0;
      good = bool(s >> n) && n;
      g.least.insert(n);
    } else if (what == "then") good = bool(s >> g.then_board >> g.then_value);
    else if (what == "rating") good = bool(s >> g.rated >> g.first >> g.step >> g.width) && g.rated && g.first > 0 && g.step > 0 && g.width > 0;
    else good = false;
    if (!good) { why = "line " + std::to_string(at) + ": " + line; return false; }
  }
  if (!g.title || g.name.empty()) { why = "it needs a title and a name"; return false; }
  if (g.rated && !g.boards.count(g.rated)) { why = "the rating is for a board that is not in it"; return false; }
  if (g.least.count(g.rated)) { why = "a board with a rating cannot go by the least"; return false; }
  return true;
}
