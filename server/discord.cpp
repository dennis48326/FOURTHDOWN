// See discord.hpp. FOURTHDOWN_DISCORD_TEST=http://127.0.0.1:<port> (tests) asks a stand-in on this PC instead of Discord.
#include "discord.hpp"
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include "live_proto.h"
#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>
#elif defined(FD_CURL)
#include <curl/curl.h>
#endif

namespace {

constexpr size_t kWaiting = 64, kAnswer = 64 * 1024;
const char* const kAgent = "DiscordBot (https://example.com, 1)";   // (the form Discord asks for)

std::string g_base = "https://discord.com", g_app, g_secret;
std::mutex g_lock;
std::condition_variable g_wake;
std::deque<DiscordAsk> g_asks;
std::vector<DiscordIs> g_known;
std::thread g_thread;
bool g_end = false;

std::string escaped(const std::string& s) {
  static const char d[] = "0123456789ABCDEF";
  std::string o;
  for (unsigned char c : s)
    if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || std::strchr("-._~", c)) o += char(c);
    else { o += '%'; o += d[c >> 4]; o += d[c & 15]; }
  return o;
}

// The texts of a JSON object's own fields (not of objects within it). Letters beyond ASCII become '?'.
bool fields(const std::string& j, std::map<std::string, std::string>& out) {
  size_t p = 0;
  int depth = 0;
  std::string key, text;
  bool value = false;
  const auto quoted = [&]() {
    text.clear();
    for (++p; p < j.size() && j[p] != '"'; ++p) {
      if (j[p] != '\\') { text += (unsigned char)j[p] < 127 ? j[p] : '?'; continue; }
      if (++p >= j.size()) return false;
      if (j[p] == 'u') {
        if (p + 4 >= j.size()) return false;
        const long c = std::strtol(j.substr(p + 1, 4).c_str(), nullptr, 16);
        text += c >= 32 && c < 127 ? char(c) : '?';
        p += 4;
      } else text += std::strchr("bfnrt", j[p]) ? ' ' : j[p];
    }
    return p++ < j.size();
  };
  while (p < j.size()) {
    const char c = j[p];
    if (c == '"') {
      if (!quoted()) return false;
      if (depth == 1) { if (value) out[key] = text; else key = text; }
      continue;
    }
    if (c == '{' || c == '[') ++depth;
    else if (c == '}' || c == ']') { if (!--depth) return true; }
    else if (depth == 1 && c == ':') value = true;
    else if (depth == 1 && c == ',') value = false;
    ++p;
  }
  return false;
}

// form empty = GET. The status, 0 = no answer. No redirects: the secret goes to Discord and nowhere else.
int http(const std::string& url, const std::string& form, const std::string& bearer, std::string& body) {
  body.clear();
#ifdef _WIN32
  int status = 0;
  const std::wstring u(url.begin(), url.end()), agent(kAgent, kAgent + std::strlen(kAgent));
  wchar_t host[256];
  URL_COMPONENTS c{};
  c.dwStructSize = sizeof c;
  c.lpszHostName = host;
  c.dwHostNameLength = 256;
  c.dwUrlPathLength = 1;
  if (!WinHttpCrackUrl(u.c_str(), 0, 0, &c)) return 0;
  const HINTERNET s = WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0);
  if (!s) return 0;
  WinHttpSetTimeouts(s, 8000, 8000, 8000, 8000);
  const HINTERNET n = WinHttpConnect(s, host, c.nPort, 0);
  const HINTERNET r = n ? WinHttpOpenRequest(n, form.empty() ? L"GET" : L"POST", c.lpszUrlPath, nullptr, nullptr, nullptr, c.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0) : nullptr;
  if (r) {
    DWORD off = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES;
    WinHttpSetOption(r, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof off);
    std::string h = form.empty() ? "" : "Content-Type: application/x-www-form-urlencoded\r\n";
    if (!bearer.empty()) h += "Authorization: Bearer " + bearer + "\r\n";
    const std::wstring heads(h.begin(), h.end());
    if (WinHttpSendRequest(r, heads.empty() ? nullptr : heads.c_str(), DWORD(-1), form.empty() ? nullptr : (void*)form.data(), DWORD(form.size()), DWORD(form.size()), 0) && WinHttpReceiveResponse(r, nullptr)) {
      DWORD code = 0, size = sizeof code, got = 0;
      WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &code, &size, nullptr);
      char b[4096];
      bool whole = false;
      while (WinHttpReadData(r, b, sizeof b, &got)) {
        if (!got) { whole = true; break; }
        if (body.size() + got > kAnswer) break;
        body.append(b, got);
      }
      if (whole) status = int(code);
    }
    WinHttpCloseHandle(r);
  }
  if (n) WinHttpCloseHandle(n);
  WinHttpCloseHandle(s);
  return status;
#elif defined(FD_CURL)
  CURL* c = curl_easy_init();
  if (!c) return 0;
  curl_slist* heads = nullptr;
  if (!bearer.empty()) heads = curl_slist_append(heads, ("Authorization: Bearer " + bearer).c_str());
  curl_easy_setopt(c, CURLOPT_URL, url.c_str());
  curl_easy_setopt(c, CURLOPT_USERAGENT, kAgent);
  curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(c, CURLOPT_TIMEOUT, 15L);
  curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 0L);
  if (heads) curl_easy_setopt(c, CURLOPT_HTTPHEADER, heads);
  if (!form.empty()) curl_easy_setopt(c, CURLOPT_POSTFIELDS, form.c_str());
  size_t (*const more)(char*, size_t, size_t, void*) = [](char* p, size_t one, size_t n, void* to) -> size_t {
    std::string& b = *static_cast<std::string*>(to);
    if (b.size() + one * n > kAnswer) return 0;
    b.append(p, one * n);
    return one * n;
  };
  curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, more);
  curl_easy_setopt(c, CURLOPT_WRITEDATA, &body);
  long status = 0;
  if (curl_easy_perform(c) == CURLE_OK) curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
  curl_slist_free_all(heads);
  curl_easy_cleanup(c);
  return int(status);
#else
  (void)url; (void)form; (void)bearer;
  return 0;
#endif
}

DiscordIs look_up(const DiscordAsk& q) {
  DiscordIs a;
  std::memcpy(a.nonce, q.nonce, 16);
  std::string body;
  std::map<std::string, std::string> f;
  const std::string us = "client_id=" + g_app + "&client_secret=" + escaped(g_secret);
  int status = http(g_base + "/api/v10/oauth2/token",
                    us + "&grant_type=authorization_code&code=" + escaped(q.code) + "&redirect_uri=" + escaped(LV_DISCORD_BACK) + "&code_verifier=" + escaped(q.verifier), "", body);
  if (!fields(body, f)) f.clear();
  const std::string token = f["access_token"];
  if (status != 200 || token.empty()) {    // (its "error" is a word such as invalid_grant; nothing secret)
    a.why = status ? "Discord says " + std::to_string(status) + " " + f["error"].substr(0, 40) : "Discord does not answer";
    return a;
  }
  f.clear();
  status = http(g_base + "/api/v10/users/@me", "", token, body);
  const bool read = status == 200 && fields(body, f);
  const uint64_t id = read ? std::strtoull(f["id"].c_str(), nullptr, 10) : 0;
  if (id && !f["username"].empty()) { a.id = id; a.name = f["username"]; }
  else a.why = "Discord does not say who it is (" + std::to_string(status) + ")";
  http(g_base + "/api/v10/oauth2/token/revoke", us + "&token=" + escaped(token), "", body);     // nothing more to ask
  return a;
}

void work() {
  for (;;) {
    DiscordAsk q;
    {
      std::unique_lock<std::mutex> l(g_lock);
      g_wake.wait(l, [] { return g_end || !g_asks.empty(); });
      if (g_end) return;
      q = std::move(g_asks.front());
      g_asks.pop_front();
    }
    DiscordIs a = look_up(q);
    std::lock_guard<std::mutex> l(g_lock);
    g_known.push_back(std::move(a));
  }
}

}  // namespace

bool discord_built() {
#if defined(_WIN32) || defined(FD_CURL)
  return true;
#else
  return false;
#endif
}

void discord_start(uint64_t app, const std::string& secret) {
  const char* e = std::getenv("FOURTHDOWN_DISCORD_TEST");
  if (e && !std::strncmp(e, "http://127.0.0.1:", 17)) g_base = e;
  g_app = std::to_string(app);
  g_secret = secret;
#if !defined(_WIN32) && defined(FD_CURL)
  curl_global_init(CURL_GLOBAL_DEFAULT);
#endif
  g_thread = std::thread(work);
}

bool discord_ask(const DiscordAsk& q) {
  std::lock_guard<std::mutex> l(g_lock);
  if (g_asks.size() >= kWaiting) return false;
  g_asks.push_back(q);
  g_wake.notify_one();
  return true;
}

std::vector<DiscordIs> discord_answers() {
  std::lock_guard<std::mutex> l(g_lock);
  return std::move(g_known);
}

void discord_stop() {
  if (!g_thread.joinable()) return;
  { std::lock_guard<std::mutex> l(g_lock); g_end = true; }
  g_wake.notify_one();
  g_thread.join();
}
