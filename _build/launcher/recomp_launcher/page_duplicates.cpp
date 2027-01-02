// A PlayStation 4 game's DLC > Duplicate songs (duplicates.h): the songs that are in the game more than once, each with its
// copies under it: their instruments, charter and pack. The copies the player checks are moved or deleted as the marked
// songs are (marked_songs.h), and taken back on that page.

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <future>
#include <map>
#include <string>
#include <vector>

#include <imgui_internal.h>

#include "app.h"
#include "duplicates.h"
#include "game.h"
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

// A field of marked_songs.txt: a line, without tabs.
std::string OneLine(std::string text) {
  std::replace_if(text.begin(), text.end(), [](char c) { return c == '\t' || c == '\n' || c == '\r'; }, ' ');
  return text;
}

// The board's columns (page_marked_songs.cpp's, dp).
constexpr float kTop = 150.0f, kBottom = 90.0f, kListLeft = 402.0f, kPanelWidth = 550.0f, kMargin = 72.0f, kPanelGap = 40.0f;
constexpr Type kTitleType{Font::kTitle, 44, -0.02f};
constexpr Type kIntro{Font::kUiRegular, 20};
constexpr Type kCaps{Font::kMono, 13, 0.16f};
constexpr Type kPath{Font::kMonoBold, 19};
constexpr Type kSub{Font::kUiRegular, 16};
constexpr Type kSong{Font::kUiBold, 18};
constexpr Type kEmpty{Font::kUiRegular, 17};
constexpr ImU32 kRowText = Hex(0xE9E1DC);

}  // namespace

void App::ScanDuplicates() {
  if (duplicates_scan_.valid()) return;
  duplicates_read_ = 0;
  duplicates_scan_ = std::async(std::launch::async, [this, exe_dir = exe_dir_] {
    return FindDuplicates(exe_dir, duplicates_read_, duplicates_stop_);
  });
}

void App::MoveDuplicates(bool recycle, bool originals) {
  std::vector<MarkedSong> chosen;
  std::map<int, int> going;  // how many of a number
  for (const DuplicateSong& song : duplicates_.songs) {
    for (const SongCopy& copy : song.copies) {
      if (copy.Disc() || !duplicates_checked_.contains(copy.folder)) continue;
      chosen.push_back({copy.id, copy.folder, OneLine(copy.title), OneLine(copy.artist), false});
      ++going[copy.id];
    }
  }
  marked_notice_.clear();
  marked_failed_.clear();
  if (chosen.empty() || marked_work_.valid()) return;
  // One with the number stays: the game is to list that one still.
  for (MarkedSong& song : chosen) song.another = duplicates_.numbers[song.id] > going[song.id];
  marked_progress_ = 0;
  marked_total_ = int(chosen.size());
  marked_work_ = std::async(std::launch::async, [this, exe_dir = exe_dir_, chosen, recycle, originals] {
    return TakeSongsAway(exe_dir, chosen, recycle, marked_progress_, originals);
  });
}

void App::DuplicatesBoard(const ImRect& window) {
  ImGuiContext& g = *GImGui;
  ImDrawList* draw = ImGui::GetWindowDrawList();
  const float top = window.Min.y + Px(kTop);
  const float bottom = window.Max.y - Px(kBottom);
  const float left = window.Min.x + Px(kListLeft);
  const ImRect panel(ImVec2(window.Max.x - Px(kMargin + kPanelWidth), top), ImVec2(window.Max.x - Px(kMargin), bottom));
  const float right = panel.Min.x - Px(kPanelGap);
  const bool working = marked_work_.valid();
  const bool scanning = duplicates_scan_.valid();
  if (marked_folder_.empty()) ReadMarked();
  const bool busy = AddOnsBusy();
  const bool can = !working && !busy;

  // The songs every copy of which is checked go altogether: said before they do.
  size_t checked = 0;
  int whole = 0;
  std::vector<std::string> originals;  // the checked ones'
  for (const DuplicateSong& song : duplicates_.songs) {
    size_t here = 0;
    for (const SongCopy& copy : song.copies) {
      if (copy.Disc() || !duplicates_checked_.contains(copy.folder)) continue;
      ++here;
      if (!copy.original.empty()) originals.push_back(copy.original);
    }
    checked += here;
    whole += here == song.copies.size();
  }

  std::string& chosen = ps4_board_chosen_;
  ImGuiID chosen_id = 0;
  auto choose = [&](const std::string& key, bool hovered, ImGuiID id) {
    if ((g.NavId == id && g.NavCursorVisible) || hovered) chosen = key;
    if (chosen == key) chosen_id = id;
  };
  std::vector<std::array<ImGuiID, 2>> nav;

  // --- The title and its line ---
  DrawLabel(kTitleType, ImVec2(left, top), col::kText, t_.dup_title, Px(44.0f * 1.1f));
  float y = top + Px(44.0f * 1.1f + 8.0f);
  y += DrawParagraph(kIntro, ImVec2(left, y), right - left, 1.4f, ink::kWarmQuiet, t_.dup_intro);

  // --- The card: Scan, and the folder songs are moved to ---
  const ImRect card(ImVec2(left, y + Px(22.0f)), ImVec2(right, y + Px(22.0f + 92.0f)));
  {
    FillRect(card, Hex(0xFFFFFF, 9), 18.0f);
    StrokeRect(card, Hex(0xFFFFFF, 22), 18.0f);
    const float cy = card.GetCenter().y;
    const ImRect tile(ImVec2(card.Min.x + Px(24.0f), cy - Px(26.0f)), ImVec2(card.Min.x + Px(76.0f), cy + Px(26.0f)));
    FillRect(tile, Fade(col::kAccent, 0.16f), 12.0f);
    if (working || scanning) {
      const ImVec2 c = tile.GetCenter();
      const float start = float(ImGui::GetTime()) * 5.0f;
      draw->PathArcTo(c, Px(11.0f), start, start + 4.7f, 32);
      draw->PathStroke(col::kAccent, ImDrawFlags_None, Px(2.4f));
    } else {
      DrawIcon(Icon::kFolder, ImVec2(tile.GetCenter().x - Px(13.0f), tile.GetCenter().y - Px(13.0f)), 26.0f, col::kAccent, 1.9f);
    }
    PillSpec folder_spec = SoftPill(PadButton::kA);
    folder_spec.has_key = false;
    folder_spec.icon = Icon::kFolder;
    folder_spec.height = 48.0f;
    folder_spec.font = 18.0f;
    folder_spec.pad = 22.0f;
    PillSpec scan_spec = MainPill(PadButton::kA, 48.0f, 18.0f);
    scan_spec.has_key = false;
    scan_spec.icon = Icon::kRefresh;
    const char* const scan_label = duplicates_known_ ? t_.dup_scan_again : t_.dup_scan;
    const ImVec2 folder_pos(card.Max.x - Px(22.0f) - PillWidth(folder_spec, t_.dlc_change_folder), cy - Px(24.0f));
    const ImVec2 scan_pos(folder_pos.x - Px(12.0f) - PillWidth(scan_spec, scan_label), cy - Px(24.0f));
    const ItemState scan = PillButton("##dup_scan", scan_pos, scan_spec, scan_label, can);
    const ImGuiID scan_id = ImGui::GetItemID();
    if (scan.pressed) {
      marked_notice_.clear();
      marked_failed_.clear();
      ScanDuplicates();
    }
    choose("f", scan.hovered, scan_id);
    const ItemState change = PillButton("##dup_folder", folder_pos, folder_spec, t_.dlc_change_folder, !working);
    const ImGuiID folder_id = ImGui::GetItemID();
    if (change.pressed) BrowseRemovedFolder();
    if (g.NavId == folder_id && g.NavCursorVisible) {
      chosen = "f";
      chosen_id = folder_id;
    }
    if (!working) nav.push_back({can ? scan_id : folder_id, folder_id});
    page_focus_ = working ? 0 : can ? scan_id : folder_id;
    const float tx = tile.Max.x + Px(20.0f);
    LabelMid(kCaps, tx, card.Min.y + Px(32.0f), ink::kWarmNote, Ellipsize(kCaps, Upper(t_.marked_folder), scan_pos.x - Px(24.0f) - tx));
    LabelMid(kPath, tx, card.Min.y + Px(60.0f), col::kText, Ellipsize(kPath, Utf8Of(marked_folder_), scan_pos.x - Px(24.0f) - tx));
  }

  // --- The songs, and the copies of each ---
  y = card.Max.y + Px(26.0f);
  const float foot_h = Px(56.0f);
  const ImRect area(ImVec2(left, y), ImVec2(right + Px(16.0f), bottom - foot_h - Px(18.0f)));
  const SongCopy* shown = nullptr;  // the panel's
  if (duplicates_.songs.empty()) {
    const std::string text = scanning ? Format(t_.dup_scanning, int(duplicates_read_))
                             : duplicates_known_ ? Format(t_.dup_none, duplicates_.looked_at) : std::string(t_.dup_not_scanned);
    const float w = right - left - Px(80.0f);
    const float h = DrawParagraph(kEmpty, ImVec2(0, 0), w, 1.4f, 0, text, false);
    DrawParagraph(kEmpty, ImVec2(left + Px(40.0f), area.GetCenter().y - h * 0.5f), w, 1.4f, ink::kWarmOff, text);
  } else {
    BeginScroll("##duplicates", area);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float row_left = origin.x + Px(2.0f);
    const float row_right = origin.x + (right - left) - Px(2.0f);
    float ry = origin.y + Px(2.0f);
    int number = 0;
    for (const DuplicateSong& song : duplicates_.songs) {
      const std::string count = std::to_string(song.copies.size());
      const float count_w = MeasureText(kCaps, count).x;
      const std::string name = song.artist.empty() ? song.title : song.title + " \xC2\xB7 " + song.artist;
      LabelMid(kSong, row_left + Px(6.0f), ry + Px(14.0f), col::kText, Ellipsize(kSong, name, row_right - row_left - count_w - Px(36.0f)));
      LabelMid(kCaps, row_right - count_w - Px(12.0f), ry + Px(14.0f), ink::kWarmNote, count);
      ry += Px(36.0f);
      for (const SongCopy& copy : song.copies) {
        const std::string key = "c" + std::to_string(number++);
        const ImRect r(ImVec2(row_left, ry), ImVec2(row_right, ry + Px(64.0f)));
        // (The ones that cannot be checked have the focus too: the panel says what they are.)
        const ItemState item = Item(ImGui::GetID(key.c_str()), r);
        const ImGuiID id = ImGui::GetItemID();
        choose(key, item.hovered, id);
        nav.push_back({id, id});
        const bool on = chosen == key;
        if (on) shown = &copy;
        bool check = !copy.Disc() && duplicates_checked_.contains(copy.folder);
        if (item.pressed && can && !copy.Disc()) {
          if (check) {
            duplicates_checked_.erase(copy.folder);
          } else {
            duplicates_checked_.insert(copy.folder);
          }
          check = !check;
        }
        if (g.NavCursorVisible && g.NavId == id) {
          FillRect(r, Fade(col::kAccent, 0.12f), 14.0f);
          StrokeRect(r, col::kAccent, 14.0f, 2.0f);
        } else {
          FillRect(r, Hex(0xFFFFFF, on ? 16 : 8), 14.0f);
        }
        const ImVec2 at(r.Min.x + Px(30.0f), r.GetCenter().y);
        const ImRect box(ImVec2(at.x - Px(12.0f), at.y - Px(12.0f)), ImVec2(at.x + Px(12.0f), at.y + Px(12.0f)));
        if (copy.Disc()) {
          DrawIcon(Icon::kLock, ImVec2(at.x - Px(10.0f), at.y - Px(10.0f)), 20.0f, ink::kWarmQuiet, 1.8f);
        } else if (check) {
          FillRect(box, col::kAccent, 7.0f);
          DrawIcon(Icon::kCheck, ImVec2(at.x - Px(8.0f), at.y - Px(8.0f)), 16.0f, Hex(0x1B1614), 2.6f);
        } else {
          StrokeRect(box, Hex(0xFFFFFF, 90), 7.0f, 2.0f);
        }
        std::string line;
        const std::array<const char*, 4> parts = {t_.dup_guitar, t_.dup_bass, t_.dup_drums, t_.dup_vocals};
        for (size_t i = 0; i < parts.size(); ++i) {
          if (copy.level[i] >= 0) line += std::string(line.empty() ? "" : ", ") + parts[i];
        }
        if (line.empty()) line = t_.dup_no_parts;
        line += " \xC2\xB7 " + (copy.charter.empty() ? std::string(t_.dup_no_charter) : Format(t_.dup_charted_by, copy.charter.c_str()));
        line += " \xC2\xB7 " + (copy.Disc() ? std::string(t_.dup_on_disc) : copy.source);
        if (!copy.pack.empty() && copy.pack != copy.source) line += " \xC2\xB7 " + copy.pack;
        const float tx = r.Min.x + Px(60.0f), tw = r.Max.x - Px(20.0f) - tx;
        const Type name_type{on ? Font::kUiBold : Font::kUiSemiBold, 18};
        LabelMid(name_type, tx, r.GetCenter().y - Px(11.0f), on ? col::kText : kRowText, Ellipsize(name_type, copy.title, tw));
        LabelMid(kSub, tx, r.GetCenter().y + Px(13.0f), ink::kWarmQuiet, Ellipsize(kSub, line, tw));
        ry = r.Max.y + Px(6.0f);
      }
      ry += Px(14.0f);
    }
    ImGui::SetCursorScreenPos(origin);
    ImGui::Dummy(ImVec2(row_right - origin.x, ry - origin.y + Px(40.0f)));
    FadeScrollEnd(window, area);
    EndScroll();
  }

  // --- The foot: move or delete those with their check ---
  {
    const float cy = bottom - foot_h * 0.5f;
    float x = left;
    if (checked > 0 && !working) {
      std::array<ImGuiID, 2> foot{};  // the first and the last
      const auto button = [&](const char* id, const PillSpec& spec, const std::string& label) {
        const bool pressed = PillButton(id, ImVec2(x, cy - Px(26.0f)), spec, label, can).pressed;
        foot[1] = ImGui::GetItemID();
        if (!foot[0]) foot[0] = foot[1];
        x += PillWidth(spec, label) + Px(14.0f);
        return pressed;
      };
      const std::string all = whole == 0 ? std::string() : " " + (whole == 1 ? std::string(t_.dup_all_one) : Format(t_.dup_all, whole));
      const std::string move = Format(checked == 1 ? t_.marked_move_one : t_.marked_move, int(checked));
      const std::string remove = Format(checked == 1 ? t_.marked_delete_one : t_.marked_delete, int(checked));
      PillSpec spec = MainPill(PadButton::kA, 52.0f, 18.0f);
      spec.has_key = false;
      spec.icon = Icon::kFolder;
      if (button("##dup_move", spec, move)) {
        AskConfirm(move, Format(t_.dup_move_text, Utf8Of(marked_folder_).c_str()) + all, t_.marked_move_action,
                   [this] { MoveDuplicates(false); }, Icon::kFolder);
      }
      spec.look = PillLook::kDanger;
      spec.icon = Icon::kTrash;
      if (button("##dup_delete", spec, remove)) {
        AskConfirm(remove, t_.dup_delete_text + all, t_.marked_delete_action, [this] { MoveDuplicates(true); }, Icon::kTrash);
      }
      if (!originals.empty()) {
        const std::string both = checked == 1 ? std::string(t_.originals_delete_one) : Format(t_.originals_delete, int(checked));
        if (button("##dup_originals", spec, both)) {
          AskConfirm(both, OriginalsText(originals, checked) + all, t_.marked_delete_action, [this] { MoveDuplicates(true, true); }, Icon::kTrash);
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
    } else if (scanning) {
      notice = duplicates_.songs.empty() ? std::string() : Format(t_.dup_scanning, int(duplicates_read_));
      color = ink::kWarmQuiet;
    } else if (busy) {
      notice = game_running_ ? t_.marked_game_runs : t_.marked_wait;
      color = ink::kWarmQuiet;
    } else if (notice.empty() && !duplicates_.songs.empty() && checked == 0) {
      notice = Format(t_.dup_found, int(duplicates_.songs.size()), duplicates_.looked_at);
      color = ink::kWarmQuiet;
    }
    if (!notice.empty()) LabelMid(kSub, x, cy, color, Ellipsize(kSub, notice, right - x));
  }
  ColumnNav(nav);
  if (chosen_id) page_focus_ = chosen_id;
  if (!chosen_id) chosen = "f";

  // --- The panel: the chosen copy, or what this page does ---
  DrawPanel(panel, 24.0f);
  const ImRect inner(ImVec2(panel.Min.x + Px(36.0f), panel.Min.y + Px(36.0f)),
                     ImVec2(panel.Max.x - Px(36.0f), panel.Max.y - Px(30.0f)));
  float py = inner.Min.y, end = inner.Max.y;
  // What did not work, each with why: at the foot.
  if (!marked_failed_.empty()) {
    std::string text;
    for (size_t i = 0; i < marked_failed_.size() && i < 4; ++i) text += (i ? "\n" : "") + marked_failed_[i];
    if (marked_failed_.size() > 4) text += "\n...";
    const float h = PanelNote(inner, 0, Icon::kAlert, ink::kRed, 0, kRowText, text, false);
    PanelNote(inner, inner.Max.y - h, Icon::kAlert, ink::kRed, Fade(ink::kRed, 0.1f), kRowText, text);
    end -= h + Px(12.0f);
  }
  if (shown) {
    const SongCopy& copy = *shown;
    const bool check = duplicates_checked_.contains(copy.folder);
    py = PanelHeading(inner, py, t_.dup_title, copy.title, copy.Disc() ? t_.dup_row_disc : check ? t_.dup_row_goes : t_.dup_row_stays);
    if (duplicates_.numbers[copy.id] > 1) {
      py += PanelNote(inner, py, Icon::kInfo, col::kAccent, Fade(col::kAccent, 0.1f), kRowText, t_.dup_same_number) + Px(10.0f);
    }
    const auto fact = [&](const char* name, const std::string& value, bool path = false) {
      if (!value.empty() && py + Px(48.0f) <= end) py += PanelFact(inner, py, name, value, path);
    };
    fact(t_.convert_artist, copy.artist);
    const std::array<const char*, 4> parts = {t_.dup_guitar, t_.dup_bass, t_.dup_drums, t_.dup_vocals};
    for (size_t i = 0; i < parts.size(); ++i) {
      if (copy.level[i] < 0) continue;
      fact(parts[i], i == 3 && copy.vocal_parts > 1 ? Format(t_.dup_levels, copy.level[i], copy.vocal_parts) : Format(t_.dup_level, copy.level[i]));
    }
    fact(t_.dup_charter, copy.charter.empty() ? t_.dup_unknown : copy.charter);
    fact(t_.dup_pack, copy.pack);
    fact(t_.dup_source, copy.Disc() ? t_.dup_on_disc : copy.source);
    if (copy.seconds > 0) fact(t_.dup_length, Format("%d:%02d", copy.seconds / 60, copy.seconds % 60));
    if (copy.bytes > 0) fact(t_.dup_size, Format("%.1f MB", double(copy.bytes) / (1024.0 * 1024.0)));
    fact(t_.gx_dlc_file, copy.folder, true);
    fact(t_.originals_fact, copy.original, true);
    fact(t_.dup_album, copy.year > 0 && !copy.album.empty() ? copy.album + " (" + std::to_string(copy.year) + ")" : copy.album);
  } else {
    py = PanelHeading(inner, py, t_.gx_dlc_official, t_.dup_title, t_.dup_help);
    PanelNote(inner, py + Px(18.0f), Icon::kInfo, col::kAccent, Fade(col::kAccent, 0.1f), kRowText, t_.marked_clone_hero);
  }
}

}  // namespace launcher
