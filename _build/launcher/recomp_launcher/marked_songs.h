// The songs marked for deletion in the game (Back on a song in its song list), and what becomes of them (the DLC tab's
// "Marked songs").
//
// Three files next to RB4.exe, in UTF-8, a song a line, its fields between tabs:
//   marked_songs.txt    number, the song's folder, title, artist. The game writes it, and so does the launcher.
//   removed_songs.txt   number, the folder it was in, the folder it is in now (empty: deleted), title, artist. The game does
//                       not list a song whose number is here, wherever its files are: installed or converted again, it
//                       stays away until the player takes it back, or converts it on the Convert tab. With "=" before the number only the launcher reads the
//                       line: another copy with that number is still in the game.
//   removed_folder.txt  where the player wants the songs moved to.
//
// A song's folder is addcont\<title ID>\...\<add-on>\songs\<name>. An add-on with only that song goes as a whole; of one
// with more, the song's folder goes and the rest stays. What a song was converted from is only
// touched when the player asks for that.

#pragma once

#include <atomic>
#include <filesystem>
#include <string>
#include <vector>

namespace launcher {

struct MarkedSong {
  int id = 0;
  std::string folder, title, artist;  // UTF-8
  bool another = false;  // another song with this number stays in the game (duplicates.h): it is still to be listed
};

struct RemovedSong {
  int id = 0;
  std::string from, to;  // UTF-8, the add-on's folder or the song's in it; `to` empty: it was deleted
  std::string title, artist;
  bool hidden = true;  // the game does not list its number; not so while another copy with it is there
};

std::filesystem::path MarkedSongsFile(const std::filesystem::path& exe_dir);
std::vector<MarkedSong> ReadMarkedSongs(const std::filesystem::path& exe_dir);
bool WriteMarkedSongs(const std::filesystem::path& exe_dir, const std::vector<MarkedSong>& songs);
std::vector<RemovedSong> ReadRemovedSongs(const std::filesystem::path& exe_dir);

// Where songs are moved to: the player's choice, else "Removed songs" next to the launcher.
std::filesystem::path RemovedSongsFolder(const std::filesystem::path& exe_dir);
// Chooses it. False when the game's add-ons or the Clone Hero library are read from it: songs moved there would come back.
bool SetRemovedSongsFolder(const std::filesystem::path& exe_dir, const std::filesystem::path& folder);

struct SongsMoved {
  int done = 0;
  std::vector<std::string> failed;  // UTF-8: the song and why, a line each
};
// Takes the songs out of the game: moved to RemovedSongsFolder, or to the Recycle Bin. Those done are no longer marked;
// one that could not be moved is as before, and still marked. `progress` counts them. Run it off the UI thread, with the
// game closed. `originals`: what they were converted from goes to the Recycle Bin too, where it is known (Originals).
SongsMoved TakeSongsAway(const std::filesystem::path& exe_dir, const std::vector<MarkedSong>& songs, bool recycle,
                         std::atomic<int>& progress, bool originals = false);
// Puts a moved song back where it was, so that the game lists it again. One that was deleted is only allowed again: it is
// in the game once it is installed or converted another time.
SongsMoved TakeSongsBack(const std::filesystem::path& exe_dir, const std::vector<RemovedSong>& songs, std::atomic<int>& progress);

// The songs of this add-on are listed by the game again, if they were taken out of it: the player asked for them anew.
void AllowSongs(const std::filesystem::path& exe_dir, const std::filesystem::path& addon);

}  // namespace launcher
