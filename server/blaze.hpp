// What EA's own servers did for a game of theirs ("Blaze"): the sign-in after the one to Xbox Live, settings, records. The
// game opens connections to them by name; those go through the player's connection to this server (LV_WIRE in
// live_proto.h), each into one of these. Nothing here knows of sockets, or of other players than through BlazeHost.
// The messages are lists of fields with a name of four letters (Tdf). A game has the lists of its fields in itself.
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

// ---- A message ----
struct Field {
  enum Kind : uint8_t { Number, Text, Blob, Struct, List, Map, Union, Generic, Type, Id, Real, Nothing = 255 };
  Kind kind = Nothing;
  int64_t n = 0;                                      // Number; Union: which; Map, List: the kind of its values; Id, Type: the last number
  int64_t more[2] = {};                               // Type, Id: the first ones. Map: more[0] is the kind of its keys
  double real = 0;
  std::string s;
  std::vector<std::pair<std::string, Field>> in;      // Struct, Union: by name; List, Map: name empty, keys as text

  const Field& operator[](const std::string& path) const;    // "SESS.PDTL.PID": a field of kind Nothing when there is none
  std::string words(int depth = 0) const;              // to read it
};
bool tdf_read(const std::string& from, Field& to);     // false: not whole. to is a Struct

// Builds one, in the order it is to be sent: by name.
// The order of names in a map. A game keeps a map as it came and looks names up by halves, capitals like small letters: in another order it
// does not find some of them, and takes them for not there.
bool name_before(const std::string& a, const std::string& b);

class Tdf {
 public:
  std::string b;
  Tdf& num(const char* tag, int64_t v);
  Tdf& str(const char* tag, const std::string& v);
  Tdf& open(const char* tag) { return head(tag, Field::Struct); }
  Tdf& one_of(const char* tag, int which, const char* member) { head(tag, Field::Union); b += char(which); return open(member); }
  Tdf& none_of(const char* tag) { head(tag, Field::Union); b += '\x7F'; return *this; }
  Tdf& generic(const char* tag, int64_t number) { head(tag, Field::Generic); b += '\1'; return integer(number).open(tag); }     // two close() end it
  Tdf& close() { b += '\0'; return *this; }
  Tdf& texts(const char* tag, const std::map<std::string, std::string>& v);     // a map of texts
  Tdf& numbers(const char* tag, const std::vector<int64_t>& v);                 // a list of numbers
  Tdf& words(const char* tag, const std::vector<std::string>& v);               // a list of texts
  Tdf& list(const char* tag, const std::vector<Tdf>& v);                        // a list of structs
  Tdf& map(const char* tag, const std::vector<std::pair<std::string, Tdf>>& v); // texts to structs
  Tdf& map(const char* tag, const std::map<int64_t, int64_t>& v);               // numbers to numbers
  Tdf& field(const char* tag, const Field& v);                                  // one that was read
  Tdf& data(const char* tag, const std::string& v) { head(tag, Field::Blob).integer(int64_t(v.size())); b += v; return *this; }
  Tdf& type(const char* tag, int64_t a, int64_t c) { head(tag, Field::Type); integer(a); return integer(c); }
  Tdf& id(const char* tag, int64_t a, int64_t c, int64_t d) { head(tag, Field::Id); integer(a); integer(c); return integer(d); }
 private:
  Tdf& head(const char* tag, int kind);
  Tdf& integer(int64_t v);
  Tdf& text(const std::string& v);
  Tdf& value(const Field& v);
};

// ---- The players of a game, for each other ----
class Blaze;
struct BlazeGame {                                    // a match, from the moment somebody opens it
  struct Player {
    uint64_t xuid = 0;
    std::string name;
    int slot = 0, state = 0;                          // state: 2 connecting, 4 connected
    Field address, attrs;                             // address: a union, as his game says it
    int64_t place = 0, kind = 0;                      // place: his number in the match; kind: of slot, public or private
    std::string own;                                  // what his game keeps with him
  };
  int64_t id = 0, state = 1, settings = 0, report = 0, presence = 1, voice = 0, seed = 0;
  Field ask;                                          // what it was opened with
  std::map<std::string, std::string> attrs;
  std::vector<int64_t> room;                          // players at most: public, private
  std::string session, nonce, uuid;                   // Xbox Live's
  bool talk = false;                                  // no match, but the voice chat beside one
  std::vector<Player> players;                        // the first one is the host
  std::set<std::pair<uint64_t, uint64_t>> reach;      // whose game has a connection to whose
  Player* player(uint64_t xuid);
};
struct BlazeRoom {
  int64_t id = 0, category = 0, most = 0, made = 0;
  bool lasting = false;                               // from ea.txt: stays when it is empty
  std::string name, password;
  uint64_t host = 0;
  std::map<std::string, std::string> attrs;
  std::map<uint64_t, std::map<std::string, std::string>> members;
};
struct BlazeResult {                                  // who was in a match when it was played, and whose result has been counted
  std::set<uint64_t> were, counted, left, quit;       // left: before its end; quit: said so with a result of his own, and is about to leave
  bool ranked = false;                                // else nothing of it is counted
  int64_t mode = 0;                                   // OSDK_gameMode: the kind of match, and the number of a report of 2010
  uint64_t missed = 0, missing = 0;                   // a guest who lost his host, and that host: if he is gone from here too, the guest has won
};
struct BlazeWorld {
  std::map<uint64_t, Blaze*> here;                    // signed in to the maker's server, by player
  std::map<int64_t, BlazeGame> games;
  std::map<int64_t, BlazeRoom> rooms;
  std::map<int64_t, BlazeResult> results;             // by the number of its report; stay for a while after the match
  int64_t last = 0;                                   // number given out
  bool set_up = false;                                // the rooms of ea.txt are there
  bool together(uint64_t a, uint64_t b) const;        // in the same match
};

// ---- A connection ----
using Kept = std::map<std::string, std::string>;       // what is kept of a player for this game
class BlazeHost {
 public:
  virtual ~BlazeHost() = default;
  virtual Kept& kept(uint64_t xuid) = 0;
  virtual void changed(uint64_t xuid) = 0;
  virtual Kept* kept_of(uint64_t xuid) = 0;                   // another player's; none: there is no such player
  virtual void everybody(const std::function<void(uint64_t xuid, const std::string& name, const Kept& his)>& each) = 0;   // who has played it here
  virtual const std::map<std::string, Kept>& config() = 0;    // the game's settings, by section (games/<game>/ea.txt)
  virtual void note(const std::string& text) = 0;             // for the log, only with --verbose
  virtual void tell(const std::string& text) = 0;             // for the log
  virtual BlazeWorld& world() = 0;
  virtual bool strangers(uint64_t other) = 0;                 // one of the two has blocked the other
};

// games/<game>/ea.txt: "[section]", then "name = value" lines; # in front of a comment.
std::map<std::string, Kept> blaze_config(const std::string& text);

class Blaze {
 public:
  Blaze(BlazeHost& host, uint64_t xuid, std::string name) : host_(host), xuid_(xuid), name_(std::move(name)) {}
  ~Blaze() { leave(); }
  Blaze(const Blaze&) = delete;
  Blaze& operator=(const Blaze&) = delete;
  void run(uint64_t now);                             // every 10 ms or so; ms
  void in(const void* data, size_t n);                // what the game sends
  std::string out;                                    // for the game
  bool over = false;                                  // to be closed

 private:
  struct Ask { uint16_t component, command; uint32_t number; Field q; };
  void answer(const Ask& a, const Tdf& t, uint16_t error = 0);
  void tell(uint16_t component, uint16_t command, const Tdf& t);
  void frame(uint16_t component, uint16_t command, uint16_t error, uint32_t kind_and_number, const std::string& body);
  void handle(const Ask& a);
  void redirector(const Ask& a);
  void util(const Ask& a);
  void authentication(const Ask& a);
  void user_sessions(const Ask& a);
  void options(const Ask& a);
  void unknown(const Ask& a);
  void leave();                                       // the maker's server, and everything there
  // blaze_stats.cpp:
  void stats(const Ask& a);
  void reports(const Ask& a);
  // blaze_games.cpp:
  void games(const Ask& a);
  void rooms(const Ask& a);
  void open_game(const Ask& a);
  void join(const Ask& a);
  void look_for(const Ask& a);
  void list_games(const Ask& a);
  bool fits(const BlazeGame& g) const;
  BlazeGame& new_game(const Field& q, const Field* with = nullptr);   // with: the other one's, when two look for a match
  bool enter(BlazeGame& g, const Field& q, const std::function<void(Tdf&)>& why);
  void changed(const BlazeGame& g, bool gone = false);        // for those who look at the list
  void meet(uint64_t other);
  Tdf about(const BlazeGame& g) const;
  void drop_out(BlazeGame& g, uint64_t xuid, int64_t why, int64_t more);
  void end_game(int64_t id, int64_t why);
  void played(const BlazeGame& g);
  bool left_match(int64_t number, uint64_t xuid);      // true: he has lost it by leaving
  void won_match(int64_t number, uint64_t xuid);
  void to_all(const BlazeGame& g, uint16_t command, const Tdf& t);
  void leave_room(int64_t id);
  void to_room(const BlazeRoom& r, uint16_t command, const Tdf& t);
  void rooms_open();
  void letters(const Ask& a);
  void counts(uint64_t now);
  Tdf session() const;
  Tdf extended() const;
  std::map<int64_t, int64_t> card() const;                    // (blaze_stats.cpp)
  void tell_extended();

  BlazeHost& host_;
  uint64_t xuid_;
  std::string name_, buffer_;
  bool in_ = false;
  Field address_;                                     // what the game says of its own network
  bool watches_rooms_ = false;
  bool counts_ = false;                               // he wants to know how many there are
  uint64_t counted_ = 0, talked_ = 0;                 // when he was told last; since when he talks
  int said_ = 0;                                      // how much he has said since
  std::string count_;                                 // what he was told
  std::map<int64_t, Field> lists_;                    // lists of matches he looks at, by number: what he asked for
  struct Search { int64_t id = 0; uint64_t until = 0; Field q; } search_;       // id 0: he is looking for none
  uint64_t now_ = 0;
};
