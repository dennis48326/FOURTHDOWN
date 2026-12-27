// An Xbox disc image (.iso) as the game's files: the launcher unpacks it once (launcher.cpp page_game). The file system
// is XDVDFS, read as the toolkit's tools/xiso does: a header at sector 32 of the game partition, directories of 14-byte
// entries. A game partition alone, or a whole disc with the video partition in front of it.
struct DiscFile {
  std::string path;  // below the root, '\' between, "" never
  bool dir = false;
  std::uint64_t at = 0, size = 0;
};
struct DiscImage {
  std::wstring file;
  std::vector<DiscFile> files;  // a directory before what is in it
  std::uint64_t bytes = 0;
  GameCheck game;
  std::string error;  // "" = it can be unpacked
};

std::wstring wide(const std::string& s, UINT cp) {
  std::wstring w(s.size() + 1, 0);
  w.resize(std::size_t(MultiByteToWideChar(cp, 0, s.c_str(), int(s.size()), &w[0], int(w.size()))));
  return w;
}
bool read_at(HANDLE h, std::uint64_t at, void* to, DWORD n) {
  LARGE_INTEGER p;
  p.QuadPart = LONGLONG(at);
  DWORD got = 0;
  return SetFilePointerEx(h, p, nullptr, FILE_BEGIN) && ReadFile(h, to, n, &got, nullptr) && got == n;
}
// A name from the image becomes a file name here: nothing that could leave the folder.
bool safe_name(const std::string& n) {
  if (n.empty() || n == "." || n == ".." || n.back() == '.' || n.back() == ' ') return false;
  for (unsigned char c : n)
    if (c < 32 || c > 126 || std::strchr("\\/:*?\"<>|", c)) return false;
  return true;
}
bool read_dir(HANDLE h, std::uint64_t base, std::uint64_t end, std::uint32_t sector, std::uint32_t size, const std::string& in,
              int depth, DiscImage& d) {
  const std::uint64_t at = base + sector * 2048ull;
  if (!size) return true;
  if (depth > 16 || size > (4u << 20) || at + size > end) return false;
  std::vector<unsigned char> b(size);
  if (!read_at(h, at, b.data(), size)) return false;
  for (std::size_t s = 0; s < b.size(); s += 2048) {  // entries don't cross sectors
    const std::size_t stop = std::min(b.size(), s + 2048);
    for (std::size_t o = s; o + 14 <= stop;) {
      std::uint32_t links, where, len;
      std::memcpy(&links, &b[o], 4);
      std::memcpy(&where, &b[o + 4], 4);
      std::memcpy(&len, &b[o + 8], 4);
      const unsigned attr = b[o + 12], nl = b[o + 13];
      if (links == 0xFFFFFFFFu || !nl) break;
      if (o + 14 + nl > stop) return false;
      const std::string name(reinterpret_cast<char*>(&b[o + 14]), nl);
      if (!safe_name(name) || d.files.size() >= 20000) return false;
      DiscFile f;
      f.path = in + name;
      f.dir = (attr & 0x10) != 0;
      f.at = base + where * 2048ull;
      f.size = f.dir ? 0 : len;
      if (len && f.at + len > end) return false;
      d.files.push_back(f);
      d.bytes += f.size;
      if (f.dir && !read_dir(h, base, end, where, len, f.path + "\\", depth + 1, d)) return false;
      o += (14 + nl + 3) & ~3u;
    }
  }
  return true;
}
DiscImage open_image(const std::string& utf8) {
  DiscImage d;
  d.file = wide(utf8, CP_UTF8);
  HANDLE h = CreateFileW(d.file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  LARGE_INTEGER size{};
  if (h == INVALID_HANDLE_VALUE || !GetFileSizeEx(h, &size)) {
    d.error = "This file can't be opened";
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    return d;
  }
  unsigned char head[28];
  std::uint64_t base = 0;
  bool found = false;
  for (std::uint64_t b : {0x0ull, 0xFD90ull, 0x30600ull, 0xFD90000ull, 0x18300000ull})
    if (read_at(h, b + 0x10000, head, sizeof head) && !std::memcmp(head, "MICROSOFT*XBOX*MEDIA", 20)) {
      base = b, found = true;
      break;
    }
  if (!found) {
    d.error = "This is not an Xbox disc image. A .zip, .7z or .cso has to be turned into an .iso first";
  } else {
    std::uint32_t root, len;
    std::memcpy(&root, head + 20, 4);
    std::memcpy(&len, head + 24, 4);
    if (!read_dir(h, base, std::uint64_t(size.QuadPart), root, len, "", 0, d))
      d.error = "This disc image is damaged or not complete";
    else {
      std::vector<unsigned char> x;
      for (const DiscFile& f : d.files)
        if (!f.dir && !_stricmp(f.path.c_str(), "default.xbe")) {
          x.resize(std::size_t(std::min<std::uint64_t>(f.size, 0x1000)));
          if (!read_at(h, f.at, x.data(), DWORD(x.size()))) x.clear();
        }
      check_xbe(d.game, x.data(), x.size());
      d.error = d.game.error;
    }
  }
  CloseHandle(h);
  return d;
}

// Unpacks on its own thread into <to>.unpacking, which becomes <to> when everything is there: a folder that was left
// half done is never taken for the game.
struct Unpacker {
  std::thread thread;
  std::atomic<bool> running{false}, stop{false}, ended{false};
  std::atomic<std::uint64_t> done{0};
  std::uint64_t total = 0;
  double t0 = 0;
  std::string to, error;  // read when ended

  void start(const DiscImage& d, const std::string& dest) {
    to = dest;
    error.clear();
    total = d.bytes;
    done = 0;
    stop = ended = false;
    running = true;
    t0 = now_s();
    thread = std::thread([this, d] { error = work(d); ended = true; });
  }
  void cancel() {
    stop = true;
    if (thread.joinable()) thread.join();
    running = false;
  }
  std::string work(const DiscImage& d) {
    const std::wstring dest = wide(to, CP_ACP), tmp = dest + L".unpacking";
    std::vector<std::wstring> made, dirs;
    std::string err;
    if (CreateDirectoryW(tmp.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS) dirs.push_back(tmp);
    else return "The folder can't be made there (Windows error " + std::to_string(GetLastError()) + "). Choose another one";
    HANDLE in = CreateFileW(d.file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (in == INVALID_HANDLE_VALUE) err = "The disc image can't be opened any more";
    std::vector<unsigned char> buf(4u << 20);
    for (const DiscFile& f : d.files) {
      if (!err.empty()) break;
      const std::wstring p = tmp + L"\\" + wide(f.path, CP_UTF8);
      if (f.dir) {
        if (!CreateDirectoryW(p.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) err = "A folder can't be made";
        else dirs.push_back(p);
        continue;
      }
      HANDLE out = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
      if (out == INVALID_HANDLE_VALUE) {
        err = "A file can't be written (Windows error " + std::to_string(GetLastError()) + ")";
        break;
      }
      made.push_back(p);
      for (std::uint64_t o = 0; o < f.size && err.empty();) {
        const DWORD n = DWORD(std::min<std::uint64_t>(buf.size(), f.size - o));
        DWORD put = 0;
        if (stop) err = "Stopped";
        else if (!read_at(in, f.at + o, buf.data(), n)) err = "The disc image can't be read any further";
        else if (!WriteFile(out, buf.data(), n, &put, nullptr) || put != n)
          err = GetLastError() == ERROR_DISK_FULL ? "The drive is full" : "A file can't be written to the end";
        o += n;
        done += n;
      }
      if (!CloseHandle(out) && err.empty()) err = "A file can't be written to the end";
    }
    if (in != INVALID_HANDLE_VALUE) CloseHandle(in);
    if (err.empty()) {
      RemoveDirectoryW(dest.c_str());  // (only an empty one goes)
      bool moved = false;
      for (int i = 0; i < 50 && !moved; ++i)  // a virus scanner may still be looking at the files
        if (!(moved = MoveFileW(tmp.c_str(), dest.c_str()) != 0)) Sleep(200);
      if (!moved) err = "The finished folder can't be given its name (Windows error " + std::to_string(GetLastError()) + ")";
    }
    if (!err.empty()) {  // only what was made here
      for (const std::wstring& p : made) DeleteFileW(p.c_str());
      for (std::size_t i = dirs.size(); i-- > 0;) RemoveDirectoryW(dirs[i].c_str());
    }
    return err;
  }
};

// Where to: `game` beside the exe, where it is found by itself; another name when there is something in that one.
bool folder_free(const std::string& p) {  // not there, or nothing in it
  WIN32_FIND_DATAA fd;
  const DWORD a = GetFileAttributesA(p.c_str());
  if (a == INVALID_FILE_ATTRIBUTES) return true;
  if (!(a & FILE_ATTRIBUTE_DIRECTORY)) return false;
  HANDLE h = FindFirstFileA((p + "\\*").c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return false;
  bool any = false;
  do any = any || (std::strcmp(fd.cFileName, ".") && std::strcmp(fd.cFileName, ".."));
  while (FindNextFileA(h, &fd));
  FindClose(h);
  return !any;
}
std::string free_name(const std::string& p) {
  for (int i = 1; i < 100; ++i) {
    const std::string n = i == 1 ? p : p + " " + std::to_string(i);
    if (folder_free(n)) return n;
  }
  return p;
}
