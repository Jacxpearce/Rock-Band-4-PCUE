#include "marked_songs.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <system_error>

#ifdef _WIN32
#include <windows.h>

#include <shellapi.h>
#else
#include "posix.h"
#endif

#include "clone_hero_library.h"
#include "dlc.h"
#include "launcher_log.h"

namespace launcher {

namespace fs = std::filesystem;

namespace {

std::string Utf8(const fs::path& path) {
  const std::u8string text = path.u8string();
  return std::string(text.begin(), text.end());
}
fs::path PathOfUtf8(const std::string& text) { return fs::path(std::u8string(text.begin(), text.end())); }

template <size_t N>
std::vector<std::array<std::string, N>> ReadLines(const fs::path& file) {
  std::vector<std::array<std::string, N>> lines;
  std::ifstream in(file, std::ios::binary);
  for (std::string line; std::getline(in, line);) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    std::array<std::string, N> fields;
    size_t at = 0;
    for (std::string& field : fields) {
      const size_t end = std::min(line.find('\t', at), line.size());
      field = line.substr(at, end - at);
      at = std::min(end + 1, line.size());
    }
    if (std::atoi(fields[0].c_str() + fields[0].starts_with('=')) != 0 && !fields[1].empty()) lines.push_back(std::move(fields));
  }
  return lines;
}

// All of it or nothing: written beside it first. Without a line there is no file.
bool WriteText(const fs::path& file, const std::string& text) {
  std::error_code ec;
  if (text.empty()) {
    fs::remove(file, ec);
    return !ec;
  }
  fs::path part = file;
  part += ".part";
  {
    std::ofstream out(part, std::ios::binary | std::ios::trunc);
    out << text;
    if (!out.flush()) return false;
  }
  fs::rename(part, file, ec);
  return !ec;
}

fs::path RemovedFile(const fs::path& exe_dir) { return exe_dir / "removed_songs.txt"; }

bool WriteRemoved(const fs::path& exe_dir, const std::vector<RemovedSong>& songs) {
  std::string text;
  for (const RemovedSong& s : songs) {
    text += (s.hidden ? "" : "=") + std::to_string(s.id) + '\t' + s.from + '\t' + s.to + '\t' + s.title + '\t' + s.artist + '\n';
  }
  return WriteText(RemovedFile(exe_dir), text);
}

// Whether `path` is `folder` or in it, as Windows compares names.
bool IsInOrSame(const fs::path& path, const fs::path& folder) {
  if (folder.empty()) return false;
  std::error_code ec;
  const auto plain = [&](const fs::path& p) {
    fs::path full = fs::weakly_canonical(p, ec);
    if (ec) full = fs::absolute(p, ec).lexically_normal();
    if (!full.has_filename()) full = full.parent_path();  // "E:\Songs\"
    std::wstring text = full.wstring();
#ifdef _WIN32
    CharLowerBuffW(text.data(), DWORD(text.size()));
#endif
    return fs::path(text);
  };
  const fs::path a = plain(path), b = plain(folder);
  const auto [end, rest] = std::mismatch(b.begin(), b.end(), a.begin(), a.end());
  (void)rest;
  return end == b.end();
}

// The song's add-on: only one the game reads (the list is a text file anybody can write in), or empty.
fs::path AddOnOf(const fs::path& exe_dir, const fs::path& song) {
  std::error_code ec;
  const fs::path addon = song.parent_path().parent_path();
  if (song.filename().empty() || song.parent_path().filename() != "songs" || !fs::exists(addon / "sce_sys" / "param.sfo", ec)) return {};
  for (const fs::path& top : AddOnFolders(exe_dir)) {
    if (IsInOrSame(addon.parent_path(), top)) return addon;
  }
  return {};
}

int SongsIn(const fs::path& addon) {
  int count = 0;
  std::error_code ec;
  for (fs::directory_iterator it(addon / "songs", ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code inner;
    count += it->is_directory(inner);
  }
  return count;
}

std::string Why(const std::error_code& ec) {
#ifdef _WIN32
  // (message() is in the system's own code page.)
  return "Windows error " + std::to_string(ec.value()) +
         (ec.value() == ERROR_SHARING_VIOLATION || ec.value() == ERROR_ACCESS_DENIED ? ": a file is in use, or may not be changed" :
          ec.value() == ERROR_DISK_FULL ? ": the drive is full" : "");
#else
  return ec.message();
#endif
}

// A folder moved, to another drive too: copied then, compared, and only then deleted here. On an error what was there is
// still there, and nothing is left at the other end.
std::error_code MoveFolder(const fs::path& from, const fs::path& to) {
  std::error_code ec;
  fs::create_directories(to.parent_path(), ec);
  if (ec) return ec;
  if (fs::exists(to, ec)) return std::make_error_code(std::errc::file_exists);
  fs::rename(from, to, ec);
  if (!ec || ec != std::errc::cross_device_link) return ec;
  std::error_code ignored;
  fs::copy(from, to, fs::copy_options::recursive, ec);
  for (fs::recursive_directory_iterator it(from, ec), end; !ec && it != end; it.increment(ec)) {
    if (!it->is_regular_file(ec) || ec) continue;
    const uint64_t size = it->file_size(ec);
    if (!ec && fs::file_size(to / it->path().lexically_relative(from), ec) != size && !ec) {
      ec = std::make_error_code(std::errc::io_error);
    }
    if (ec) break;
  }
  if (ec) {
    fs::remove_all(to, ignored);
    return ec;
  }
  fs::remove_all(from, ignored);
  if (ignored) Log("marked songs: %s is copied, but not all of it could be deleted", Utf8(from).c_str());
  return {};
}

bool ToRecycleBin(const fs::path& folder) {
#ifdef _WIN32
  // As profiles::Recycle, but Windows asks where there is no Recycle Bin, or it is too small: it would delete for good.
  std::wstring from = folder.wstring();
  from.append(2, L'\0');
  SHFILEOPSTRUCTW operation = {};
  operation.wFunc = FO_DELETE;
  operation.pFrom = from.c_str();
  operation.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_WANTNUKEWARNING | FOF_SILENT | FOF_NOERRORUI;
  return SHFileOperationW(&operation) == 0 && !operation.fAnyOperationsAborted;
#else
  return posix::MoveToTrash(folder);
#endif
}

// A source's folder with nothing in it any more goes too, as the launcher does with its own.
void DropEmptyGroup(const fs::path& exe_dir, const fs::path& group) {
  std::error_code ec;
  for (const fs::path& top : AddOnFolders(exe_dir)) {
    if (fs::equivalent(group, top, ec)) return;
  }
  if (fs::is_directory(group, ec) && fs::is_empty(group, ec) && !ec) fs::remove(group, ec);
}

std::string Label(const std::string& title, const std::string& artist) {
  return artist.empty() ? title : title + " (" + artist + ")";
}

}  // namespace

fs::path MarkedSongsFile(const fs::path& exe_dir) { return exe_dir / "marked_songs.txt"; }

std::vector<MarkedSong> ReadMarkedSongs(const fs::path& exe_dir) {
  std::vector<MarkedSong> songs;
  for (auto& f : ReadLines<4>(MarkedSongsFile(exe_dir))) songs.push_back({std::atoi(f[0].c_str()), f[1], f[2], f[3], false});
  return songs;
}

bool WriteMarkedSongs(const fs::path& exe_dir, const std::vector<MarkedSong>& songs) {
  std::string text;
  for (const MarkedSong& s : songs) text += std::to_string(s.id) + '\t' + s.folder + '\t' + s.title + '\t' + s.artist + '\n';
  return WriteText(MarkedSongsFile(exe_dir), text);
}

std::vector<RemovedSong> ReadRemovedSongs(const fs::path& exe_dir) {
  std::vector<RemovedSong> songs;
  for (auto& f : ReadLines<5>(RemovedFile(exe_dir))) {
    const bool hidden = !f[0].starts_with('=');
    songs.push_back({std::atoi(f[0].c_str() + !hidden), f[1], f[2], f[3], f[4], hidden});
  }
  return songs;
}

fs::path RemovedSongsFolder(const fs::path& exe_dir) {
  std::ifstream in(exe_dir / "removed_folder.txt", std::ios::binary);
  std::string line;
  std::getline(in, line);
  while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
  return line.empty() ? exe_dir / "Removed songs" : PathOfUtf8(line);
}

bool SetRemovedSongsFolder(const fs::path& exe_dir, const fs::path& folder) {
  std::vector<fs::path> read = AddOnFolders(exe_dir);
  read.push_back(CloneHeroFolder(exe_dir));
  for (const fs::path& top : read) {
    if (IsInOrSame(folder, top)) return false;
  }
  return WriteText(exe_dir / "removed_folder.txt", Utf8(folder) + '\n');
}

SongsMoved TakeSongsAway(const fs::path& exe_dir, const std::vector<MarkedSong>& songs, bool recycle, std::atomic<int>& progress, bool originals) {
  SongsMoved result;
  const Originals known(exe_dir);
  const fs::path removed_to = RemovedSongsFolder(exe_dir);
  for (const MarkedSong& song : songs) {
    std::error_code ec;
    const std::string label = Label(song.title, song.artist);
    const fs::path folder = PathOfUtf8(song.folder);
    std::string failed;
    fs::path original;
    const bool there = fs::is_directory(folder, ec);
    const fs::path addon = there ? AddOnOf(exe_dir, folder) : fs::path();
    if (!there) {
      failed = "its folder is not there any more";
    } else if (addon.empty()) {
      failed = "it is not in a folder of the game's add-ons";
    } else {
      const bool whole = SongsIn(addon) <= 1;
      if (originals) original = known.Of(addon);  // while the add-on can still say it
      const fs::path from = whole ? addon : folder;
      fs::path to;
      if (!recycle) {
        const fs::path wanted = removed_to / addon.filename();
        to = wanted;
        for (int n = 2; fs::exists(whole ? to : to / "songs" / folder.filename(), ec) && n < 1000; ++n) {
          to = wanted;
          to += " (" + std::to_string(n) + ")";
        }
        if (!whole) to = to / "songs" / folder.filename();
      }
      // On the list before it goes: if the launcher ends in between, the song is only hidden, and can be taken back.
      std::vector<RemovedSong> removed = ReadRemovedSongs(exe_dir);
      const std::vector<RemovedSong> before = removed;
      std::erase_if(removed, [&](const RemovedSong& r) { return r.id == song.id && r.to.empty() && r.from == Utf8(from); });
      removed.push_back({song.id, Utf8(from), Utf8(to), song.title, song.artist, !song.another});
      if (!WriteRemoved(exe_dir, removed)) {
        failed = "removed_songs.txt could not be written";
      } else {
        if (recycle) {
          if (!ToRecycleBin(from)) failed = "it could not be moved to the Recycle Bin";
        } else if (const std::error_code error = MoveFolder(from, to)) {
          failed = Why(error);
        }
        if (!failed.empty() && fs::is_directory(from, ec)) WriteRemoved(exe_dir, before);
      }
      if (failed.empty() && whole) DropEmptyGroup(exe_dir, addon.parent_path());
    }
    if (failed.empty()) {
      ++result.done;
      std::vector<MarkedSong> marked = ReadMarkedSongs(exe_dir);
      std::erase_if(marked, [&](const MarkedSong& m) {
        return m.id == song.id && (!song.another || IsInOrSame(PathOfUtf8(m.folder), folder));
      });
      WriteMarkedSongs(exe_dir, marked);
    } else {
      result.failed.push_back(label + ": " + failed);
    }
    if (failed.empty() && !original.empty()) {
      const bool gone = ToRecycleBin(original);
      if (!gone) result.failed.push_back(label + ": it is out of the game, but its original could not be deleted: " + Utf8(original));
      // The library is not to look for it any more: it would take its add-on away, were the song converted again.
      if (gone) ForgetCloneHeroSong(exe_dir, Utf8(addon.filename()));
      Log("marked songs: %s: its original %s%s", label.c_str(), Utf8(original).c_str(), gone ? ": to the Recycle Bin" : " could not be deleted");
    }
    Log("marked songs: %s: %s%s", label.c_str(), failed.empty() ? (recycle ? "to the Recycle Bin" : "moved") : "not moved: ", failed.c_str());
    ++progress;
  }
  return result;
}

SongsMoved TakeSongsBack(const fs::path& exe_dir, const std::vector<RemovedSong>& songs, std::atomic<int>& progress) {
  SongsMoved result;
  // Whole add-ons first: a song of a pack goes back into its pack.
  std::vector<RemovedSong> order = songs;
  const auto in_pack = [](const RemovedSong& s) { return PathOfUtf8(s.from).parent_path().filename() == "songs"; };
  std::stable_partition(order.begin(), order.end(), [&](const RemovedSong& s) { return !in_pack(s); });
  for (const RemovedSong& song : order) {
    std::error_code ec;
    std::string failed;
    const fs::path from = PathOfUtf8(song.from), to = PathOfUtf8(song.to);
    if (!song.to.empty() && !fs::exists(from, ec)) {
      if (!fs::is_directory(to, ec)) {
        failed = "it is not in the folder it was moved to any more";
      } else if (in_pack(song) && !fs::exists(from.parent_path().parent_path() / "sce_sys" / "param.sfo", ec)) {
        failed = "the add-on it belongs to is not in the game: take that one back first";
      } else if (const std::error_code error = MoveFolder(to, from)) {
        failed = Why(error);
      } else if (in_pack(song)) {
        // What the move made for it: <add-on>\songs, when nothing else is in them.
        fs::remove(to.parent_path(), ec);
        fs::remove(to.parent_path().parent_path(), ec);
      }
    }
    if (failed.empty()) {
      std::vector<RemovedSong> removed = ReadRemovedSongs(exe_dir);
      std::erase_if(removed, [&](const RemovedSong& r) { return r.id == song.id && r.to == song.to && r.from == song.from; });
      for (RemovedSong& r : removed) r.hidden = r.hidden && r.id != song.id;  // this one is to be listed
      if (!WriteRemoved(exe_dir, removed)) failed = "removed_songs.txt could not be written";
      // A song made from the Clone Hero library: made again at its next reading, as its add-on is not there.
      if (song.to.empty()) ForgetCloneHeroSong(exe_dir, Utf8(from.filename()));
    }
    if (failed.empty()) {
      ++result.done;
    } else {
      result.failed.push_back(Label(song.title, song.artist) + ": " + failed);
    }
    Log("marked songs: %s: %s%s", Label(song.title, song.artist).c_str(), failed.empty() ? "back in the game" : "not taken back: ", failed.c_str());
    ++progress;
  }
  return result;
}

void AllowSongs(const fs::path& exe_dir, const fs::path& addon) {
  std::vector<RemovedSong> removed = ReadRemovedSongs(exe_dir);
  if (removed.empty()) return;
  bool changed = false;
  std::error_code ec;
  for (fs::directory_iterator song(addon / "songs", ec), end; !ec && song != end; song.increment(ec)) {
    std::error_code inner;
    for (fs::directory_iterator file(song->path(), inner), last; !inner && file != last; file.increment(inner)) {
      if (file->path().extension() != ".songdta_ps4") continue;
      int32_t id = 0;  // (at 4)
      std::ifstream in(file->path(), std::ios::binary);
      if (!in.seekg(4) || !in.read(reinterpret_cast<char*>(&id), sizeof(id))) continue;
      // A deleted one is here again. A moved one is still where it was moved to, and can be taken back.
      if (std::erase_if(removed, [&](const RemovedSong& r) { return r.id == id && r.to.empty(); }) > 0) changed = true;
      for (RemovedSong& r : removed) {
        if (r.id != id || !r.hidden) continue;
        r.hidden = false;
        changed = true;
      }
    }
  }
  if (!changed) return;
  const bool written = WriteRemoved(exe_dir, removed);
  Log("marked songs: %s was taken out of the game before: %s", Utf8(addon.filename()).c_str(), written ? "listed again" : "removed_songs.txt could not be written");
}

}  // namespace launcher
