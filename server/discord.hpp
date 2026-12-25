// Who somebody is on Discord: a one-time code from the player's browser becomes his Discord number and user name. Two
// questions over HTTPS, in a thread of their own. WinHTTP on Windows, libcurl elsewhere.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

struct DiscordAsk {
  uint8_t nonce[16];                       // whose question it is
  std::string code, verifier;              // the code, and the PKCE secret it was made for
};
struct DiscordIs {
  uint8_t nonce[16];
  uint64_t id = 0;                         // 0 = not known: why
  std::string name, why;
};

bool discord_built();                      // false: this program was built without HTTPS
void discord_start(uint64_t app, const std::string& secret);
bool discord_ask(const DiscordAsk&);       // false = too many are waiting
std::vector<DiscordIs> discord_answers();
void discord_stop();
