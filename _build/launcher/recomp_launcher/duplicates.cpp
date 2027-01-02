#include "duplicates.h"

#include "game.h"  // GAME_PS4_TITLE_ID

#ifdef GAME_PS4_TITLE_ID

#include <algorithm>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <numeric>
#include <set>
#include <string_view>
#include <system_error>

#include "clone_hero_library.h"
#include "convert.h"
#include "launcher_log.h"
#include "marked_songs.h"
#include "song_library.h"

namespace launcher {

namespace fs = std::filesystem;

namespace {

std::string Utf8(const fs::path& path) {
  const std::u8string text = path.u8string();
  return std::string(text.begin(), text.end());
}

template <typename T>
T At(const std::string& data, size_t at) {
  T value{};
  if (at + sizeof(T) <= data.size()) std::memcpy(&value, data.data() + at, sizeof(T));
  return value;
}

std::string ReadAll(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}

// ---- The disc's songs: main_ps4.hdr, encrypted, says where each file is in the .ark files one after the other. ----

int32_t NextKey(int32_t key) {
  const int32_t q = key / 0x1F31D;
  const int64_t r = int64_t(key - q * 0x1F31D) * 0x41A7 - int64_t(q) * 0xB14;
  return int32_t(r <= 0 ? r + 0x7FFFFFFF : r);
}

std::string Decrypted(const std::string& data, uint8_t mask) {
  if (data.size() < 4) return {};
  int32_t key = NextKey(At<int32_t>(data, 0));
  std::string out(data.size() - 4, '\0');
  for (size_t i = 0; i < out.size(); ++i) {
    out[i] = char(uint8_t(data[i + 4]) ^ uint8_t(uint32_t(key) ^ mask));
    key = NextKey(key);
  }
  return out;
}

// The records (.songdta_ps4) of the songs that are on the disc. The archive has one of every song there is to buy too,
// under patched_songs: without their music.
std::vector<std::string> DiscRecords(const fs::path& assets, bool rivals) {
  const std::string raw = ReadAll(assets / "main_ps4.hdr");
  std::string data = Decrypted(raw, 0);
  if (At<int32_t>(data, 0) == -11) data = Decrypted(raw, 0xFF);
  size_t at = 0;
  bool good = !data.empty();
  const auto number = [&]<typename T>(T) {
    good = good && at + sizeof(T) <= data.size();
    const T value = good ? At<T>(data, at) : T{};
    at += sizeof(T);
    return value;
  };
  const auto count = [&] {
    const uint32_t value = number(uint32_t{});
    good = good && value <= data.size();
    return good ? value : 0;
  };
  const auto text = [&] {
    const size_t size = count();
    good = good && at + size <= data.size();
    std::string value = good ? data.substr(at, size) : std::string();
    at += size;
    return value;
  };
  at = 4 + 4 + 16 + 4;
  std::vector<uint32_t> sizes(count());
  for (uint32_t& size : sizes) size = number(uint32_t{});
  std::vector<std::string> names(count());
  for (std::string& name : names) {
    name = text();
    name = name.substr(name.find_last_of("/\\") + 1);
  }
  for (uint32_t i = 0, n = count(); i < n && good; ++i) {
    for (uint32_t j = 0, m = count(); j < m && good; ++j) text();
  }
  struct Entry {
    uint64_t offset;
    uint32_t size;
  };
  std::map<std::string, Entry> files;  // one later in the list takes an earlier one's place
  for (uint32_t i = 0, n = count(); i < n && good; ++i) {
    const uint64_t offset = number(uint64_t{});
    std::string path = text();
    number(uint32_t{});
    const uint32_t size = number(uint32_t{});
    if (!path.starts_with("ps4/songs/") && !(rivals && path.starts_with("ps4/songs_rivals/"))) continue;
    if (good && path.ends_with(".songdta_ps4") && size < 0x10000) files[std::move(path)] = {offset, size};
  }
  std::vector<std::string> records;
  for (const auto& [path, file] : files) {
    uint64_t offset = file.offset;
    for (size_t a = 0; a < sizes.size() && a < names.size(); ++a) {
      if (offset >= sizes[a]) {
        offset -= sizes[a];
        continue;
      }
      std::ifstream in(assets / names[a], std::ios::binary);
      in.seekg(std::streamoff(offset));
      std::string record(file.size, '\0');
      if (in.read(record.data(), std::streamsize(record.size()))) records.push_back(std::move(record));
      break;
    }
  }
  return records;
}

// ---- Titles ----

// A letter without its accent, in lower case; 0: not one of these.
char PlainLetter(uint32_t c) {
  constexpr std::string_view kLatin1 = "aaaaaaaceeeeiiiidnooooo*ouuuuyts";  // C0 to DF, and E0 to FF
  constexpr std::string_view kExtended =                                  // 100 to 17F
      "aaaaaaccccccccddddeeeeeeeeeegggggggghhhhiiiiiiiiiiiijjkkkllllllllllnnnnnnnnnoooooooorrrrrrssssssssttttttuuuuuuuuuuuuwwyyyzzzzzzs";
  static_assert(kLatin1.size() == 32 && kExtended.size() == 128);
  if (c < 0x80) return c >= 'A' && c <= 'Z' ? char(c + 32) : (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ? char(c) : 0;
  if (c >= 0xC0 && c <= 0xFF) return c == 0xD7 || c == 0xF7 ? 0 : kLatin1[c & 31] == '*' ? 0 : kLatin1[c & 31];
  return c >= 0x100 && c < 0x180 ? kExtended[c - 0x100] : 0;
}

// The words of a text, in plain letters. Other scripts' letters stay as they are. An apostrophe is no end of a word.
std::vector<std::string> Words(const std::string& text) {
  std::vector<std::string> words(1);
  for (size_t i = 0; i < text.size();) {
    const auto byte = [&](size_t n) { return i + n < text.size() ? uint32_t(uint8_t(text[i + n])) & 0x3F : 0u; };
    const uint8_t first = uint8_t(text[i]);
    const size_t size = first < 0x80 ? 1 : first < 0xE0 ? 2 : first < 0xF0 ? 3 : 4;
    const uint32_t c = size == 1 ? first
                       : size == 2 ? (first & 0x1Fu) << 6 | byte(1)
                       : size == 3 ? (first & 0x0Fu) << 12 | byte(1) << 6 | byte(2)
                                   : (first & 7u) << 18 | byte(1) << 12 | byte(2) << 6 | byte(3);
    if (const char letter = PlainLetter(c)) {
      words.back() += letter;
    } else if (c == '&') {
      words.push_back("and");
      words.emplace_back();
    } else if (c == '\'' || c == '`' || c == 0xB4 || c == 0x2018 || c == 0x2019) {
    } else if (c >= 0x180 && !(c >= 0x2000 && c < 0x2070) && !(c >= 0x3000 && c < 0x3003)) {
      words.back() += text.substr(i, size);
    } else if (!words.back().empty()) {
      words.emplace_back();
    }
    i += size;
  }
  std::erase(words, "");
  for (std::string& word : words) {
    if (word == "n") word = "and";  // "Rock 'n' Roll"
  }
  return words;
}

bool Is(const std::string& word, std::initializer_list<std::string_view> of) { return std::find(of.begin(), of.end(), word) != of.end(); }

// "Part 2", "Pt. II": "part2", or nothing.
std::string PartOf(const std::vector<std::string>& words, size_t at) {
  constexpr std::string_view kRoman[] = {"i", "ii", "iii", "iv", "v", "vi", "vii", "viii", "ix", "x"};
  if (at + 1 >= words.size() || !Is(words[at], {"part", "pt", "parts", "pts"})) return {};
  const std::string& number = words[at + 1];
  if (std::all_of(number.begin(), number.end(), [](char c) { return c >= '0' && c <= '9'; })) return "part" + number;
  const auto roman = std::find(std::begin(kRoman), std::end(kRoman), number);
  return roman == std::end(kRoman) ? std::string() : "part" + std::to_string(roman - std::begin(kRoman) + 1);
}

// Whether what begins with this word says which version it is.
bool IsVersion(const std::vector<std::string>& words, size_t at) {
  const std::string& word = words[at];
  const std::string next = at + 1 < words.size() ? words[at + 1] : std::string();
  return Is(word, {"2x", "1x", "x2", "2xbass", "2xbp", "2xkick", "2xdrums", "feat", "ft", "featuring"}) ||
         (Is(word, {"double", "single"}) && Is(next, {"bass", "kick", "pedal"})) ||
         (at + 1 == words.size() && Is(word, {"live", "remastered", "remaster"}));
}

// The title's words up to its version's, as one; a part's number, a reprise too, always stay.
std::string KeyOf(const std::vector<std::string>& words) {
  std::string key;
  for (size_t i = 0; i < words.size(); ++i) {
    if (const std::string part = PartOf(words, i); !part.empty()) {
      key += part;
      ++i;
      continue;
    }
    if (i > 0 && IsVersion(words, i)) break;
    if (i == 0 && words.size() > 1 && words[i] == "the") continue;
    key += words[i];
  }
  return key;
}

std::string Joined(const std::vector<std::string>& words) { return std::accumulate(words.begin(), words.end(), std::string()); }

// ---- The add-ons ----

// The names the player gave songs in the game: "number<TAB>name<TAB>its own title" a line.
std::map<int, std::string> NewNames(const fs::path& exe_dir) {
  std::map<int, std::string> names;
  std::ifstream in(exe_dir / "renamed_songs.txt", std::ios::binary);
  for (std::string line; std::getline(in, line);) {
    while (!line.empty() && line.back() == '\r') line.pop_back();
    const size_t tab = line.find('\t');
    if (tab == std::string::npos) continue;
    const std::string name = line.substr(tab + 1, line.find('\t', tab + 1) - tab - 1);
    if (const int id = std::atoi(line.c_str()); id && !name.empty()) names[id] = name;
  }
  return names;
}

// The add-ons the game reads: a param.sfo each, in its folder or a source's folder of it; then those of the player's that
// are on (rb4_addons.txt).
std::vector<fs::path> AddOns(const fs::path& exe_dir) {
  std::vector<fs::path> addons;
  const auto is_addon = [](const fs::path& folder) {
    std::error_code ec;
    return fs::exists(folder / "sce_sys" / "param.sfo", ec);
  };
  std::error_code ec;
  for (fs::directory_iterator it(exe_dir / "addcont" / GAME_PS4_TITLE_ID, ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code inner;
    if (!it->is_directory(inner)) continue;
    if (is_addon(it->path())) {
      addons.push_back(it->path());
      continue;
    }
    for (fs::directory_iterator sub(it->path(), inner), last; !inner && sub != last; sub.increment(inner)) {
      if (is_addon(sub->path())) addons.push_back(sub->path());
    }
  }
  std::ifstream list(exe_dir / "rb4_addons.txt", std::ios::binary);
  for (std::string line; std::getline(list, line);) {
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
    if (!line.empty() && line[0] != '#') addons.push_back(fs::path(std::u8string(line.begin(), line.end())));
  }
  return addons;
}

// The sources whose songs Harmonix charted, as the game's song menu says it (song_sources.cpp).
bool ByHarmonix(const std::string& code) {
  return Is(code, {"rb1", "rb2", "rb3", "rb4", "rb1_dlc", "rb2_dlc", "rb3_dlc", "rb4_dlc", "lego", "greenday", "rbvr", "rb4_rivals"});
}

}  // namespace

std::array<std::string, 2> TitleKeys(const std::string& title) {
  // What is outside the brackets, and what of them stays: a part's number, a reprise.
  std::string outside, inside, kept;
  int depth = 0;
  for (const char c : title) {
    if (c == '(' || c == '[' || c == '{') {
      if (depth++ == 0) inside.clear();
      outside += ' ';
    } else if ((c == ')' || c == ']' || c == '}') && depth > 0) {
      if (--depth > 0) continue;
      const std::vector<std::string> words = Words(inside);
      for (size_t i = 0; i < words.size(); ++i) {
        kept += PartOf(words, i);
        if (words[i] == "reprise") kept += words[i];
      }
    } else {
      (depth > 0 ? inside : outside) += c;
    }
  }
  // "Song - Live at Wembley", "Song - 2x Bass Pedal": without what is after the dash.
  const auto without_tail = [](const std::string& text) {
    for (const std::string_view dash : {" - ", " \xE2\x80\x93 ", " \xE2\x80\x94 "}) {
      const size_t at = text.rfind(dash);
      if (at == std::string::npos || Words(text.substr(0, at)).empty()) continue;
      for (const std::string& word : Words(text.substr(at))) {
        if (Is(word, {"live", "remaster", "remastered", "version", "edit", "mix", "remix", "cover", "acoustic", "demo", "2x", "1x", "x2"})) {
          return text.substr(0, at);
        }
      }
    }
    return text;
  };
  std::array<std::string, 2> keys = {KeyOf(Words(without_tail(outside))) + kept, KeyOf(Words(without_tail(title)))};
  if (keys[0].empty()) keys[0] = keys[1];
  if (keys[0].empty()) keys = {title, title};  // signs only
  return keys;
}

std::string ArtistKey(const std::string& artist) {
  std::vector<std::string> words = Words(artist.substr(0, std::max<size_t>(artist.find(" ("), 1)));
  for (size_t i = 1; i < words.size(); ++i) {
    if (Is(words[i], {"feat", "ft", "featuring"})) words.resize(i);
  }
  if (words.size() > 1 && words[0] == "the") words.erase(words.begin());
  return Joined(words);
}

DuplicateScan FindDuplicates(const fs::path& exe_dir, std::atomic<int>& looked_at, const std::atomic<bool>& stop) {
  DuplicateScan scan;
  std::vector<SongCopy> songs;
  std::vector<std::string> own_titles;
  const std::map<int, std::string> names = NewNames(exe_dir);
  std::set<int> away;  // the game does not list them
  for (const RemovedSong& song : ReadRemovedSongs(exe_dir)) {
    if (song.hidden) away.insert(song.id);
  }
  std::map<std::string, std::string> sources;
  const auto add = [&](const std::string& record, const std::string& name, SongCopy song) {
    web::Song read;
    std::string code;
    song.id = At<int32_t>(record, 4);
    if (!web::ParseSong(record, name, &read, &code) || away.contains(song.id)) return;
    const auto renamed = names.find(song.id);
    song.title = renamed != names.end() ? renamed->second : read.title;
    song.artist = read.artist;
    song.album = read.album;
    song.year = read.year;
    song.seconds = int(read.length_ms / 1000.0 + 0.5);
    song.level = {read.level[web::kGuitar], read.level[web::kBass], read.level[web::kDrums], read.level[web::kVocals]};
    song.vocal_parts = At<int32_t>(record, 0x3A8);
    if (song.charter.empty() && (song.Disc() || ByHarmonix(code))) song.charter = "Harmonix";
    const auto [source, fresh] = sources.try_emplace(code);
    if (fresh) source->second = web::ValidUtf8(SourceName(exe_dir, code));
    song.source = source->second;
    ++scan.numbers[song.id];
    songs.push_back(std::move(song));
    own_titles.push_back(read.title);
    ++looked_at;
  };
  const std::vector<fs::path> addons = AddOns(exe_dir);
  const bool rivals = std::any_of(addons.begin(), addons.end(), [](const fs::path& a) { return a.filename() == "RBEXPANSIONPACK1"; });
  for (const std::string& record : DiscRecords(exe_dir / "assets", rivals)) add(record, "disc", {});
  const int disc = int(songs.size());
  for (const fs::path& addon : addons) {
    std::error_code ec;
    std::vector<fs::path> folders;
    for (fs::directory_iterator it(addon / "songs", ec), end; !ec && it != end; it.increment(ec)) {
      std::error_code inner;
      if (it->is_directory(inner)) folders.push_back(it->path());
    }
    SongCopy song;
    if (std::ifstream in(addon / "charter.txt", std::ios::binary); in) std::getline(in, song.charter);
    while (!song.charter.empty() && uint8_t(song.charter.back()) <= ' ') song.charter.pop_back();
    if (folders.size() > 1) song.pack = web::AddOnTitle(addon);
    for (const fs::path& folder : folders) {
      if (stop) return {};
      song.folder = Utf8(folder);
      song.bytes = 0;
      fs::path record;
      for (fs::directory_iterator file(folder, ec), end; !ec && file != end; file.increment(ec)) {
        std::error_code inner;
        if (const uint64_t size = file->file_size(inner); !inner) song.bytes += size;
        if (file->path().extension() == ".songdta_ps4") record = file->path();
      }
      if (!record.empty()) add(ReadAll(record), Utf8(record.stem()), song);
    }
  }
  scan.looked_at = int(songs.size());

  // Those with a key in common are one song: each has the number of the first of its group.
  std::vector<size_t> group(songs.size());
  std::iota(group.begin(), group.end(), size_t(0));
  const std::function<size_t(size_t)> first = [&](size_t i) { return group[i] == i ? i : group[i] = first(group[i]); };
  std::map<std::string, size_t> seen;
  for (size_t i = 0; i < songs.size(); ++i) {
    const std::string artist = ArtistKey(songs[i].artist);
    for (const std::string& key : TitleKeys(own_titles[i])) {
      const size_t a = first(seen.try_emplace(artist + '\n' + key, i).first->second), b = first(i);
      group[std::max(a, b)] = std::min(a, b);
    }
  }
  const Originals originals(exe_dir);
  std::map<size_t, DuplicateSong> found;
  for (size_t i = 0; i < songs.size(); ++i) {
    DuplicateSong& song = found[first(i)];
    if (song.copies.empty()) {
      song.title = own_titles[i];
      song.artist = songs[i].artist;
    }
    song.copies.push_back(std::move(songs[i]));
  }
  for (auto& [number, song] : found) {
    if (song.copies.size() < 2) continue;
    for (SongCopy& copy : song.copies) {
      if (copy.Disc()) continue;
      const fs::path folder(std::u8string(copy.folder.begin(), copy.folder.end()));
      copy.original = Utf8(originals.Of(folder.parent_path().parent_path()));
    }
    scan.songs.push_back(std::move(song));
  }
  std::sort(scan.songs.begin(), scan.songs.end(), [](const DuplicateSong& a, const DuplicateSong& b) {
    const std::string x = Joined(Words(a.title)), y = Joined(Words(b.title));
    return x != y ? x < y : a.artist < b.artist;
  });
  Log("duplicates: %d songs looked at, %d of them on the disc: %d are there more than once", scan.looked_at, disc, int(scan.songs.size()));
  return scan;
}

}  // namespace launcher

#endif
