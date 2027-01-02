// A PlayStation 4 game's DLC > Marked songs (marked_songs.h): the songs marked for deletion in the game's song list, a row
// each with its check; at the foot those with it are moved to a folder of the player's (the card's) or deleted to the
// Recycle Bin, and the others stay on the list. Keep, on each, takes it off the list. Under them the songs taken away before, each to be taken back.

#include <SDL3/SDL_dialog.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <future>
#include <string>
#include <vector>

#include <imgui_internal.h>

#include "app.h"
#include "clone_hero_library.h"
#include "file_picker.h"
#include "game.h"
#include "launcher_log.h"
#include "marked_songs.h"
#include "pages.h"
#include "ui/backdrop.h"
#include "ui/board.h"

namespace launcher {

using namespace ui;

namespace {

std::string Utf8Of(const std::filesystem::path& path) {
  const std::u8string text = path.u8string();
  return std::string(text.begin(), text.end());
}

template <typename... Args>
std::string Format(const char* format, Args... args) {
  char text[1024];
  std::snprintf(text, sizeof(text), format, args...);
  return text;
}

// The board's columns (page_convert.cpp's, dp).
constexpr float kTop = 150.0f, kBottom = 90.0f, kListLeft = 402.0f, kPanelWidth = 550.0f, kMargin = 72.0f, kPanelGap = 40.0f;
constexpr Type kTitleType{Font::kTitle, 44, -0.02f};
constexpr Type kIntro{Font::kUiRegular, 20};
constexpr Type kCaps{Font::kMono, 13, 0.16f};
constexpr Type kPath{Font::kMonoBold, 19};
constexpr Type kSub{Font::kUiRegular, 16};
constexpr Type kEmpty{Font::kUiRegular, 17};
constexpr ImU32 kRowText = Hex(0xE9E1DC);

}  // namespace

void App::BrowseRemovedFolder() {
  // As BrowseCloneHero: the dialog answers on a thread of its own, PollMarkedSongs takes the folder.
  auto* holder = new std::shared_ptr<DialogResult>(marked_dialog_);
  ShowOpenFolderDialog(
      [](void* userdata, const char* const* folders, int) {
        auto* result = static_cast<std::shared_ptr<DialogResult>*>(userdata);
        if (folders && folders[0]) {
          std::lock_guard lock((*result)->mutex);
          (*result)->path = folders[0];
        }
        delete result;
      },
      holder, window_, nullptr, false);
}

bool App::AddOnsBusy() const {
  return game_running_ || dlc_listing_.valid() || dlc_scan_.valid() || clone_hero_scan_.valid() || duplicates_scan_.valid() ||
         clone_hero_conversion_.Get().state == Conversion::State::kRunning ||
         conversion_.Get().state == Conversion::State::kRunning || dlc_install_.Get().state == DlcInstall::State::kRunning;
}

void App::ReadMarked() {
  marked_songs_ = ReadMarkedSongs(exe_dir_);
  removed_songs_ = ReadRemovedSongs(exe_dir_);
  marked_folder_ = RemovedSongsFolder(exe_dir_);
  marked_read_at_ = std::chrono::steady_clock::now();
  // Each song's original is looked for once: this is read every second.
  std::map<std::string, std::string> known;
  std::optional<Originals> originals;
  for (const MarkedSong& song : marked_songs_) {
    if (const auto it = marked_originals_.find(song.folder); it != marked_originals_.end()) {
      known.insert(*it);
      continue;
    }
    if (!originals) originals.emplace(exe_dir_);
    const std::filesystem::path folder(std::u8string(song.folder.begin(), song.folder.end()));
    known[song.folder] = Utf8Of(originals->Of(folder.parent_path().parent_path()));
  }
  marked_originals_ = std::move(known);
}

std::string App::OriginalsText(const std::vector<std::string>& originals, size_t songs) const {
  std::string names;
  const size_t shown = std::min<size_t>(originals.size(), 3);
  for (size_t i = 0; i < shown; ++i) {
    const std::string& path = originals[i];
    names += (i ? ", " : "") + path.substr(path.find_last_of("/\\") + 1);
  }
  if (originals.size() > shown) names = Format(t_.originals_more, names.c_str(), int(originals.size() - shown));
  std::string text = Format(t_.originals_text, names.c_str());
  const size_t rest = songs - std::min(songs, originals.size());
  if (rest > 0) text += " " + (rest == 1 ? std::string(t_.originals_rest_one) : Format(t_.originals_rest, int(rest)));
  return text;
}

void App::PollMarkedSongs() {
  {
    std::optional<std::string> chosen;
    {
      std::lock_guard lock(marked_dialog_->mutex);
      chosen.swap(marked_dialog_->path);
    }
    if (chosen) {
      const std::filesystem::path folder(std::u8string(chosen->begin(), chosen->end()));
      marked_error_ = !SetRemovedSongsFolder(exe_dir_, folder);
      marked_notice_ = marked_error_ ? t_.marked_folder_refused : "";
      marked_failed_.clear();
      ReadMarked();
    }
  }
  if (marked_work_.valid() && marked_work_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
    const SongsMoved moved = marked_work_.get();
    marked_originals_.clear();
    marked_error_ = !moved.failed.empty();
    marked_notice_ = Format(moved.done == 1 ? t_.marked_done_one : t_.marked_done, moved.done);
    if (marked_error_) marked_notice_ += " " + Format(t_.marked_failed, int(moved.failed.size()));
    marked_failed_ = moved.failed;
    ReadMarked();
    ListDlc();
    ReadDlcLibrary();
    if (duplicates_known_) ScanDuplicates();  // what went, or came back
  }
  if (duplicates_scan_.valid() && duplicates_scan_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
    duplicates_ = duplicates_scan_.get();
    duplicates_known_ = true;
    std::set<std::string> there;
    for (const DuplicateSong& song : duplicates_.songs) {
      for (const SongCopy& copy : song.copies) {
        if (duplicates_checked_.contains(copy.folder)) there.insert(copy.folder);
      }
    }
    duplicates_checked_ = std::move(there);
  }
}

// Kept: off the list, and nothing else.
void App::KeepMarkedSong(int id) {
  std::vector<MarkedSong> marked = ReadMarkedSongs(exe_dir_);
  std::erase_if(marked, [id](const MarkedSong& song) { return song.id == id; });
  marked_error_ = !WriteMarkedSongs(exe_dir_, marked);
  marked_notice_ = marked_error_ ? t_.marked_list_failed : "";
  marked_failed_.clear();
  if (!marked_error_) marked_unchecked_.erase(id);
  ReadMarked();
}

// The others stay on the list: some can be moved, and then others deleted.
void App::MoveMarkedSongs(bool recycle, bool originals) {
  std::vector<MarkedSong> chosen;
  for (const MarkedSong& song : marked_songs_) {
    if (!marked_unchecked_.count(song.id)) chosen.push_back(song);
  }
  marked_notice_.clear();
  marked_failed_.clear();
  if (chosen.empty()) return;
  marked_progress_ = 0;
  marked_total_ = int(chosen.size());
  marked_work_ = std::async(std::launch::async, [this, exe_dir = exe_dir_, chosen, recycle, originals] {
    return TakeSongsAway(exe_dir, chosen, recycle, marked_progress_, originals);
  });
}

void App::MarkedSongsBoard(const ImRect& window) {
  ImGuiContext& g = *GImGui;
  ImDrawList* draw = ImGui::GetWindowDrawList();
  const float top = window.Min.y + Px(kTop);
  const float bottom = window.Max.y - Px(kBottom);
  const float left = window.Min.x + Px(kListLeft);
  const ImRect panel(ImVec2(window.Max.x - Px(kMargin + kPanelWidth), top), ImVec2(window.Max.x - Px(kMargin), bottom));
  const float right = panel.Min.x - Px(kPanelGap);
  const bool working = marked_work_.valid();
  // The game writes the list while it runs, and the files are small: read again every second.
  if (!working && std::chrono::steady_clock::now() - marked_read_at_ > std::chrono::seconds(1)) ReadMarked();
  // Not while the game plays, nor while the launcher itself reads or writes the add-ons.
  const bool busy = AddOnsBusy();
  const bool can = !working && !busy;
  size_t checked = 0;
  std::vector<std::string> originals;  // the checked ones'
  for (const MarkedSong& song : marked_songs_) {
    if (marked_unchecked_.count(song.id)) continue;
    ++checked;
    if (const auto it = marked_originals_.find(song.folder); it != marked_originals_.end() && !it->second.empty()) originals.push_back(it->second);
  }

  std::string& chosen = ps4_board_chosen_;
  ImGuiID chosen_id = 0;
  auto choose = [&](const std::string& key, bool hovered, ImGuiID id) {
    if ((g.NavId == id && g.NavCursorVisible) || hovered) chosen = key;
    if (chosen == key) chosen_id = id;
  };
  std::vector<std::array<ImGuiID, 2>> nav;

  // --- The title and its line ---
  DrawLabel(kTitleType, ImVec2(left, top), col::kText, t_.marked_title, Px(44.0f * 1.1f));
  float y = top + Px(44.0f * 1.1f + 8.0f);
  y += DrawParagraph(kIntro, ImVec2(left, y), right - left, 1.4f, ink::kWarmQuiet, t_.marked_intro);

  // --- The folder's card ---
  const ImRect card(ImVec2(left, y + Px(22.0f)), ImVec2(right, y + Px(22.0f + 92.0f)));
  {
    FillRect(card, Hex(0xFFFFFF, 9), 18.0f);
    StrokeRect(card, Hex(0xFFFFFF, 22), 18.0f);
    const float cy = card.GetCenter().y;
    const ImRect tile(ImVec2(card.Min.x + Px(24.0f), cy - Px(26.0f)), ImVec2(card.Min.x + Px(76.0f), cy + Px(26.0f)));
    FillRect(tile, Fade(col::kAccent, 0.16f), 12.0f);
    if (working) {
      const ImVec2 c = tile.GetCenter();
      const float start = float(ImGui::GetTime()) * 5.0f;
      draw->PathArcTo(c, Px(11.0f), start, start + 4.7f, 32);
      draw->PathStroke(col::kAccent, ImDrawFlags_None, Px(2.4f));
    } else {
      DrawIcon(Icon::kFolder, ImVec2(tile.GetCenter().x - Px(13.0f), tile.GetCenter().y - Px(13.0f)), 26.0f, col::kAccent, 1.9f);
    }
    PillSpec spec = SoftPill(PadButton::kA);
    spec.has_key = false;
    spec.icon = Icon::kFolder;
    spec.height = 48.0f;
    spec.font = 18.0f;
    spec.pad = 22.0f;
    const ImVec2 pos(card.Max.x - Px(22.0f) - PillWidth(spec, t_.dlc_change_folder), cy - Px(24.0f));
    const ItemState pill = PillButton("##marked_folder", pos, spec, t_.dlc_change_folder, !working);
    const ImGuiID id = ImGui::GetItemID();
    if (pill.pressed) BrowseRemovedFolder();
    choose("f", pill.hovered, id);
    if (!working) nav.push_back({id, id});
    page_focus_ = working ? 0 : id;
    const float tx = tile.Max.x + Px(20.0f);
    LabelMid(kCaps, tx, card.Min.y + Px(32.0f), ink::kWarmNote, Upper(t_.marked_folder));
    LabelMid(kPath, tx, card.Min.y + Px(60.0f), col::kText, Ellipsize(kPath, Utf8Of(marked_folder_), pos.x - Px(24.0f) - tx));
  }

  // --- The songs: marked, and taken away before ---
  y = card.Max.y + Px(26.0f);
  const float foot_h = Px(56.0f);
  const ImRect area(ImVec2(left, y), ImVec2(right + Px(16.0f), bottom - foot_h - Px(18.0f)));
  const RemovedSong* back = nullptr;
  int keep = 0;  // a song's number
  if (marked_songs_.empty() && removed_songs_.empty()) {
    const float w = right - left - Px(80.0f);
    const float h = DrawParagraph(kEmpty, ImVec2(0, 0), w, 1.4f, 0, t_.marked_empty, false);
    DrawParagraph(kEmpty, ImVec2(left + Px(40.0f), area.GetCenter().y - h * 0.5f), w, 1.4f, ink::kWarmOff, t_.marked_empty);
  } else {
    BeginScroll("##marked_songs", area);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float row_left = origin.x + Px(2.0f);
    const float row_right = origin.x + (right - left) - Px(2.0f);
    float ry = origin.y + Px(2.0f);
    const auto caption = [&](const char* text, size_t count) {
      LabelMid(kCaps, row_left + Px(6.0f), ry + Px(12.0f), ink::kWarmNote, Upper(text) + "  " + std::to_string(count));
      ry += Px(32.0f);
    };
    // A song's row: its background, its two lines and, at its right, its button. With `check` the rest of the row is an item
    // too. `mark` is where its check or icon goes.
    struct Pressed {
      bool row = false, button = false;
    };
    const auto row = [&](const std::string& key, const std::string& title, const std::string& line, bool check, bool faint,
                         Icon icon, const char* label, ImVec2& mark) {
      const ImRect r(ImVec2(row_left, ry), ImVec2(row_right, ry + Px(64.0f)));
      PillSpec spec = SoftPill(PadButton::kA);
      spec.has_key = false;
      spec.icon = icon;
      spec.height = 44.0f;
      spec.font = 17.0f;
      spec.pad = 20.0f;
      const float button_x = r.Max.x - Px(10.0f) - PillWidth(spec, label);
      Pressed pressed;
      const bool hovered = ImGui::IsMouseHoveringRect(r.Min, r.Max);
      ImGuiID row_id = 0;
      if (check) {
        pressed.row = Item(ImGui::GetID(key.c_str()), ImRect(r.Min, ImVec2(button_x - Px(8.0f), r.Max.y)), can).pressed;
        row_id = ImGui::GetItemID();
        choose(key, hovered, row_id);
      } else if (hovered) {
        chosen = key;
      }
      const bool on = chosen == key;
      if (row_id && g.NavCursorVisible && g.NavId == row_id) {
        FillRect(r, Fade(col::kAccent, 0.12f), 14.0f);
        StrokeRect(r, col::kAccent, 14.0f, 2.0f);
      } else {
        FillRect(r, Hex(0xFFFFFF, on ? 16 : 8), 14.0f);
      }
      const float tx = r.Min.x + Px(60.0f), tw = button_x - Px(20.0f) - tx;
      const Type name_type{on ? Font::kUiBold : Font::kUiSemiBold, 18};
      LabelMid(name_type, tx, r.GetCenter().y - Px(11.0f), faint ? ink::kWarmQuiet : on ? col::kText : kRowText, Ellipsize(name_type, title, tw));
      LabelMid(kSub, tx, r.GetCenter().y + Px(13.0f), ink::kWarmQuiet, Ellipsize(kSub, line, tw));
      mark = ImVec2(r.Min.x + Px(30.0f), r.GetCenter().y);
      const ItemState pill = PillButton((key + "##button").c_str(), ImVec2(button_x, r.GetCenter().y - Px(22.0f)), spec, label, can);
      const ImGuiID pill_id = ImGui::GetItemID();
      pressed.button = pill.pressed;
      // Left and right go between the two. The row stays the chosen one, and the focus where it is.
      if (g.NavId == pill_id && g.NavCursorVisible) chosen = key;
      if (chosen == key && (!row_id || g.NavId == pill_id)) chosen_id = pill_id;
      if (can) nav.push_back({row_id ? row_id : pill_id, pill_id});
      ry = r.Max.y + Px(6.0f);
      return pressed;
    };
    if (!marked_songs_.empty()) {
      caption(t_.marked_title, marked_songs_.size());
      for (size_t i = 0; i < marked_songs_.size(); ++i) {
        const MarkedSong& song = marked_songs_[i];
        const bool check = !marked_unchecked_.count(song.id);
        ImVec2 at;
        const Pressed pressed = row("m" + std::to_string(i), song.title, song.artist, true, !check, Icon::kNone, t_.marked_keep, at);
        if (pressed.button) keep = song.id;
        if (pressed.row) {
          if (check) {
            marked_unchecked_.insert(song.id);
          } else {
            marked_unchecked_.erase(song.id);
          }
        }
        const ImRect box(ImVec2(at.x - Px(12.0f), at.y - Px(12.0f)), ImVec2(at.x + Px(12.0f), at.y + Px(12.0f)));
        if (check) {
          FillRect(box, col::kAccent, 7.0f);
          DrawIcon(Icon::kCheck, ImVec2(at.x - Px(8.0f), at.y - Px(8.0f)), 16.0f, Hex(0x1B1614), 2.6f);
        } else {
          StrokeRect(box, Hex(0xFFFFFF, 90), 7.0f, 2.0f);
        }
      }
      ry += Px(14.0f);
    }
    if (!removed_songs_.empty()) {
      caption(t_.marked_removed, removed_songs_.size());
      for (size_t i = 0; i < removed_songs_.size(); ++i) {
        const RemovedSong& song = removed_songs_[i];
        ImVec2 at;
        const std::string line = (song.artist.empty() ? "" : song.artist + " \xC2\xB7 ") +
                                 (song.to.empty() ? t_.marked_was_deleted : t_.marked_was_moved);
        if (row("r" + std::to_string(i), song.title, line, false, false, Icon::kReset, t_.marked_back_action, at).button) back = &song;
        DrawIcon(song.to.empty() ? Icon::kTrash : Icon::kFolder, ImVec2(at.x - Px(10.0f), at.y - Px(10.0f)), 20.0f, ink::kWarmQuiet, 1.8f);
      }
    }
    ImGui::SetCursorScreenPos(origin);
    ImGui::Dummy(ImVec2(row_right - origin.x, ry - origin.y + Px(40.0f)));
    FadeScrollEnd(window, area);
    EndScroll();
  }
  if (keep) KeepMarkedSong(keep);
  if (back) {
    AskConfirm(t_.marked_back_title, Format(back->to.empty() ? t_.marked_back_deleted_text : t_.marked_back_text, back->title.c_str()),
               t_.marked_back_action,
               [this, song = *back] {
                 marked_notice_.clear();
                 marked_failed_.clear();
                 marked_progress_ = 0;
                 marked_total_ = 1;
                 marked_work_ = std::async(std::launch::async, [this, exe_dir = exe_dir_, song] {
                   return TakeSongsBack(exe_dir, {song}, marked_progress_);
                 });
               },
               Icon::kReset);
  }

  // --- The foot: move or delete those with their check ---
  {
    const float cy = bottom - foot_h * 0.5f;
    float x = left;
    if (!marked_songs_.empty() && !working) {
      std::array<ImGuiID, 2> foot{};  // the first and the last
      const auto button = [&](const char* id, const PillSpec& spec, const std::string& label) {
        const bool pressed = PillButton(id, ImVec2(x, cy - Px(26.0f)), spec, label, can).pressed;
        foot[1] = ImGui::GetItemID();
        if (!foot[0]) foot[0] = foot[1];
        x += PillWidth(spec, label) + Px(14.0f);
        return pressed;
      };
      PillSpec spec = MainPill(PadButton::kA, 52.0f, 18.0f);
      spec.has_key = false;
      if (checked > 0) {
        const std::string move = Format(checked == 1 ? t_.marked_move_one : t_.marked_move, int(checked));
        const std::string remove = Format(checked == 1 ? t_.marked_delete_one : t_.marked_delete, int(checked));
        spec.icon = Icon::kFolder;
        if (button("##marked_move", spec, move)) {
          AskConfirm(move, Format(t_.marked_move_text, Utf8Of(marked_folder_).c_str()), t_.marked_move_action,
                     [this] { MoveMarkedSongs(false); }, Icon::kFolder);
        }
        spec.look = PillLook::kDanger;
        spec.icon = Icon::kTrash;
        if (button("##marked_delete", spec, remove)) {
          AskConfirm(remove, t_.marked_delete_text, t_.marked_delete_action, [this] { MoveMarkedSongs(true); }, Icon::kTrash);
        }
        if (!originals.empty()) {
          const std::string both = checked == 1 ? std::string(t_.originals_delete_one) : Format(t_.originals_delete, int(checked));
          if (button("##marked_originals", spec, both)) {
            AskConfirm(both, OriginalsText(originals, checked), t_.marked_delete_action, [this] { MoveMarkedSongs(true, true); }, Icon::kTrash);
          }
        }
      }
      x += Px(6.0f);
      if (can) nav.push_back(foot);
    }
    std::string notice = marked_notice_;
    ImU32 color = marked_error_ ? ink::kRed : ink::kGreen;
    if (working) {
      notice = Format(t_.marked_working, std::min(int(marked_progress_) + 1, marked_total_), marked_total_);
      color = ink::kWarmQuiet;
    } else if (busy && !(marked_songs_.empty() && removed_songs_.empty())) {
      notice = game_running_ ? t_.marked_game_runs : t_.marked_wait;
      color = ink::kWarmQuiet;
    }
    if (!notice.empty()) LabelMid(kSub, x, cy, color, Ellipsize(kSub, notice, right - x));
  }
  ColumnNav(nav);
  if (chosen_id) page_focus_ = chosen_id;
  if (!chosen_id) chosen = "f";

  // --- The panel: the chosen song, or what this page does ---
  DrawPanel(panel, 24.0f);
  const ImRect inner(ImVec2(panel.Min.x + Px(36.0f), panel.Min.y + Px(36.0f)),
                     ImVec2(panel.Max.x - Px(36.0f), panel.Max.y - Px(30.0f)));
  float py = inner.Min.y;
  const bool taken = chosen[0] == 'r' && chosen.size() > 1;
  const size_t at = taken ? size_t(std::atoi(chosen.c_str() + 1)) : chosen.size() > 1 && chosen[0] == 'm' ? size_t(std::atoi(chosen.c_str() + 1)) : SIZE_MAX;
  if (!taken && at < marked_songs_.size()) {
    const MarkedSong& song = marked_songs_[at];
    py = PanelHeading(inner, py, t_.marked_title, song.title,
                      marked_unchecked_.count(song.id) ? t_.marked_row_kept : t_.marked_row_goes);
    if (!song.artist.empty()) py += PanelFact(inner, py, t_.convert_artist, song.artist);
    py += PanelFact(inner, py, t_.gx_dlc_file, song.folder, true);
    if (const auto it = marked_originals_.find(song.folder); it != marked_originals_.end() && !it->second.empty()) {
      PanelFact(inner, py, t_.originals_fact, it->second, true);
    }
  } else if (taken && at < removed_songs_.size()) {
    const RemovedSong& song = removed_songs_[at];
    py = PanelHeading(inner, py, t_.marked_removed, song.title, song.to.empty() ? t_.marked_row_deleted : t_.marked_row_moved);
    if (!song.artist.empty()) py += PanelFact(inner, py, t_.convert_artist, song.artist);
    if (!song.to.empty()) PanelFact(inner, py, t_.gx_dlc_file, song.to, true);
  } else {
    py = PanelHeading(inner, py, t_.gx_dlc_official, t_.marked_title, t_.marked_help);
    py += PanelNote(inner, py + Px(18.0f), Icon::kInfo, col::kAccent, Fade(col::kAccent, 0.1f), kRowText, t_.marked_clone_hero) + Px(18.0f);
  }
  // What did not work, each with why.
  if (!marked_failed_.empty()) {
    std::string text;
    for (size_t i = 0; i < marked_failed_.size() && i < 4; ++i) text += (i ? "\n" : "") + marked_failed_[i];
    if (marked_failed_.size() > 4) text += "\n...";
    const float h = PanelNote(inner, 0, Icon::kAlert, ink::kRed, 0, kRowText, text, false);
    PanelNote(inner, inner.Max.y - h, Icon::kAlert, ink::kRed, Fade(ink::kRed, 0.1f), kRowText, text);
  }
}

}  // namespace launcher
