// Songs that are in the game more than once (the DLC tab's "Duplicate songs"): the same title by the same artist, from
// another game, pack or charter. Read only; what becomes of them is marked_songs.h's.
//
// Titles are compared by their letters and digits, and without what makes a version of them: what is in brackets, "2x bass
// pedal", "- Live at ...". A part's number stays ("Another Brick in the Wall (Part 2)"). So "Song" and "Song (2x Drums)"
// are one song here; who looks at them says which to keep.

#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace launcher {

struct SongCopy {
  int id = 0;          // its number in the game
  std::string folder;  // its own, UTF-8; empty: on the game's disc
  std::string title;   // as the game shows it (renamed_songs.txt)
  std::string artist, album;
  std::string charter;  // empty: nobody says
  std::string source;   // where it is from ("Rock Band 4 DLC", "Clone Hero")
  std::string pack;     // the title of its add-on, when that has several songs
  std::array<int, 4> level{-1, -1, -1, -1};  // guitar, bass, drums, vocals: 0 to 6; -1: the song lacks it
  int vocal_parts = 0;
  int year = 0, seconds = 0;
  uint64_t bytes = 0;
  std::string original;  // what it was converted from, when that is known (Originals)
  bool Disc() const { return folder.empty(); }
};

struct DuplicateSong {
  std::string title, artist;  // the first copy's
  std::vector<SongCopy> copies;
};

struct DuplicateScan {
  std::vector<DuplicateSong> songs;  // by title
  int looked_at = 0;                 // songs in all
  std::map<int, int> numbers;        // how many songs have a number: the game lists one of them
};

// What two titles (and artists) have in common when they are the same song's. A title has two: without what is in its
// brackets, and with it ("(Don't Fear) The Reaper" is "Don't Fear the Reaper").
std::array<std::string, 2> TitleKeys(const std::string& title);
std::string ArtistKey(const std::string& artist);

// Looks through the game's own songs, its add-ons and those of the player's folder that are on. Songs taken out of the game
// are left out. `looked_at` counts; `stop` ends it early. Seconds, a large folder on a hard drive longer: off the UI thread.
DuplicateScan FindDuplicates(const std::filesystem::path& exe_dir, std::atomic<int>& looked_at, const std::atomic<bool>& stop);

}  // namespace launcher
