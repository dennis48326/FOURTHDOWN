// What the server has to know about a game. The rest of it works the same for all: players, friends, matches, records.
// A game is a text file, game.txt. Those in games/ here are built into the program; more can be in the data folder.
#pragma once
#include <cstdint>
#include <iosfwd>
#include <map>
#include <set>
#include <string>

struct Game {
  uint32_t title = 0;                      // the Xbox's number for it (default.xbe has it)
  bool x360 = false;                       // a game of the Xbox 360: it comes in at the other port
  std::map<std::string, std::map<std::string, std::string>> ea;     // what its maker's own server told it, by section (ea.txt, blaze.hpp)
  std::string folder, name;                // folder: games/<this> in the data folder
  std::map<uint32_t, std::string> boards;  // leaderboards, by the game's number
  uint16_t matches = 1;                    // the value of each that counts ranked matches,
  uint32_t matches_board = 0;              // or of this board alone, for all of them
  std::set<uint32_t> least;                // boards where less is better: by how many a match
  uint32_t then_board = 0;                 // among equals, more of this value comes first
  uint16_t then_value = 0;
  uint32_t rated = 0;                      // the board that goes by a rating made here (0 = none):
  int64_t first = 0;                       // everybody's at the start,
  double step = 0, width = 0;              // the most a match changes it, and what makes one ten times as likely to win
};

// false: why says what is wrong.
bool read_game(std::istream& from, Game& game, std::string& why);

struct BuiltInGame { const char *folder, *text, *ea; };
extern const BuiltInGame kBuiltInGames[];  // the last one has no folder. Made by server.cmake
