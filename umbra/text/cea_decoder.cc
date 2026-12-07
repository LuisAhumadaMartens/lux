#include "umbra/text/cea_decoder.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace umbra::text {
namespace {

constexpr size_t kRows = 15;
constexpr size_t kColumns = 32;
constexpr size_t kWindows = 8;
constexpr size_t kMaxPacketBytes = 128;
using Screen = std::vector<std::vector<uint32_t>>;

Screen MakeScreen() { return {kRows, std::vector<uint32_t>(kColumns, ' ')}; }

void Clear(Screen& screen) {
  for (auto& row : screen) {
    std::ranges::fill(row, ' ');
  }
}

uint32_t Map608(uint8_t value) {
  if (value >= 0x20 && value <= 0x7F) {
    switch (value) {
      case 0x2A:
        return 0x00E1;
      case 0x5C:
        return 0x00E9;
      case 0x5E:
        return 0x00ED;
      case 0x5F:
        return 0x00F3;
      case 0x60:
        return 0x00FA;
      case 0x7B:
        return 0x00E7;
      case 0x7C:
        return 0x00F7;
      case 0x7D:
        return 0x00D1;
      case 0x7E:
        return 0x00F1;
      case 0x7F:
        return 0x2588;
      default:
        return value;
    }
  }
  return 0;
}

uint32_t MapSpecial608(uint8_t value) {
  constexpr std::array<uint32_t, 16> special = {
      0x00AE, 0x00B0, 0x00BD, 0x00BF, 0x2122, 0x00A2, 0x00A3, 0x266A,
      0x00E0, 0x00A0, 0x00E8, 0x00E2, 0x00EA, 0x00EE, 0x00F4, 0x00FB};
  return value >= 0x30 && value <= 0x3F ? special.at(value - 0x30) : 0;
}

uint32_t MapExtended608(uint8_t first, uint8_t value) {
  constexpr std::array<uint32_t, 32> extended = {
      0x00C1, 0x00C9, 0x00D3, 0x00DA, 0x00DC, 0x00FC, 0x2018, 0x00A1,
      0x002A, 0x2019, 0x2014, 0x00A9, 0x2120, 0x2022, 0x201C, 0x201D,
      0x00C0, 0x00C2, 0x00C7, 0x00C8, 0x00CA, 0x00CB, 0x00EB, 0x00CE,
      0x00CF, 0x00EF, 0x00D4, 0x00D9, 0x00F9, 0x00DB, 0x00AB, 0x00BB};
  constexpr std::array<uint32_t, 32> extended2 = {
      0x00C3, 0x00E3, 0x00CD, 0x00CC, 0x00EC, 0x00D2, 0x00F2, 0x00D5,
      0x00F5, 0x007B, 0x007D, 0x005C, 0x005E, 0x005F, 0x007C, 0x007E,
      0x00C4, 0x00E4, 0x00D6, 0x00F6, 0x00DF, 0x00A5, 0x00A4, 0x00A6,
      0x00C5, 0x00E5, 0x00D8, 0x00F8, 0x250C, 0x2510, 0x2514, 0x2518};
  if (value < 0x20 || value > 0x3F) {
    return 0;
  }
  return first == 0x13 ? extended2.at(value - 0x20) : extended.at(value - 0x20);
}

std::string Utf8(uint32_t value) {
  std::string text;
  if (value <= 0x7F) {
    text.push_back(static_cast<char>(value));
  } else if (value <= 0x7FF) {
    text.push_back(static_cast<char>(0xC0 | (value >> 6)));
    text.push_back(static_cast<char>(0x80 | (value & 0x3F)));
  } else {
    text.push_back(static_cast<char>(0xE0 | (value >> 12)));
    text.push_back(static_cast<char>(0x80 | ((value >> 6) & 0x3F)));
    text.push_back(static_cast<char>(0x80 | (value & 0x3F)));
  }
  return text;
}

uint32_t Map708G2(uint8_t value) {
  switch (value) {
    case 0x20:
      return 0x0020;
    case 0x21:
      return 0x00A0;
    case 0x25:
      return 0x2026;
    case 0x2A:
      return 0x0160;
    case 0x2C:
      return 0x0152;
    case 0x30:
      return 0x2588;
    case 0x31:
      return 0x2018;
    case 0x32:
      return 0x2019;
    case 0x33:
      return 0x201C;
    case 0x34:
      return 0x201D;
    case 0x35:
      return 0x2022;
    case 0x39:
      return 0x2122;
    case 0x3A:
      return 0x0161;
    case 0x3C:
      return 0x0153;
    case 0x3D:
      return 0x2120;
    case 0x3F:
      return 0x0178;
    case 0x76:
      return 0x215B;
    case 0x77:
      return 0x215C;
    case 0x78:
      return 0x215D;
    case 0x79:
      return 0x215E;
    case 0x7A:
      return 0x2502;
    case 0x7B:
      return 0x2510;
    case 0x7C:
      return 0x2514;
    case 0x7D:
      return 0x2500;
    case 0x7E:
      return 0x2518;
    case 0x7F:
      return 0x250C;
    default:
      return 0;
  }
}

struct ScreenContent {
  std::string text;
  uint8_t row = 0;
  uint8_t column = 0;
};

ScreenContent ScreenOf(const Screen& screen) {
  struct Extent {
    size_t row = 0;
    size_t first = 0;
    size_t last = 0;
  };
  std::vector<Extent> extents;
  for (size_t index = 0; index < screen.size(); ++index) {
    const auto& row = screen[index];
    size_t last = row.size();
    while (last > 0 && row[last - 1] == ' ') {
      --last;
    }
    size_t first = 0;
    while (first < last && row[first] == ' ') {
      ++first;
    }
    if (first < last) {
      extents.push_back({index, first, last});
    }
  }
  ScreenContent content;
  if (extents.empty()) {
    return content;
  }
  size_t indent = extents.front().first;
  for (const Extent& extent : extents) {
    indent = std::min(indent, extent.first);
  }
  content.row = static_cast<uint8_t>(extents.front().row);
  content.column = static_cast<uint8_t>(indent);
  for (const Extent& extent : extents) {
    if (!content.text.empty()) {
      content.text.push_back('\n');
    }
    for (size_t column = indent; column < extent.last; ++column) {
      content.text += Utf8(screen[extent.row][column]);
    }
  }
  return content;
}

struct Channel {
  Screen displayed = MakeScreen();
  Screen non_displayed = MakeScreen();
  uint8_t row = 14;
  uint8_t column = 0;
  uint8_t roll_rows = 2;
  bool roll_up = false;
  bool paint_on = false;
};

struct Last608Control {
  uint8_t first = 0;
  uint8_t second = 0;
  bool pending = false;
};

struct Cell708 {
  uint32_t value = 0;
  CaptionPenStyle style;
};

struct Window {
  bool defined = false;
  bool visible = false;
  uint8_t row = 0;
  uint8_t column = 0;
  bool relative_positioning = false;
  uint8_t anchor_point = 0;
  uint8_t rows = 1;
  uint8_t columns = 32;
  CaptionPenStyle pen;
  std::vector<Cell708> cells;
};

struct ServiceState {
  std::array<Window, kWindows> windows;
  uint8_t active_window = 0;
};

}

class CeaDecoder::Impl {
 public:
  Impl() { Reset(); }

  void Reset() {
    channels_.assign(4, Channel{});
    for (Channel& channel : channels_) {
      Clear(channel.displayed);
      Clear(channel.non_displayed);
    }
    selected_channels_ = {0, 2};
    last_controls_ = {};
    services_ = {};
    packet_.clear();
    packet_size_ = 0;
  }

  std::vector<CaptionSnapshot> Push(std::span<const uint8_t> data,
                                    double time) {
    std::vector<CaptionSnapshot> output;
    if (data.size() % 3 != 0) {
      return output;
    }
    for (size_t offset = 0; offset < data.size(); offset += 3) {
      const uint8_t flags = data[offset];
      if ((flags & 0x04) == 0) {
        continue;
      }
      const uint8_t type = flags & 0x03;
      if (type < 2) {
        Decode608(type, data[offset + 1] & 0x7F, data[offset + 2] & 0x7F, time,
                  output);
      } else {
        Decode708(type, data[offset + 1], data[offset + 2], time, output);
      }
    }
    return output;
  }

 private:
  void Emit608(size_t index, double time,
               std::vector<CaptionSnapshot>& output) {
    CaptionSnapshot cue;
    cue.service = static_cast<uint8_t>(index + 1);
    cue.time = time;
    ScreenContent content = ScreenOf(channels_[index].displayed);
    cue.text = std::move(content.text);
    cue.row = content.row;
    cue.column = content.column;
    output.push_back(std::move(cue));
  }

  static Screen& Active608Screen(Channel& channel) {
    return channel.paint_on || channel.roll_up ? channel.displayed
                                               : channel.non_displayed;
  }

  static void Add608Character(Channel& channel, uint32_t character) {
    Screen& screen = Active608Screen(channel);
    if (channel.column < kColumns) {
      screen[channel.row][channel.column++] = character;
    }
  }

  void Process608ControlCode(size_t index, Channel& channel, uint8_t second,
                             double time,
                             std::vector<CaptionSnapshot>& output) {
    switch (second) {
      case 0x20:
        channel.roll_up = false;
        channel.paint_on = false;
        break;
      case 0x21:
        if (channel.column > 0) {
          --channel.column;
          uint32_t& cell =
              Active608Screen(channel)[channel.row][channel.column];
          const bool changed = cell != ' ';
          cell = ' ';
          if (changed && (channel.paint_on || channel.roll_up)) {
            Emit608(index, time, output);
          }
        }
        break;
      case 0x24: {
        auto cells = Active608Screen(channel)[channel.row] |
                     std::views::drop(channel.column);
        const bool changed = std::ranges::any_of(
            cells, [](uint32_t character) { return character != ' '; });
        std::ranges::fill(cells, ' ');
        if (changed && (channel.paint_on || channel.roll_up)) {
          Emit608(index, time, output);
        }
        break;
      }
      case 0x25:
      case 0x26:
      case 0x27:
        channel.roll_up = true;
        channel.paint_on = false;
        channel.roll_rows = static_cast<uint8_t>(second - 0x23);
        break;
      case 0x29:
        channel.paint_on = true;
        channel.roll_up = false;
        break;
      case 0x2C:
        Clear(channel.displayed);
        Emit608(index, time, output);
        break;
      case 0x2D:
        RollUp608(index, channel, time, output);
        break;
      case 0x2E:
        Clear(channel.non_displayed);
        break;
      case 0x2F:
        std::swap(channel.displayed, channel.non_displayed);
        Emit608(index, time, output);
        break;
      default:
        break;
    }
  }

  void RollUp608(size_t index, Channel& channel, double time,
                 std::vector<CaptionSnapshot>& output) {
    if (!channel.roll_up) {
      return;
    }
    const size_t start = channel.row + 1 >= channel.roll_rows
                             ? channel.row + 1 - channel.roll_rows
                             : 0;
    for (size_t row = start; row < channel.row; ++row) {
      channel.displayed[row] = channel.displayed[row + 1];
    }
    std::ranges::fill(channel.displayed[channel.row], ' ');
    channel.column = 0;
    Emit608(index, time, output);
  }

  static void Handle608MiscControl(Channel& channel, uint8_t first,
                                   uint8_t second) {
    if (first >= 0x10 && first <= 0x17 && (second & 0x40) != 0) {
      constexpr std::array<uint8_t, 16> kPacRows = {10, 10, 0, 1, 2, 3, 11, 12,
                                                    13, 14, 4, 5, 6, 7, 8,  9};
      const size_t index = ((first & 0x07) << 1) | ((second >> 5) & 0x01);
      channel.row = kPacRows.at(index);
      channel.column = (second & 0x10) != 0
                           ? static_cast<uint8_t>(((second >> 1) & 7) * 4)
                           : 0;
      return;
    }
    if (first == 0x11 && second >= 0x20 && second <= 0x2F) {
      Add608Character(channel, ' ');
    } else if (first == 0x17 && second >= 0x21 && second <= 0x23) {
      channel.column = static_cast<uint8_t>(
          std::min<size_t>(31, channel.column + second - 0x20));
    }
  }

  void Process608Control(size_t index, Channel& channel, uint8_t first,
                         uint8_t second, double time,
                         std::vector<CaptionSnapshot>& output) {
    const bool misc_control =
        first >= 0x10 && first <= 0x17 &&
        ((second & 0x40) != 0 ||
         (first == 0x11 && second >= 0x20 && second <= 0x2F) ||
         (first == 0x17 && second >= 0x21 && second <= 0x23));
    if (misc_control || first < 0x14) {
      Handle608MiscControl(channel, first, second);
    } else if (first == 0x14 || first == 0x15) {
      Process608ControlCode(index, channel, second, time, output);
    }
  }

  static void Decode608Character(Channel& channel, uint8_t first,
                                 uint8_t second) {
    for (const uint8_t value : {first, second}) {
      if (value >= 0x20 && value <= 0x7F) {
        Add608Character(channel, Map608(value));
      }
    }
  }

  static bool IsValid608ControlPair(uint8_t first, uint8_t second) {
    return (first >= 0x10 && first <= 0x15 && second >= 0x20 &&
            second <= 0x2F) ||
           (first == 0x17 && second >= 0x21 && second <= 0x23) ||
           (first >= 0x11 && first <= 0x13 && second >= 0x30 &&
            second <= 0x3F) ||
           (first >= 0x11 && first <= 0x17 && second >= 0x40 &&
            second <= 0x7F) ||
           (first == 0x10 && second >= 0x40 && second <= 0x5F);
  }

  void Decode608(uint8_t field, uint8_t first, uint8_t second, double time,
                 std::vector<CaptionSnapshot>& output) {
    size_t index = selected_channels_.at(field);
    const bool control = first >= 0x10 && first <= 0x1F;
    const uint8_t original_first = first;
    Last608Control& last = last_controls_.at(field);
    if (control) {
      index = static_cast<size_t>(field) * 2;
      if (first >= 0x18) {
        ++index;
        first -= 8;
      }
      if (!IsValid608ControlPair(first, second)) {
        last.pending = false;
        return;
      }
      selected_channels_.at(field) = index;
      const bool repeated =
          last.pending && last.first == original_first && last.second == second;
      last = {.first = original_first, .second = second, .pending = !repeated};
      if (repeated) {
        return;
      }
    } else {
      last.pending = false;
    }
    Channel& channel = channels_[index];
    if (first == 0x11 && second >= 0x30 && second <= 0x3F) {
      Add608Character(channel, MapSpecial608(second));
      if (channel.paint_on || channel.roll_up) {
        Emit608(index, time, output);
      }
      return;
    }
    if ((first == 0x12 || first == 0x13) && second >= 0x20 && second <= 0x3F) {
      Decode608Extended(index, channel, first, second, time, output);
      return;
    }
    if (control) {
      Process608Control(index, channel, first, second, time, output);
      return;
    }
    Decode608Character(channel, first, second);
    if (channel.paint_on || channel.roll_up) {
      Emit608(index, time, output);
    }
  }

  void Decode608Extended(size_t index, Channel& channel, uint8_t first,
                         uint8_t second, double time,
                         std::vector<CaptionSnapshot>& output) {
    if (second < 0x20 || second > 0x3F) {
      return;
    }
    Screen& screen = channel.paint_on || channel.roll_up
                         ? channel.displayed
                         : channel.non_displayed;
    if (channel.column > 0) {
      screen[channel.row][channel.column - 1] = MapExtended608(first, second);
    }
    if (channel.paint_on || channel.roll_up) {
      Emit608(index, time, output);
    }
  }

  void Decode708(uint8_t type, uint8_t first, uint8_t second, double time,
                 std::vector<CaptionSnapshot>& output) {
    if (type == 3) {
      packet_.clear();
      packet_size_ = static_cast<size_t>(first & 0x3F);
      if (packet_size_ == 0) {
        packet_size_ = 64;
      }
      packet_size_ = std::min((packet_size_ * 2) - 1, kMaxPacketBytes);
      packet_.push_back(second);
      return;
    }
    if (type != 2 || packet_size_ == 0 || packet_.size() + 2 > packet_size_) {
      return;
    }
    packet_.push_back(first);
    packet_.push_back(second);
    if (packet_.size() == packet_size_) {
      DecodePacket(time, output);
      packet_.clear();
      packet_size_ = 0;
    }
  }

  void DecodePacket(double time, std::vector<CaptionSnapshot>& output) {
    size_t offset = 0;
    while (offset < packet_.size()) {
      const uint8_t header = packet_[offset++];
      uint8_t service = header >> 5;
      const size_t size = header & 0x1F;
      if (service == 7) {
        if (offset >= packet_.size()) {
          return;
        }
        service = packet_[offset++] & 0x3F;
      }
      if (service == 0 || size > packet_.size() - offset) {
        return;
      }
      DecodeService(service,
                    std::span<const uint8_t>(packet_).subspan(offset, size),
                    time, output);
      offset += size;
    }
  }

  bool Process708Command(uint8_t service, uint8_t code,
                         std::span<const uint8_t> data, size_t& offset,
                         double time, std::vector<CaptionSnapshot>& output) {
    if (code >= 0xA0) {
      Append708(service, code, time, output);
      return true;
    }
    if (code >= 0x20 && code <= 0x7F) {
      Append708(service, code, time, output);
      return true;
    }
    if (code >= 0x80 && code <= 0x87) {
      services_.at(service).active_window = code & 7;
      return true;
    }
    if (code >= 0x88 && code <= 0x8C) {
      return Process708WindowMask(service, code, data, offset, time, output);
    }
    if (code >= 0x98 && code <= 0x9F) {
      return Define708Window(service, code, data, offset, time, output);
    }
    switch (code) {
      case 0x03:
        Emit708(service, time, output);
        return true;
      case 0x08:
        Append708(service, code, time, output);
        return true;
      case 0x0C:
        Clear708Snapshots(service, time, output);
        services_.at(service).windows.fill(Window{});
        return true;
      case 0x0D:
        Append708(service, code, time, output);
        return true;
      case 0x10:
        return Process708Extension(service, data, offset, time, output);
      case 0x18:
        if (!Skip708Bytes(data, offset, 2)) {
          return false;
        }
        Append708(
            service,
            (static_cast<uint32_t>(data[offset - 2]) << 8) | data[offset - 1],
            time, output);
        return true;
      case 0x8F:
        Clear708Snapshots(service, time, output);
        services_.at(service).windows.fill(Window{});
        services_.at(service).active_window = 0;
        return true;
      case 0x90:
      case 0x91:
        return Set708Pen(service, code, data, offset);
      default:
        return Process708ExtendedCommand(code, data, offset);
    }
  }

  bool Process708WindowMask(uint8_t service, uint8_t code,
                            std::span<const uint8_t> data, size_t& offset,
                            double time, std::vector<CaptionSnapshot>& output) {
    if (!Skip708Bytes(data, offset, 1)) {
      return false;
    }
    const uint8_t mask = data[offset - 1];
    for (size_t window = 0; window < kWindows; ++window) {
      if ((mask & (1U << window)) != 0) {
        Window& target = services_.at(service).windows.at(window);
        const bool was_visible = target.defined && target.visible;
        Apply708WindowCommand(target, code);
        if (was_visible && (!target.defined || !target.visible)) {
          Emit708Clear(service, window, time, output);
        }
      }
    }
    Emit708(service, time, output);
    return true;
  }

  static void Apply708WindowCommand(Window& window, uint8_t code) {
    if (code == 0x88) {
      window.cells.clear();
    } else if (code == 0x89) {
      window.visible = true;
    } else if (code == 0x8A) {
      window.visible = false;
    } else if (code == 0x8B) {
      window.visible = !window.visible;
    } else if (code == 0x8C) {
      window = Window{};
    }
  }

  bool Define708Window(uint8_t service, uint8_t code,
                       std::span<const uint8_t> data, size_t& offset,
                       double time, std::vector<CaptionSnapshot>& output) {
    if (data.size() - offset < 6) {
      return false;
    }
    ServiceState& state = services_.at(service);
    state.active_window = code & 7;
    Window& window = state.windows.at(state.active_window);
    if (window.defined && window.visible && (data[offset] & 0x20) == 0) {
      Emit708Clear(service, code & 7, time, output);
    }
    window.defined = true;
    window.visible = (data[offset] & 0x20) != 0;
    window.relative_positioning = (data[offset + 1] & 0x80) != 0;
    window.row = data[offset + 1] & 0x7F;
    window.column = data[offset + 2];
    window.anchor_point = data[offset + 3] >> 4;
    window.rows = static_cast<uint8_t>((data[offset + 3] & 0x0F) + 1);
    window.columns = static_cast<uint8_t>((data[offset + 4] & 0x3F) + 1);
    window.cells.clear();
    offset += 6;
    Emit708(service, time, output);
    return true;
  }

  static bool Skip708Bytes(std::span<const uint8_t> data, size_t& offset,
                           size_t count) {
    if (count > data.size() - offset) {
      return false;
    }
    offset += count;
    return true;
  }

  bool Set708Pen(uint8_t service, uint8_t code, std::span<const uint8_t> data,
                 size_t& offset) {
    const size_t count = code == 0x90 ? 2 : 3;
    if (count > data.size() - offset) {
      return false;
    }
    ServiceState& state = services_.at(service);
    CaptionPenStyle& pen = state.windows.at(state.active_window).pen;
    if (code == 0x90) {
      pen.has_attributes = true;
      std::ranges::copy(data.subspan(offset, count), pen.attributes.begin());
    } else {
      pen.has_colors = true;
      std::ranges::copy(data.subspan(offset, count), pen.colors.begin());
    }
    offset += count;
    return true;
  }

  bool Process708Extension(uint8_t service, std::span<const uint8_t> data,
                           size_t& offset, double time,
                           std::vector<CaptionSnapshot>& output) {
    if (!Skip708Bytes(data, offset, 1)) {
      return false;
    }
    const uint8_t extended = data[offset - 1];
    if (extended <= 0x1F) {
      return Skip708Bytes(data, offset, extended / 8);
    }
    if (extended >= 0x20 && extended <= 0x7F) {
      const uint32_t character = Map708G2(extended);
      if (character != 0) {
        Append708(service, character, time, output);
      }
      return true;
    }
    if (extended >= 0x80 && extended <= 0x8F) {
      return Skip708Bytes(data, offset, extended < 0x88 ? 4 : 5);
    }
    if (extended >= 0x90 && extended <= 0x9F) {
      if (!Skip708Bytes(data, offset, 1)) {
        return false;
      }
      return Skip708Bytes(data, offset, data[offset - 1] & 0x1F);
    }
    return true;
  }

  static bool Process708ExtendedCommand(uint8_t code,
                                        std::span<const uint8_t> data,
                                        size_t& offset) {
    size_t skip = 0;
    if (code == 0x97) {
      skip = 4;
    } else if (code == 0x92 || (code >= 0x19 && code <= 0x1F)) {
      skip = 2;
    } else if (code == 0x8D || (code >= 0x11 && code <= 0x17)) {
      skip = 1;
    }
    return Skip708Bytes(data, offset, skip);
  }

  void DecodeService(uint8_t service, std::span<const uint8_t> data,
                     double time, std::vector<CaptionSnapshot>& output) {
    size_t offset = 0;
    while (offset < data.size()) {
      const uint8_t code = data[offset++];
      if (!Process708Command(service, code, data, offset, time, output)) {
        return;
      }
    }
  }

  void Append708(uint8_t service, uint32_t value, double time,
                 std::vector<CaptionSnapshot>& output) {
    ServiceState& state = services_.at(service);
    Window& window = state.windows.at(state.active_window);
    if (!window.defined) {
      window.defined = true;
      window.visible = true;
    }
    if (value == 0x08) {
      if (!window.cells.empty()) {
        window.cells.pop_back();
      }
    } else if ((value == 0x0D || value >= 0x20) && window.cells.size() < 1024) {
      window.cells.push_back({value == 0x0D ? '\n' : value, window.pen});
    }
    Emit708(service, time, output);
  }

  void Emit708(uint8_t service, double time,
               std::vector<CaptionSnapshot>& output) {
    const auto& windows = services_.at(service).windows;
    for (size_t index = 0; index < windows.size(); ++index) {
      const Window& window = windows.at(index);
      if (!window.defined || !window.visible) {
        continue;
      }
      CaptionSnapshot cue;
      cue.service = service;
      cue.digital = true;
      cue.window = static_cast<uint8_t>(index);
      cue.row = window.row;
      cue.column = window.column;
      cue.relative_positioning = window.relative_positioning;
      cue.anchor_point = window.anchor_point;
      cue.rows = window.rows;
      cue.columns = window.columns;
      cue.time = time;
      for (const Cell708& cell : window.cells) {
        const std::string character = Utf8(cell.value);
        cue.text += character;
        if (cue.runs.empty() || !(cue.runs.back().style == cell.style)) {
          cue.runs.push_back({{}, cell.style});
        }
        cue.runs.back().text += character;
      }
      output.push_back(std::move(cue));
    }
  }

  static void Emit708Clear(uint8_t service, size_t index, double time,
                           std::vector<CaptionSnapshot>& output) {
    CaptionSnapshot cue;
    cue.digital = true;
    cue.service = service;
    cue.window = static_cast<uint8_t>(index);
    cue.time = time;
    output.push_back(std::move(cue));
  }

  void Clear708Snapshots(uint8_t service, double time,
                         std::vector<CaptionSnapshot>& output) {
    const auto& windows = services_.at(service).windows;
    for (size_t index = 0; index < windows.size(); ++index) {
      if (windows.at(index).defined && windows.at(index).visible) {
        Emit708Clear(service, index, time, output);
      }
    }
  }

  std::vector<Channel> channels_;
  std::array<size_t, 2> selected_channels_ = {0, 2};
  std::array<Last608Control, 2> last_controls_ = {};
  std::array<ServiceState, 64> services_;
  std::vector<uint8_t> packet_;
  size_t packet_size_ = 0;
};

CeaDecoder::CeaDecoder() : impl_(std::make_unique<Impl>()) {}
CeaDecoder::~CeaDecoder() = default;
std::vector<CaptionSnapshot> CeaDecoder::Push(std::span<const uint8_t> cc_data,
                                              double presentation_time) {
  return impl_->Push(cc_data, presentation_time);
}
void CeaDecoder::Reset() { impl_->Reset(); }

}
