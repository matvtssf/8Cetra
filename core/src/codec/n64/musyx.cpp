// Akao Sequencer — Factor 5 MusyX reader for Rogue Squadron (N64).
//
// The container/asset walk, ADPCM decoder, SoundMacro/ADSR/keymap/layer reader and _SNG reader are a
// clean-room C++ implementation of the format measurements published by
// MikeSemicolonD/RogueSquadron64Recomp (GPL-3.0), used with credit. The executable carries no game
// data and no reference code: it reads the user's own cartridge image.

#include "akseq/codec/n64/musyx.h"

#include "akseq/driver/driver.h"
#include "akseq/play/akao_bank.h"
#include "akseq/play/loop_alignment.h"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace akseq::codec::n64 {
namespace {

using base::Code;
using Bytes = std::span<const std::uint8_t>;

template <class T>
base::Result<T> fail(Code code, std::string detail) {
  base::Result<T> result;
  result.error.code = code;
  result.error.detail = std::move(detail);
  return result;
}

bool inRange(std::size_t size, std::size_t off, std::size_t len) noexcept {
  return off <= size && len <= size - off;
}

std::uint16_t be16(Bytes b, std::size_t o) noexcept {
  return inRange(b.size(), o, 2)
             ? static_cast<std::uint16_t>((std::uint32_t(b[o]) << 8) | b[o + 1])
             : 0;
}

std::uint32_t be32(Bytes b, std::size_t o) noexcept {
  return inRange(b.size(), o, 4)
             ? (std::uint32_t(b[o]) << 24) | (std::uint32_t(b[o + 1]) << 16) |
                   (std::uint32_t(b[o + 2]) << 8) | b[o + 3]
             : 0;
}

int s8(std::uint8_t v) noexcept { return static_cast<int>(static_cast<std::int8_t>(v)); }

std::string name16(Bytes b, std::size_t o) {
  std::string s;
  for (std::size_t i = 0; i < 16 && o + i < b.size(); ++i) {
    const std::uint8_t c = b[o + i];
    if (c == 0) break;
    s.push_back(static_cast<char>(c));
  }
  return s;
}

bool printableName(const std::string& s) {
  if (s.empty() || s.size() > 80) return false;
  for (const char c : s) {
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
          c == '_')) {
      return false;
    }
  }
  return true;
}

struct Asset {
  std::string path;
  std::uint32_t offset = 0;
  std::uint32_t size = 0;
  std::uint32_t compressedSize = 0;
};

struct RomLayout {
  std::uint32_t base = 0;
  std::uint32_t manifest = 0;
  std::uint32_t count = 0;
  std::string segmentPrefix;
};

bool locateRomLayout(Bytes rom, RomLayout* out) noexcept {
  if (rom.size() < 0x1000 || be32(rom, 0) != 0x80371240u) return false;
  const std::size_t limit = std::min<std::size_t>(rom.size() - 0x20, 4u * 1024u * 1024u);
  for (std::size_t o = 0; o + 0x40 <= limit; o += 4) {
    if (rom[o] != 'd' || rom[o + 1] != 'a' || rom[o + 2] != 't' || rom[o + 3] != 'a') continue;
    bool zeros = true;
    for (std::size_t i = 4; i < 16; ++i) {
      if (rom[o + i] != 0) {
        zeros = false;
        break;
      }
    }
    if (!zeros) continue;
    const std::array<std::uint64_t, 2> candidates{
        static_cast<std::uint64_t>(o) + 0x1C,
        static_cast<std::uint64_t>(o) + 0x40 + be32(rom, o + 0x1C),
    };
    for (const std::uint64_t candidate : candidates) {
      if (candidate + 0x20 > rom.size()) continue;
      const std::size_t base = static_cast<std::size_t>(candidate);
      const std::uint32_t manifest = be32(rom, base);
      const std::uint32_t count = be16(rom, base + 6) / 0x20u;
      if (manifest == 0 || count == 0 || count > 8192) continue;
      const std::size_t m = base + static_cast<std::size_t>(manifest);
      if (!inRange(rom.size(), m, 32) || !printableName(name16(rom, m + 16))) continue;
      out->base = static_cast<std::uint32_t>(base);
      out->manifest = static_cast<std::uint32_t>(m);
      out->count = count;
      out->segmentPrefix = name16(rom, o) + "/";
      return true;
    }
  }
  return false;
}

void walkManifest(Bytes rom, const RomLayout& layout, const std::string& prefix,
                  std::int32_t index, std::int32_t count, std::vector<Asset>* assets,
                  int depth = 0) {
  if (depth > 24) return;
  while (count > 0) {
    const std::size_t e = static_cast<std::size_t>(layout.manifest) +
                          static_cast<std::size_t>(index) * 32u;
    if (!inRange(rom.size(), e, 32)) return;
    const std::uint8_t flags = rom[e + 0x0C];
    const std::string nm = name16(rom, e + 0x10);
    if (flags & 0x80u) {
      const std::int32_t sub = static_cast<std::int32_t>(be16(rom, e + 0x0E) / 0x20u);
      if (sub <= 0) return;
      walkManifest(rom, layout, prefix + nm + "/", index + 1, sub - 1, assets, depth + 1);
      index += sub;
      count -= sub;
    } else {
      Asset a;
      a.path = prefix + nm;
      a.offset = be32(rom, e);
      a.size = be32(rom, e + 4);
      a.compressedSize = be32(rom, e + 8);
      assets->push_back(std::move(a));
      ++index;
      --count;
    }
  }
}

struct RomAssets {
  std::uint32_t base = 0;
  std::vector<Asset> assets;
  std::unordered_map<std::string, std::size_t> byPath;
};

base::Result<RomAssets> parseRomAssets(Bytes rom) {
  RomLayout layout;
  if (!locateRomLayout(rom, &layout)) {
    return fail<RomAssets>(Code::UnsupportedValue,
                           "MusyX: the ROM has no recognizable Rogue Squadron asset manifest");
  }
  RomAssets out;
  out.base = layout.base;
  walkManifest(rom, layout, layout.segmentPrefix, 0, static_cast<std::int32_t>(layout.count), &out.assets);
  for (std::size_t i = 0; i < out.assets.size(); ++i) out.byPath.emplace(out.assets[i].path, i);
  if (!out.byPath.count("data/sound/pool_SND") || !out.byPath.count("data/sound/proj_SND") ||
      !out.byPath.count("data/sound/sdir_SND") || !out.byPath.count("data/sound/samp_SND")) {
    return fail<RomAssets>(Code::UnsupportedValue,
                           "MusyX: the ROM manifest has no pool/proj/sdir/samp sound assets");
  }
  return {.value = std::move(out), .error = {}};
}

base::Result<std::vector<std::uint8_t>> readAsset(Bytes rom, const RomAssets& ra, const Asset& a) {
  const std::size_t off = static_cast<std::size_t>(ra.base) + a.offset;
  if (a.size > 64u * 1024u * 1024u || !inRange(rom.size(), off, a.size)) {
    return fail<std::vector<std::uint8_t>>(Code::CorruptHeader,
                                           "MusyX: asset '" + a.path + "' is outside the ROM image");
  }
  if (a.compressedSize == 0xFFFFFFFFu) {
    return {.value = std::vector<std::uint8_t>(rom.begin() + off, rom.begin() + off + a.size),
            .error = {}};
  }
  if (a.compressedSize < 2 || !inRange(rom.size(), off, a.compressedSize)) {
    return fail<std::vector<std::uint8_t>>(Code::CorruptHeader,
                                           "MusyX: compressed asset '" + a.path + "' is truncated");
  }
  std::vector<std::uint8_t> out(a.size);
  uLongf destLen = static_cast<uLongf>(a.size);
  uLong srcLen = static_cast<uLong>(a.compressedSize);
  const int rc = uncompress2(out.data(), &destLen, rom.data() + off, &srcLen);
  if (rc != Z_OK || destLen != static_cast<uLongf>(a.size)) {
    return fail<std::vector<std::uint8_t>>(
        Code::CorruptHeader, "MusyX: asset '" + a.path + "' did not inflate to its declared size");
  }
  return {.value = std::move(out), .error = {}};
}

struct SdirEntry {
  std::uint16_t id = 0;
  std::uint32_t offset = 0;
  std::uint8_t root = 60;
  std::uint16_t rate = 22050;
  std::uint32_t frames = 0;
  std::uint32_t loopStart = 0;
  std::uint32_t loopLength = 0;
};

std::vector<SdirEntry> parseSdir(Bytes sdir) {
  std::vector<SdirEntry> out;
  for (std::size_t o = 0; o + 0x18 <= sdir.size() && be16(sdir, o) != 0xFFFF; o += 0x18) {
    SdirEntry e;
    e.id = be16(sdir, o);
    e.offset = be32(sdir, o + 4);
    e.root = sdir[o + 8];
    e.rate = be16(sdir, o + 10);
    e.frames = be32(sdir, o + 12) & 0xFFFFFFu;
    e.loopStart = be32(sdir, o + 16);
    e.loopLength = be32(sdir, o + 20);
    if (e.rate == 0) e.rate = 22050;
    out.push_back(e);
  }
  return out;
}

struct AdsrEntry {
  std::uint16_t attack = 0;
  std::uint16_t decay = 0;
  std::uint16_t sustain = 4096;
  std::uint16_t release = 20;
};

struct Pool {
  std::unordered_map<std::uint16_t, std::vector<std::uint8_t>> macros;
  std::unordered_map<std::uint16_t, AdsrEntry> adsrs;
  std::unordered_map<std::uint16_t, std::vector<std::uint8_t>> keymaps;
  std::unordered_map<std::uint16_t, std::vector<std::uint8_t>> layers;
};

void parsePoolSection(Bytes pool, std::size_t sectionOffset,
                      std::unordered_map<std::uint16_t, std::vector<std::uint8_t>>* out) {
  if (sectionOffset >= pool.size()) return;
  for (std::size_t o = sectionOffset; o + 8 <= pool.size();) {
    const std::uint32_t size = be32(pool, o);
    if (size == 0 || size == 0xFFFFFFFFu) break;
    if (size < 8 || !inRange(pool.size(), o, size)) break;
    const std::uint16_t id = be16(pool, o + 4);
    std::vector<std::uint8_t> data(pool.begin() + static_cast<std::ptrdiff_t>(o + 8),
                                   pool.begin() + static_cast<std::ptrdiff_t>(o + size));
    if (!out->count(id)) out->emplace(id, std::move(data));
    o += size;
  }
}

Pool parsePool(Bytes pool) {
  Pool out;
  parsePoolSection(pool, be32(pool, 0), &out.macros);
  std::unordered_map<std::uint16_t, std::vector<std::uint8_t>> adsrRaw;
  parsePoolSection(pool, be32(pool, 4), &adsrRaw);
  for (const auto& [id, data] : adsrRaw) {
    if (data.size() < 8) continue;
    AdsrEntry e;
    e.attack = static_cast<std::uint16_t>(data[0] | (data[1] << 8));
    e.decay = static_cast<std::uint16_t>(data[2] | (data[3] << 8));
    e.sustain = static_cast<std::uint16_t>(data[4] | (data[5] << 8));
    e.release = static_cast<std::uint16_t>(data[6] | (data[7] << 8));
    out.adsrs.emplace(id, e);
  }
  parsePoolSection(pool, be32(pool, 8), &out.keymaps);
  parsePoolSection(pool, be32(pool, 12), &out.layers);
  return out;
}

struct Target {
  std::uint16_t target = 0xFFFF;
  int prio = 0;
  int x3 = 0;
  int defaultChannel = 0;
};

struct Setup {
  std::uint8_t program = 0;
  std::uint8_t volume = 127;
  std::uint8_t pan = 64;
  std::uint8_t reverb = 0;
  std::uint8_t chorus = 0;
};

struct Group {
  std::unordered_map<int, Target> programs;
  std::unordered_map<int, Target> drums;
  std::array<Setup, 16> setup{};
};

struct SfxEntry {
  std::uint16_t id = 0;
  std::uint16_t macro = 0;
  std::uint8_t velocity = 127;
  std::uint8_t pan = 64;
  std::uint8_t key = 60;
};

void parseProgramTable(Bytes proj, std::size_t p, std::unordered_map<int, Target>* out) {
  for (int guard = 0; guard < 512 && inRange(proj.size(), p, 8); ++guard, p += 8) {
    if (proj[p + 5] == 0xFF) break;
    Target t;
    t.target = be16(proj, p);
    t.prio = proj[p + 2];
    t.x3 = proj[p + 3];
    t.defaultChannel = proj[p + 4];
    out->emplace(proj[p + 5], t);
  }
}

struct Project {
  std::unordered_map<std::uint16_t, Group> groups;  // by song id
  std::vector<SfxEntry> sfx;
};

Project parseProject(Bytes proj) {
  Project out;
  for (std::size_t off = 0; off + 8 <= proj.size();) {
    const std::uint32_t size = be32(proj, off);
    if (size == 0 || size == 0xFFFFFFFFu) break;
    if (size < 8 || !inRange(proj.size(), off, size)) break;
    const std::uint16_t type = be16(proj, off + 6);
    if (type == 1) {
      const std::size_t p = off + 8 + be32(proj, off + 8 + 20);
      if (inRange(proj.size(), p, 4)) {
        const int n = be16(proj, p);
        for (int i = 0; i < n && inRange(proj.size(), p + 4 + static_cast<std::size_t>(i) * 12, 12);
             ++i) {
          const std::size_t e = p + 4 + static_cast<std::size_t>(i) * 12;
          SfxEntry s;
          s.id = be16(proj, e);
          s.macro = be16(proj, e + 2);
          s.velocity = proj[e + 6];
          s.pan = proj[e + 7];
          s.key = proj[e + 8];
          out.sfx.push_back(s);
        }
      }
    } else if (type == 0) {
      Group group;
      parseProgramTable(proj, off + 8 + be32(proj, off + 0x1C), &group.programs);
      parseProgramTable(proj, off + 8 + be32(proj, off + 0x20), &group.drums);
      const std::size_t p = off + 8 + be32(proj, off + 0x24);
      for (int guard = 0; guard < 512 && inRange(proj.size(), p + static_cast<std::size_t>(guard) * 0x84,
                                                  0x84);
           ++guard) {
        const std::size_t r =
            p + static_cast<std::size_t>(guard) * 0x84;
        const std::uint16_t songId = be16(proj, r);
        if (songId == 0xFFFF) break;
        Group forSong = group;
        for (int c = 0; c < 16; ++c) {
          const std::size_t e = r + 4 + static_cast<std::size_t>(c) * 8;
          Setup& s = forSong.setup[static_cast<std::size_t>(c)];
          s.program = proj[e];
          s.volume = proj[e + 1];
          s.pan = proj[e + 2];
          s.reverb = proj[e + 3];
          s.chorus = proj[e + 4];
        }
        out.groups.emplace(songId, std::move(forSong));
      }
    }
    off += size;
  }
  return out;
}

struct LanePoint {
  std::uint32_t dt = 0;
  int dv = 0;
};

std::vector<LanePoint> parseLane(Bytes song, std::size_t o) {
  std::vector<LanePoint> out;
  if (o == 0) return out;
  for (int guard = 0; guard < 200000 && o + 2 <= song.size(); ++guard) {
    const std::uint8_t b0 = song[o];
    if (b0 == 0x80 && song[o + 1] == 0) break;
    std::uint32_t dt = b0 & 0x80u
                           ? ((static_cast<std::uint32_t>(b0 & 0x7Fu) << 8) | song[o + 1])
                           : b0;
    o += (b0 & 0x80u) ? 2 : 1;
    if (o + 1 > song.size()) break;
    const std::uint8_t v0 = song[o];
    int dv = 0;
    if (v0 & 0x80u) {
      if (o + 2 > song.size()) break;
      const int v = (int(v0 & 0x7F) << 8) | song[o + 1];
      dv = (v << 17) >> 17;
      o += 2;
    } else {
      dv = s8(static_cast<std::uint8_t>(v0 << 1));
      o += 1;
    }
    out.push_back({dt, dv});
  }
  return out;
}

struct Event8 {
  std::uint32_t tick = 0;
  std::uint16_t duration = 0;
  std::uint8_t a = 0;
  std::uint8_t b = 0;
};

struct Region {
  std::vector<Event8> events;
  std::vector<LanePoint> bend;
  std::vector<LanePoint> mod;
};

struct RegionUse {
  std::uint32_t start = 0;
  std::uint8_t program = 0xFF;
  std::uint8_t volume = 0xFF;
  std::uint16_t region = 0xFFFF;
  int transpose = 0;
  int velocityAdd = 0;
  bool loopMarker = false;
  std::uint16_t loopTo = 0;
};

struct Track {
  int index = 0;
  int channel = 0;
  std::vector<RegionUse> regions;
};

struct Song {
  std::uint32_t bpm = 120;
  std::uint32_t loopTick = 0;
  std::vector<std::pair<std::uint32_t, std::uint32_t>> tempos;
  std::vector<Track> tracks;
  std::unordered_map<int, Region> regions;
  bool hasLoopMarker = false;
  std::uint32_t loopEnd = 0;
};

base::Result<Song> parseSong(Bytes song) {
  Song out;
  if (song.size() < 0x20) return fail<Song>(Code::CorruptHeader, "MusyX: the _SNG file is too short");
  const std::size_t trackTbl = be32(song, 0);
  const std::size_t regionTbl = be32(song, 4);
  const std::size_t chanMap = be32(song, 8);
  const std::size_t tempoTbl = be32(song, 12);
  out.bpm = be32(song, 0x10);
  if (out.bpm == 0) out.bpm = 120;
  out.loopTick = be32(song, 0x14);
  if (tempoTbl != 0 && inRange(song.size(), tempoTbl, 8)) {
    for (std::size_t o = tempoTbl; o + 8 <= song.size() && be32(song, o) != 0xFFFFFFFFu; o += 8) {
      out.tempos.emplace_back(be32(song, o), be32(song, o + 4));
    }
  }
  const auto parseRegion = [&](std::uint16_t idx) {
    if (idx == 0xFFFF || out.regions.count(idx)) return;
    Region r;
    if (inRange(song.size(), regionTbl + idx * 4u, 4)) {
      const std::size_t ro = be32(song, regionTbl + idx * 4u);
      if (ro + 0x0C <= song.size()) {
        r.bend = parseLane(song, be32(song, ro + 4));
        r.mod = parseLane(song, be32(song, ro + 8));
        // MEASURED ON RETAIL (not the recomp explorer's fixed 8-byte guess): the event stream at
        // region + 0x0C is variable length. Every event starts with `{u16 deltaTicks, u8 a, u8 b}`;
        // a note (a < 0x80) is followed by `u16 duration`, while program/controller events
        // (a >= 0x80) have no duration field. `a==b==0xFF` terminates. The tick is the CUMULATIVE
        // sum of deltaTicks, region-relative. This is proven by the boundaries and the song tails:
        // logo1 region 0 is four CC events (a=200/203/205/207, b=135) at ticks 1920, 2016, 2112,
        // 2208, while region 2 is a stream of notes at 96-tick deltas with durations `{96,...}`.
        std::uint32_t regionTick = 0;
        for (std::size_t e = ro + 0x0C; e + 4 <= song.size();) {
          Event8 ev;
          const std::uint16_t dt = be16(song, e);
          ev.a = song[e + 2];
          ev.b = song[e + 3];
          e += 4;
          if (ev.a == 0xFF && ev.b == 0xFF) break;
          regionTick += dt;
          if (ev.a < 0x80) {
            if (e + 2 > song.size()) break;
            ev.duration = be16(song, e);
            e += 2;
          }
          ev.tick = regionTick;
          r.events.push_back(ev);
        }
      }
    }
    out.regions.emplace(idx, std::move(r));
  };
  for (int t = 0; t < 64 && inRange(song.size(), trackTbl + static_cast<std::size_t>(t) * 4, 4);
       ++t) {
    const std::size_t to = be32(song, trackTbl + static_cast<std::size_t>(t) * 4);
    if (to == 0) continue;
    Track tr;
    tr.index = t;
    tr.channel = (chanMap != 0 && chanMap + t < song.size()) ? song[chanMap + t] : t;
    for (std::size_t r = to; r + 12 <= song.size(); r += 12) {
      const std::uint16_t idx = be16(song, r + 8);
      if (idx == 0xFFFF) break;
      RegionUse u;
      u.start = be32(song, r);
      if (idx == 0xFFFE) {
        u.loopMarker = true;
        u.loopTo = be16(song, r + 10);
        tr.regions.push_back(u);
        out.hasLoopMarker = true;
        if (out.loopEnd == 0 || u.start < out.loopEnd) out.loopEnd = u.start;
        break;
      }
      u.program = song[r + 4];
      u.volume = song[r + 5];
      u.region = idx;
      u.transpose = s8(song[r + 10]);
      u.velocityAdd = s8(song[r + 11]);
      tr.regions.push_back(u);
      parseRegion(idx);
    }
    out.tracks.push_back(std::move(tr));
  }
  return {.value = std::move(out), .error = {}};
}

struct SongRow {
  std::uint32_t id = 0;
  std::string name;
  std::string assetPath;
};

std::vector<SongRow> songRows(Bytes rom, const RomAssets& ra) {
  std::vector<SongRow> out;
  std::set<std::uint32_t> seenIds;
  std::set<std::string> seenNames;
  const std::size_t limit =
      std::min<std::size_t>(rom.size() - 8, 4u * 1024u * 1024u);
  for (std::size_t o = 0; o + 8 <= limit; o += 4) {
    const std::uint32_t ptr = be32(rom, o);
    const std::uint32_t id = be32(rom, o + 4);
    if (ptr < 0x80000400u || id >= 0x10000u || seenIds.count(id)) continue;
    const std::uint64_t fileOffset =
        static_cast<std::uint64_t>(ptr) - 0x80000400u + 0x1000u;
    if (fileOffset >= rom.size()) continue;
    std::string name;
    for (std::size_t i = 0; i < 80 && fileOffset + i < rom.size(); ++i) {
      const std::uint8_t c = rom[static_cast<std::size_t>(fileOffset + i)];
      if (c == 0) break;
      if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '_')) {
        name.clear();
        break;
      }
      name.push_back(static_cast<char>(c));
    }
    if (name.empty() || name.size() > 79 || seenNames.count(name)) continue;
    const std::string path = "data/sound/" + name + "_SNG";
    if (!ra.byPath.count(path)) continue;
    seenIds.insert(id);
    seenNames.insert(name);
    out.push_back({id, name, path});
  }
  std::sort(out.begin(), out.end(), [](const SongRow& a, const SongRow& b) {
    if (a.id != b.id) return a.id < b.id;
    return a.name < b.name;
  });
  if (out.empty()) {
    // Honest fallback for a revision whose song table moved outside the scan window: the _SNG
    // assets themselves remain the catalogue, ordered by name, with no invented source song id.
    for (const Asset& a : ra.assets) {
      if (a.path.rfind("data/sound/", 0) != 0 || a.path.size() < 4 ||
          a.path.compare(a.path.size() - 4, 4, "_SNG") != 0) {
        continue;
      }
      const std::string base = a.path.substr(11);
      out.push_back({0, base.substr(0, base.size() - 4), a.path});
    }
    std::sort(out.begin(), out.end(),
              [](const SongRow& a, const SongRow& b) { return a.name < b.name; });
  }
  return out;
}

struct MacroOp {
  std::size_t index = 0;
  std::uint8_t b0 = 0, b1 = 0, b2 = 0, op = 0;
  std::uint32_t w1 = 0;
};

std::vector<MacroOp> macroOps(const std::vector<std::uint8_t>& data) {
  std::vector<MacroOp> out;
  for (std::size_t p = 0; p + 8 <= data.size(); p += 8) {
    MacroOp o;
    o.index = p / 8;
    o.b0 = data[p];
    o.b1 = data[p + 1];
    o.b2 = data[p + 2];
    o.op = data[p + 3] & 0x7F;
    o.w1 = be32(data, p + 4);
    out.push_back(o);
  }
  return out;
}

int macroFirstSample(const std::vector<std::uint8_t>& data) {
  for (const MacroOp& o : macroOps(data)) {
    if (o.op == 0x10) return (static_cast<int>(o.b1) << 8) | o.b2;
  }
  return -1;
}

int macroAdsr(const std::vector<std::uint8_t>& data) {
  for (const MacroOp& o : macroOps(data)) {
    if (o.op == 0x0C) return (static_cast<int>(o.b1) << 8) | o.b2;
  }
  return -1;
}

struct MacroVibrato {
  bool present = false;
  double rateHz = 0.0;
  double depthSemitones = 0.0;
};

MacroVibrato macroVibrato(const std::vector<std::uint8_t>& data, double tickRate) {
  MacroVibrato out;
  for (const MacroOp& o : macroOps(data)) {
    if (o.op != 0x1C) continue;
    const std::uint16_t n = static_cast<std::uint16_t>(o.w1 >> 16);
    const bool ms = ((o.w1 >> 8) & 1u) != 0;
    const double periodMs = ms ? static_cast<double>(n)
                               : (tickRate > 0.0 ? static_cast<double>(n) * 1000.0 / tickRate : 0.0);
    if (periodMs > 0.0) out.rateHz = 1000.0 / periodMs;
    // Manual Appendix 1 ($1C VIBRATO Level levelfine ...): the signed level is in semitones
    // (b2), and levelfine is in cents (b1), added to the key-step displacement.
    out.depthSemitones = std::abs(s8(o.b2)) + static_cast<double>(o.b1) / 100.0;
    out.present = true;
    break;
  }
  return out;
}

// How long a macro voice naturally sounds when the sequencer sends key-off early: MusyX keeps
// running the macro's waits/volume ramp until its own `$11` release, `$12` stop, or end, and an
// early key-off only interrupts a wait marked with the key-off flag. `$04/$07` waits carry the
// ms flag in w1 bit 8 and the duration in w1 high u16 (0xFFFF = forever); `$18/$19/$1A` can also
// carry a final wait. A linear walk is enough for the common one-shot macros here; branches and
// key-off traps are named by the import report and fall back to the sequencer's event duration.
std::uint32_t macroNaturalDurationTicks(const std::vector<std::uint8_t>& data, double tickRate) {
  if (tickRate <= 0.0) return 0;
  double ms = 0.0;
  for (const MacroOp& op : macroOps(data)) {
    if (op.op == 0x00 || op.op == 0x11 || op.op == 0x12) break;
    if (op.op == 0x03 || op.op == 0x01) break;  // branch/return: not a straight-line duration
    if (op.op != 0x04 && op.op != 0x07 && op.op != 0x18 && op.op != 0x19 && op.op != 0x1A) {
      continue;
    }
    const std::uint32_t n = (op.w1 >> 16) & 0xFFFFu;
    const bool keyoffWait = (op.op == 0x04 || op.op == 0x07) && (op.b2 & 1u) != 0;
    const bool milliseconds = op.op == 0x07 || ((op.w1 >> 8) & 1u) != 0;
    if (keyoffWait) return 0;  // the event duration ends this wait/trap
    if (op.op == 0x07) {
      if (n == 0xFFFFu) return 0;
      ms += milliseconds ? n : static_cast<double>(n) * 1000.0 / tickRate;
      continue;
    }
    if (n == 0) continue;
    if (n == 0xFFFFu) return 0;
    ms += milliseconds ? n : static_cast<double>(n) * 1000.0 / tickRate;
    if (ms > 30000.0) return 0;
  }
  return static_cast<std::uint32_t>(std::llround(ms * tickRate / 1000.0));
}

struct MacroInitialPitch {
  int semitoneOffset = 0;
  int detuneCents = 0;
};

// The first commands of many MusyX macro voices adjust the key before StartSample: `$18` adds
// b2 relative to the incoming note (or to the current note when b0 is zero), `$19` sets the key
// absolutely, `$1A` adds relative to the incoming note, and b1 is a signed cent detune. This is
// the pitch the sample starts at; ignoring it detunes every note using such a macro (e.g. logo1
// macro 150 starts with `$18 1 0 -19`, a 19-semitone drop).
MacroInitialPitch macroInitialPitch(const std::vector<std::uint8_t>& data, int entryNote) {
  MacroInitialPitch out;
  int current = entryNote;
  for (const MacroOp& op : macroOps(data)) {
    if (op.op == 0x00 || op.op == 0x04 || op.op == 0x07) break;
    if (op.op != 0x18 && op.op != 0x19 && op.op != 0x1A) continue;
    const int base = op.op == 0x19 ? 0 : (op.op == 0x18 && op.b0 == 0 ? current : entryNote);
    current = std::clamp(base + s8(op.b2), 0, 127);
    out.detuneCents = s8(op.b1);
  }
  out.semitoneOffset = current - entryNote;
  return out;
}

bool knownMacroOp(std::uint8_t op) noexcept {
  switch (op) {
    case 0x00: case 0x01: case 0x03: case 0x04: case 0x06: case 0x07: case 0x0C: case 0x0D:
    case 0x0E: case 0x0F: case 0x10: case 0x11: case 0x12: case 0x17: case 0x18: case 0x19:
    case 0x1A: case 0x1B: case 0x1C: case 0x1D: case 0x1E: case 0x1F: case 0x28: case 0x30: case 0x31:
    case 0x33: case 0x36: case 0x37: case 0x38: case 0x40: case 0x41: case 0x42: case 0x43:
    case 0x44: case 0x45: case 0x46: case 0x50:
      return true;
    default:
      return false;
  }
}

void scanMacroEffects(int macroId, const std::vector<std::uint8_t>& data, double bpm,
                      double tickRate, MusyxEffects* fx) {
  if (fx == nullptr) return;
  ++fx->macrosScanned;
  for (const MacroOp& o : macroOps(data)) {
    switch (o.op) {
      case 0x1C: {
        ++fx->vibratoOps;
        MusyxLfoMeasurement m;
        m.kind = MusyxLfoKind::PitchVibratoSine;
        m.macroId = macroId;
        m.opIndex = static_cast<int>(o.index);
        const std::uint16_t n = static_cast<std::uint16_t>(o.w1 >> 16);
        const bool ms = ((o.w1 >> 8) & 1u) != 0;
        m.periodMs = ms ? static_cast<double>(n)
                        : (tickRate > 0.0 ? static_cast<double>(n) * 1000.0 / tickRate : 0.0);
        m.periodTicks = ms ? 0 : n;
        m.rateHz = m.periodMs > 0.0 ? 1000.0 / m.periodMs : 0.0;
        const int depth = s8(o.b2);
        m.depthSemitones = std::abs(depth) + static_cast<double>(o.b1) / 100.0;
        m.depthCentsPp = 2.0 * m.depthSemitones * 100.0;
        m.fineCents = o.b1;
        m.wheelScaled = (o.b0 & 3u) != 0;
        m.startsHalfCycle = depth < 0;
        m.target = "pitch";
        m.shape = "sine (measured recomp table; manual Appendix 1 calls the wave triangular)";
        m.evidence =
            "op 0x1C: sine table ±4096; period from w1 high u16 (ms when w1 bit8, otherwise ticks), "
            "depth |s8(b2)| semitones + b1 cents (manual VIBRATO Level/Levelfine); engine maps rate "
            "through pitch tables A/B";
        fx->lfos.push_back(std::move(m));
        break;
      }
      case 0x1D:
      case 0x1E: {
        ++fx->pitchRampOps;
        MusyxLfoMeasurement m;
        m.kind = o.op == 0x1D ? MusyxLfoKind::PitchRampA : MusyxLfoKind::PitchRampB;
        m.macroId = macroId;
        m.opIndex = static_cast<int>(o.index);
        m.periodTicks = (be16(data, static_cast<std::size_t>(o.index) * 8) >> 8) & 0xFFFF;
        m.stepHz = static_cast<double>((be32(data, static_cast<std::size_t>(o.index) * 8) >> 16) & 0xFFFF);
        m.rateHz = m.periodTicks > 0 ? tickRate / m.periodTicks : 0.0;
        m.target = "playback rate";
        m.shape = "rising sawtooth";
        m.evidence =
            "op 0x1D/0x1E: accumulator adds the step each tick, resets after period ticks; amplitude "
            "is step*period in 16.16 playback-rate units (positive excursion)";
        fx->lfos.push_back(std::move(m));
        break;
      }
      case 0x50: {
        ++fx->controllerSineOps;
        MusyxLfoMeasurement m;
        m.kind = (o.b2 & 1) ? MusyxLfoKind::GeneralSineB : MusyxLfoKind::GeneralSineA;
        m.macroId = macroId;
        m.opIndex = static_cast<int>(o.index);
        const std::uint16_t n = static_cast<std::uint16_t>(be32(data, static_cast<std::size_t>(o.index) * 8) >> 16);
        m.periodMs = static_cast<double>(n);
        m.rateHz = n > 0 ? 1000.0 / n : 0.0;
        m.peakRate = 4096.0;
        m.target = (o.b2 & 1) ? "controller source 0xA1 (record evaluator)" : "controller source 0xA0";
        m.shape = "sine";
        m.evidence =
            "op 0x50: period = operand high u16 × 256 dt units (1 unit = 1/256 ms); ±4096 quarter-wave "
            "sine drives the controller sources as ±0x2000 around centre";
        fx->lfos.push_back(std::move(m));
        break;
      }
      case 0x40: case 0x41: case 0x42: case 0x43: case 0x44: case 0x45: case 0x46: {
        ++fx->controllerPushOps;
        int src = o.b2;
        if (src == 0x81) src = 0x82;
        else if (src == 0x82) src = 0xA0;
        else if (src == 0x83) src = 0xA1;
        else if (src == 0x84) src = 0x83;
        else if (src == 0x85) src = 0x84;
        static constexpr int kRecords[7] = {0, 1, 3, 5, 6, 7, 8};
        const int rec = kRecords[o.op - 0x40];
        std::string route = "record " + std::to_string(rec) + " <- ";
        if (src == 0xA0) route += "LFO A";
        else if (src == 0xA1) route += "LFO B";
        else route += "CC 0x" + std::to_string(src);
        route += (o.w1 >> 24) == 0 ? " set" : ((o.w1 >> 24) == 1 ? " add" : " multiply");
        fx->notes.push_back("macro " + std::to_string(macroId) + ": " + route + " (op 0x" +
                            [&] {
                              char buf[8];
                              std::snprintf(buf, sizeof(buf), "%02X", o.op);
                              return std::string(buf);
                            }() + ")");
        break;
      }
      case 0x0E: ++fx->panSweepOps; break;
      case 0x0F: ++fx->volumeRampOps; break;
      case 0x0C: ++fx->adsrOps; break;
      case 0x1B: ++fx->portamentoOps; break;
      case 0x1F: ++fx->pitchTargetOps; break;
      case 0x17: ++fx->randomNoteOps; break;
      default:
        if (!knownMacroOp(o.op)) ++fx->unresolvedOps;
        break;
    }
  }
  (void)bpm;
}

struct ResolvedVoice {
  int macro = 0;
  int note = 60;
  int velocity = 100;
  int pan = 64;
  int priority = 0;
  // Filled only for a flattened SoundMacro sample segment (set after the VM trace below).
  bool vm = false;
  int vmSample = -1;
  double vmPitch = 60.0;
  int vmVolume = 0;  // 16.16
  bool vmHasAdsr = false;
  AdsrEntry vmAdsr;
  bool vmFirst = true;
  double vmAttack = 0.0, vmDecay = 0.0, vmSustain = 1.0, vmPeak = 1.0;
  double vmRelease = 0.020;
  int vmHoldTicks = -1;
  std::uint32_t vmStartOffset = 0;
};

std::vector<ResolvedVoice> resolveVoice(const Pool& pool, std::uint16_t target, int note,
                                        int velocity, int pan, int priority) {
  std::vector<ResolvedVoice> out;
  const auto clamp127 = [](int v) { return std::max(0, std::min(127, v)); };
  const auto layer = [&](std::uint16_t id, int n, int v, int p, int pr) {
    std::vector<ResolvedVoice> result;
    const auto it = pool.layers.find(id);
    if (it == pool.layers.end() || it->second.size() < 4) return result;
    const auto& L = it->second;
    const std::uint32_t count = be32(L, 0);
    for (std::uint32_t i = 0; i < count && 4 + static_cast<std::size_t>(i) * 12 + 12 <= L.size(); ++i) {
      const std::size_t e = 4 + static_cast<std::size_t>(i) * 12;
      const std::uint16_t macro = be16(L, e);
      if (macro & 0xC000u) continue;
      if (n < L[e + 2] || n > L[e + 3]) continue;
      ResolvedVoice rv;
      rv.macro = macro;
      rv.note = clamp127(n + s8(L[e + 4]));
      rv.velocity = (v * static_cast<int>(L[e + 5])) / 127;
      rv.pan = (L[e + 8] & 0x80u) ? 0x80 : clamp127(p + static_cast<int>(L[e + 8]) - 0x40);
      rv.priority = std::min(255, pr + s8(L[e + 6]));
      result.push_back(rv);
    }
    return result;
  };
  const auto panOf = [&](int p) {
    return (p & 0x80) ? 0x80 : clamp127(pan + p - 0x40);
  };
  const std::uint16_t kind = target & 0xC000u;
  if (kind == 0) {
    out.push_back({target, note, velocity, pan, priority});
    return out;
  }
  if (kind == 0x8000) return layer(target, note, velocity, pan, priority);
  if (kind != 0x4000) return out;
  const auto it = pool.keymaps.find(target);
  if (it == pool.keymaps.end() || it->second.size() < 1024) return out;
  const auto& K = it->second;
  const std::size_t e = static_cast<std::size_t>(note & 0x7F) * 8;
  const std::uint16_t t = be16(K, e);
  if (t == 0xFFFF) return out;
  const int n2 = clamp127(note + s8(K[e + 2]));
  const int p2 = panOf(K[e + 3]);
  const int pr2 = std::min(255, priority + s8(K[e + 4]));
  if ((t & 0xC000u) == 0) {
    out.push_back({t, n2, velocity, p2, pr2});
    return out;
  }
  return (t & 0xC000u) == 0x8000 ? layer(t, n2, velocity, p2, pr2) : out;
}

std::string hex2(unsigned v) {
  char buf[8];
  std::snprintf(buf, sizeof(buf), "%02X", v);
  return std::string(buf);
}

std::string humanSongName(const std::string& n) { return n; }

bool knownReverb(int songId, MusyxReverbState* out) {
  // The menu/attract reverb table measured in RogueSquadron64Recomp's lib/audio.js. The screen
  // callers set these presets; other songs run dry.
  if (songId == 1 || songId == 0x3B) {
    out->present = true;
    out->presetName = "menu A/B";
    out->songId = songId;
    out->lengthMs = 160;
    out->tapCount = 1;
    out->delayMs = 155;
    out->tapGainQ15 = 0x7800;
    out->firGainQ15 = 0x4100;
    out->fir = {0x051E, 0x0F5C, 0x1999, 0x0800};
    out->filterEnabled = true;
    out->path = "aux send -> 192-sample circular delay -> 4-tap FIR -> wet L/R";
    return true;
  }
  if (songId == 0x5E || songId == 2) {
    out->present = true;
    out->presetName = "menu C / model viewer";
    out->songId = songId;
    out->lengthMs = 160;
    out->tapCount = 1;
    out->delayMs = 160;
    out->tapGainQ15 = 0x7800;
    out->firGainQ15 = 0x3200;
    out->fir = {0x051E, 0x0F5C, 0x1999, 0x0800};
    out->filterEnabled = true;
    out->path = "aux send -> 192-sample circular delay -> 4-tap FIR -> wet L/R";
    return true;
  }
  return false;
}

struct NoteBuild {
  std::uint32_t tick = 0;
  std::uint32_t duration = 0;
  int originalKey = 60;
  int velocity = 100;
  int sourceProgram = 0;
  std::vector<ResolvedVoice> voices;
};

struct ControlBuild {
  std::uint32_t tick = 0;
  int kind = 0;  // 0 program, 1 volume, 2 pan, 3 reverb, 4 bend, 5 mod
  int value = 0;
};

struct TrackBuild {
  int index = 0;
  int channel = 0;
  std::vector<NoteBuild> notes;
  std::vector<ControlBuild> controls;
};

struct CachedMusyxRom {
  std::uint64_t size = 0;
  std::uint64_t fingerprint = 0;
  RomAssets ra;
  std::vector<std::uint8_t> poolBytes;
  std::vector<std::uint8_t> projBytes;
  std::vector<std::uint8_t> sdirBytes;
  std::vector<std::uint8_t> sampBytes;
  std::vector<SdirEntry> sdir;
  Pool pool;
  Project project;
  std::vector<SongRow> rows;

  struct EncodedSpu {
    std::vector<std::uint8_t> blocks;
    std::uint32_t loopBlock = 0;
    std::uint32_t storedRateHz = 44100;
    int semitoneShift = 0;
    int centsShift = 0;
  };

  std::mutex mtx;
  std::unordered_map<std::string, std::vector<std::uint8_t>> songAssets;
  std::unordered_map<int, std::vector<std::int16_t>> decodedPcm;
  std::unordered_map<std::uint64_t, EncodedSpu> encodedSpu;
};

std::uint64_t romFingerprint(Bytes rom) noexcept {
  std::uint64_t h = 14695981039346656037ull;
  auto mix = [&](std::uint8_t b) {
    h ^= b;
    h *= 1099511628211ull;
  };
  const std::uint64_t sz = static_cast<std::uint64_t>(rom.size());
  for (int i = 0; i < 8; ++i) mix(static_cast<std::uint8_t>((sz >> (i * 8)) & 0xFFu));
  const std::size_t edge = std::min<std::size_t>(4096, rom.size());
  for (std::size_t i = 0; i < edge; ++i) mix(rom[i]);
  if (rom.size() > edge) {
    const std::size_t step = std::max<std::size_t>(1, rom.size() / 64);
    for (std::size_t p = 0; p < rom.size(); p += step) {
      const std::size_t chunk = std::min<std::size_t>(16, rom.size() - p);
      for (std::size_t i = 0; i < chunk; ++i) mix(rom[p + i]);
    }
    const std::size_t tail = rom.size() - edge;
    for (std::size_t i = 0; i < edge; ++i) mix(rom[tail + i]);
  }
  return h;
}

std::uint64_t sampleSpuKey(int sampleId, std::uint32_t startOffset) noexcept {
  return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(sampleId)) << 32) | startOffset;
}

struct SlicedPcm {
  std::vector<std::int16_t> pcm;
  bool looped = false;
  std::uint32_t loopStart = 0;
  std::uint32_t loopEnd = 0;
};

SlicedPcm sliceSamplePcm(const std::vector<std::int16_t>& pcm, const SdirEntry& sd,
                         std::uint32_t startOffset) {
  SlicedPcm out;
  const bool looped = sd.loopLength > 1 && sd.loopStart < pcm.size() &&
                      sd.loopStart + sd.loopLength <= pcm.size();
  const std::uint32_t loopStart = looped ? sd.loopStart : 0;
  const std::uint32_t loopEnd = looped ? sd.loopStart + sd.loopLength : 0;
  if (startOffset == 0 || pcm.empty()) {
    out.pcm = pcm;
    out.looped = looped;
    out.loopStart = loopStart;
    out.loopEnd = loopEnd;
    return out;
  }
  const std::size_t off = std::min<std::size_t>(startOffset, pcm.size() - 1);
  if (!looped) {
    out.pcm.assign(pcm.begin() + static_cast<std::ptrdiff_t>(off), pcm.end());
    out.looped = false;
    out.loopStart = 0;
    out.loopEnd = 0;
    return out;
  }
  if (off < loopStart) {
    out.pcm.assign(pcm.begin() + static_cast<std::ptrdiff_t>(off), pcm.end());
    out.looped = true;
    out.loopStart = static_cast<std::uint32_t>(loopStart - off);
    out.loopEnd = static_cast<std::uint32_t>(loopEnd - off);
    return out;
  }
  const std::size_t loopLen = static_cast<std::size_t>(loopEnd - loopStart);
  const std::size_t pos = static_cast<std::size_t>(loopStart) +
                          ((off - static_cast<std::size_t>(loopStart)) % loopLen);
  out.pcm.reserve(loopLen);
  out.pcm.insert(out.pcm.end(), pcm.begin() + static_cast<std::ptrdiff_t>(pos),
                 pcm.begin() + static_cast<std::ptrdiff_t>(loopEnd));
  out.pcm.insert(out.pcm.end(), pcm.begin() + static_cast<std::ptrdiff_t>(loopStart),
                 pcm.begin() + static_cast<std::ptrdiff_t>(pos));
  out.looped = true;
  out.loopStart = 0;
  out.loopEnd = static_cast<std::uint32_t>(out.pcm.size());
  return out;
}

base::Result<std::shared_ptr<CachedMusyxRom>> loadOrGetCachedRom(Bytes rom) {
  static std::mutex cacheMutex;
  static std::shared_ptr<CachedMusyxRom> cached;
  const std::uint64_t fp = romFingerprint(rom);
  const std::uint64_t sz = static_cast<std::uint64_t>(rom.size());
  {
    std::lock_guard<std::mutex> lock(cacheMutex);
    if (cached != nullptr && cached->size == sz && cached->fingerprint == fp) {
      return {.value = cached, .error = {}};
    }
  }
  auto ra = parseRomAssets(rom);
  if (!ra.ok()) return fail<std::shared_ptr<CachedMusyxRom>>(ra.error.code, ra.error.detail);
  auto entry = std::make_shared<CachedMusyxRom>();
  entry->size = sz;
  entry->fingerprint = fp;
  entry->ra = std::move(ra.value);
  auto poolRes = readAsset(rom, entry->ra, entry->ra.assets[entry->ra.byPath.at("data/sound/pool_SND")]);
  if (!poolRes.ok()) return fail<std::shared_ptr<CachedMusyxRom>>(poolRes.error.code, poolRes.error.detail);
  auto projRes = readAsset(rom, entry->ra, entry->ra.assets[entry->ra.byPath.at("data/sound/proj_SND")]);
  if (!projRes.ok()) return fail<std::shared_ptr<CachedMusyxRom>>(projRes.error.code, projRes.error.detail);
  auto sdirRes = readAsset(rom, entry->ra, entry->ra.assets[entry->ra.byPath.at("data/sound/sdir_SND")]);
  if (!sdirRes.ok()) return fail<std::shared_ptr<CachedMusyxRom>>(sdirRes.error.code, sdirRes.error.detail);
  auto sampRes = readAsset(rom, entry->ra, entry->ra.assets[entry->ra.byPath.at("data/sound/samp_SND")]);
  if (!sampRes.ok()) return fail<std::shared_ptr<CachedMusyxRom>>(sampRes.error.code, sampRes.error.detail);
  entry->poolBytes = std::move(poolRes.value);
  entry->projBytes = std::move(projRes.value);
  entry->sdirBytes = std::move(sdirRes.value);
  entry->sampBytes = std::move(sampRes.value);
  entry->sdir = parseSdir(entry->sdirBytes);
  entry->pool = parsePool(entry->poolBytes);
  entry->project = parseProject(entry->projBytes);
  entry->rows = songRows(rom, entry->ra);
  {
    std::lock_guard<std::mutex> lock(cacheMutex);
    cached = entry;
  }
  return {.value = std::move(entry), .error = {}};
}

std::vector<std::int16_t> getDecodedPcm(const std::shared_ptr<CachedMusyxRom>& cache,
                                        const SdirEntry& sd) {
  {
    std::lock_guard<std::mutex> lock(cache->mtx);
    if (const auto it = cache->decodedPcm.find(sd.id); it != cache->decodedPcm.end()) {
      return it->second;
    }
  }
  std::vector<std::int16_t> pcm = decodeMusyxAdpcm(cache->sampBytes, sd.offset, sd.frames);
  {
    std::lock_guard<std::mutex> lock(cache->mtx);
    auto [it, inserted] = cache->decodedPcm.emplace(sd.id, std::move(pcm));
    return it->second;
  }
}

CachedMusyxRom::EncodedSpu getEncodedSpu(const std::shared_ptr<CachedMusyxRom>& cache,
                                         const SdirEntry& sd, std::uint32_t startOffset,
                                         const SlicedPcm& sliced) {
  const std::uint64_t key = sampleSpuKey(sd.id, startOffset);
  {
    std::lock_guard<std::mutex> lock(cache->mtx);
    if (const auto it = cache->encodedSpu.find(key); it != cache->encodedSpu.end()) {
      return it->second;
    }
  }
  const std::int64_t loop =
      sliced.looped ? static_cast<std::int64_t>(sliced.loopStart) : -1;
  const play::AdpcmStream encoded = play::encodeSpuAdpcm(sliced.pcm, loop);
  const play::RateTuningShift rateShift = play::rateTuningShift(static_cast<double>(sd.rate));
  CachedMusyxRom::EncodedSpu out;
  out.blocks = encoded.blocks;
  out.loopBlock = static_cast<std::uint32_t>(encoded.loopBlock);
  out.storedRateHz = sd.rate;
  out.semitoneShift = rateShift.semitones;
  out.centsShift = rateShift.cents;
  {
    std::lock_guard<std::mutex> lock(cache->mtx);
    auto [it, inserted] = cache->encodedSpu.emplace(key, std::move(out));
    return it->second;
  }
}

struct ReverbTapDebug {};

}  // namespace

const char* musyxLfoKindName(MusyxLfoKind kind) noexcept {
  switch (kind) {
    case MusyxLfoKind::PitchVibratoSine: return "vibrato-sine";
    case MusyxLfoKind::PitchRampA: return "pitch-ramp-A";
    case MusyxLfoKind::PitchRampB: return "pitch-ramp-B";
    case MusyxLfoKind::GeneralSineA: return "general-sine-A";
    case MusyxLfoKind::GeneralSineB: return "general-sine-B";
    case MusyxLfoKind::ModWheelLane: return "mod-wheel-lane";
  }
  return "unknown";
}

std::vector<std::int16_t> decodeMusyxAdpcm(Bytes samp, std::uint32_t offset,
                                           std::uint32_t frameCount) {
  std::vector<std::int16_t> out;
  if (frameCount == 0 || !inRange(samp.size(), offset, 256)) return out;
  out.reserve(frameCount);
  std::array<std::array<int, 8>, 16> book{};
  for (int k = 0; k < 16; ++k) {
    for (int j = 0; j < 8; ++j) {
      book[static_cast<std::size_t>(k)][static_cast<std::size_t>(j)] =
          static_cast<std::int16_t>((static_cast<std::uint16_t>(samp[offset + k * 16 + j * 2]) << 8) |
                                    samp[offset + k * 16 + j * 2 + 1]);
    }
  }
  const auto clamp16 = [](int v) { return static_cast<std::int16_t>(std::max(-32768, std::min(32767, v))); };
  for (std::size_t fp = offset + 256; out.size() < frameCount && fp + 0x28 <= samp.size(); fp += 0x28) {
    for (const auto& half : {std::array<std::size_t, 2>{0, 8}, std::array<std::size_t, 2>{4, 0x18}}) {
      const std::size_t rawo = half[0];
      const std::size_t nibo = half[1];
      const std::uint8_t c2 = samp[fp + nibo] & 0x7F;
      const int bi = (c2 & 0xF0) >> 4;
      const int rshift = c2 & 0x0F;
      if (bi >= 8) continue;
      const auto& b1 = book[static_cast<std::size_t>(bi * 2)];
      const auto& b2 = book[static_cast<std::size_t>(bi * 2 + 1)];
      std::array<int, 32> f{};
      f[0] = static_cast<std::int16_t>((samp[fp + rawo] << 8) | samp[fp + rawo + 1]);
      f[1] = static_cast<std::int16_t>((samp[fp + rawo + 2] << 8) | samp[fp + rawo + 3]);
      for (int i = 1; i < 16; ++i) {
        const std::uint8_t b = samp[fp + nibo + static_cast<std::size_t>(i)];
        f[static_cast<std::size_t>(2 * i)] =
            static_cast<std::int16_t>((b & 0xF0) << 8) >> rshift;
        f[static_cast<std::size_t>(2 * i + 1)] =
            static_cast<std::int16_t>((b & 0x0F) << 12) >> rshift;
      }
      const std::size_t base = out.size();
      for (int k = 0; k < 2 && out.size() < frameCount; ++k) out.push_back(clamp16(f[static_cast<std::size_t>(k)]));
      const std::array<std::array<int, 3>, 4> groups{{{{2, 0, 6}}, {{8, 6, 8}}, {{16, 14, 8}}, {{24, 22, 8}}}};
      for (const auto& g : groups) {
        const int l1 = base + static_cast<std::size_t>(g[1]) < out.size()
                           ? out[base + static_cast<std::size_t>(g[1])]
                           : 0;
        const int l2 = base + static_cast<std::size_t>(g[1] + 1) < out.size()
                           ? out[base + static_cast<std::size_t>(g[1] + 1)]
                           : 0;
        for (int i = 0; i < g[2] && out.size() < frameCount; ++i) {
          int acc = f[static_cast<std::size_t>(g[0] + i)] * 2048 + b1[static_cast<std::size_t>(i)] * l1 +
                    b2[static_cast<std::size_t>(i)] * l2;
          for (int k = 0; k < i; ++k) {
            acc += b2[static_cast<std::size_t>(k)] *
                   f[static_cast<std::size_t>(g[0] + i - 1 - k)];
          }
          out.push_back(clamp16(acc / 2048));
        }
      }
    }
  }
  return out;
}

bool looksLikeMusyxRom(Bytes rom) noexcept {
  RomLayout layout;
  if (!locateRomLayout(rom, &layout)) return false;
  bool pool = false, sdir = false, proj = false, samp = false;
  for (std::size_t i = 0; i + 8 <= rom.size(); ++i) {
    if (rom[i] == 'p' && rom[i + 1] == 'o' && rom[i + 2] == 'o' && rom[i + 3] == 'l' &&
        rom[i + 4] == '_' && rom[i + 5] == 'S' && rom[i + 6] == 'N' && rom[i + 7] == 'D') pool = true;
    if (rom[i] == 's' && rom[i + 1] == 'd' && rom[i + 2] == 'i' && rom[i + 3] == 'r' &&
        rom[i + 4] == '_' && rom[i + 5] == 'S' && rom[i + 6] == 'N' && rom[i + 7] == 'D') sdir = true;
    if (rom[i] == 'p' && rom[i + 1] == 'r' && rom[i + 2] == 'o' && rom[i + 3] == 'j' &&
        rom[i + 4] == '_' && rom[i + 5] == 'S' && rom[i + 6] == 'N' && rom[i + 7] == 'D') proj = true;
    if (rom[i] == 's' && rom[i + 1] == 'a' && rom[i + 2] == 'm' && rom[i + 3] == 'p' &&
        rom[i + 4] == '_' && rom[i + 5] == 'S' && rom[i + 6] == 'N' && rom[i + 7] == 'D') samp = true;
    if (pool && sdir && proj && samp) return true;
  }
  return false;
}

base::Result<MusyxRomSummary> summarizeMusyxRom(Bytes rom) {
  auto cached = loadOrGetCachedRom(rom);
  if (!cached.ok()) return fail<MusyxRomSummary>(cached.error.code, cached.error.detail);
  const CachedMusyxRom& c = *cached.value;
  MusyxRomSummary out;
  out.songCount = static_cast<int>(c.rows.size());
  out.sfxCount = static_cast<int>(c.project.sfx.size());
  out.sampleCount = static_cast<int>(c.sdir.size());
  out.macroCount = static_cast<int>(c.pool.macros.size());
  out.groupCount = static_cast<int>(c.project.groups.size());
  return {.value = std::move(out), .error = {}};
}

base::Result<collection::SongCatalog> musyxRomCatalogue(Bytes rom) {
  collection::SongCatalog cat;
  cat.driverId = std::string(kMusyxSourceDriverId);
  auto cached = loadOrGetCachedRom(rom);
  if (!cached.ok()) return fail<collection::SongCatalog>(cached.error.code, cached.error.detail);
  const CachedMusyxRom& c = *cached.value;
  const Project& project = c.project;
  const auto& rows = c.rows;
  cat.report.push_back("MusyX: " + std::to_string(rows.size()) + " song(s), " +
                       std::to_string(project.sfx.size()) + " sound effect(s); format findings credited to "
                       "MikeSemicolonD/RogueSquadron64Recomp (GPL-3.0)");
  for (std::size_t i = 0; i < rows.size(); ++i) {
    collection::CatalogSong row;
    row.kind = collection::SongKind::Music;
    row.title = humanSongName(rows[i].name);
    row.sourceIndex = static_cast<int>(i);
    const Asset& a = c.ra.assets[c.ra.byPath.at(rows[i].assetPath)];
    row.address = c.ra.base + a.offset;
    row.length = a.size;
    cat.music.push_back(std::move(row));
  }
  for (std::size_t i = 0; i < project.sfx.size(); ++i) {
    collection::CatalogSong row;
    row.kind = collection::SongKind::SoundEffect;
    row.title = "SFX 0x" + hex2(project.sfx[i].id) + " (macro " +
                std::to_string(project.sfx[i].macro) + ")";
    row.sourceIndex = static_cast<int>(i);
    row.address = 0;
    row.length = 0;
    cat.soundEffects.push_back(std::move(row));
  }
  return {.value = std::move(cat), .error = {}};
}

namespace {

std::uint32_t macroNominalDurationTicks(const std::vector<std::uint8_t>& macro) {
  double ms = 0.0;
  constexpr double kTickRate = 768.0;  // renderSfx's fixed 120 BPM-equivalent tick rate (384 PPQ)
  for (const MacroOp& o : macroOps(macro)) {
    if (o.op == 0x00) break;
    if (o.op != 0x04 && o.op != 0x07) continue;
    const std::uint32_t w1 = o.op == 0x07 ? (o.w1 | 0x100u) : o.w1;
    const std::uint32_t n = (w1 >> 16) & 0xFFFFu;
    if (n == 0xFFFFu) {
      ms += 2000.0;
      break;
    }
    ms += ((w1 >> 8) & 1u) ? static_cast<double>(n) : static_cast<double>(n) * 1000.0 / kTickRate;
    if (ms > 3000.0) break;
  }
  if (ms < 20.0) ms = 20.0;
  return static_cast<std::uint32_t>(std::lround(ms * kTickRate / 1000.0));
}

const SdirEntry* findSample(const std::vector<SdirEntry>& samples, int id) {
  for (const SdirEntry& s : samples) {
    if (s.id == id) return &s;
  }
  return nullptr;
}

// One executed SoundMacro voice, measured against the same command semantics as the reference
// MusyX interpreter (RogueSquadron64Recomp docs/reference/musyx-voice-mixing.md). The importer
// needs more than the first StartSample: a macro can wait, change its note, scale volume, then
// start a second sample for the sustain/release part of the same voice. logo1 does this in 244 of
// its 534 resolved voices (macros 37,112,173,212,213,216,218,221), which is why the first pass
// sounded like plucks where the game plays the sustained string layer.
struct MusyxVmStart {
  double timeSec = 0.0;
  int sampleId = -1;
  std::uint32_t startOffset = 0;
  bool startOffsetVariable = false;
  double pitch = 60.0;
  int volume = 0;  // 16.16, 0..0x7F0000 (before the engine's C[] curve)
  int pan = 64;
  bool hasAdsr = false;
  AdsrEntry adsr;
  // Effective envelope measured while this StartSample is the live one: time (s) and relative
  // amplitude (ADSR value x C[macro-volume]/C[start-volume]). Fitted to attack/decay/sustain for
  // the N64 native envelope after the VM finishes.
  std::vector<std::pair<double, double>> envelope;
  double fitAttack = 0.0, fitDecay = 0.0, fitSustain = 1.0, fitPeak = 1.0;
  // For a ramped sample the VM envelope is held through fitHold seconds and then released linearly
  // over fitRelease seconds. fitHold < 0 keeps the trace segment duration (raw-ADSR non-ramped case).
  double fitHold = -1.0, fitRelease = 0.020;
  bool hadRamp = false;
};

struct MusyxVmTrace {
  std::vector<MusyxVmStart> starts;
  double endSec = 0.0;
  int opcodes = 0;
};

struct MusyxVmOptions {
  int macro = 0;
  int note = 60;
  int velocity = 100;
  int pan = 64;
  double keyOffSec = 0.0;
  double tickRate = 768.0;
  double maxSec = 10.0;
  std::uint32_t seed = 1;
};

MusyxVmTrace runMusyxMacroVm(const Pool& pool, const std::vector<SdirEntry>& sdir,
                             const MusyxVmOptions& options) {
  constexpr double kMixRate = 22050.0;
  constexpr int kTickSamples = 384;
  constexpr double kTickMs = kTickSamples / kMixRate * 1000.0;
  constexpr double kTickDt = 4456.0;  // ms*256 per audio tick, the reference's fixed quantum
  MusyxVmTrace out;
  const auto clamp64 = [](std::int64_t v, std::int64_t hi) {
    return static_cast<int>(std::max<std::int64_t>(0, std::min<std::int64_t>(hi, v)));
  };
  const auto sq = [](int v) { return static_cast<int>(static_cast<std::int8_t>(v & 0xFF)); };
  const auto ticksToUnits = [&](int n) {
    return std::floor(static_cast<double>(n) * 32000.0 / options.tickRate) * 8.0;
  };

  struct WaitState {
    bool active = false;
    bool infinite = false;
    bool keyOff = false;
    bool sampleEnd = false;
    double units = 0.0;
  } waiting;
  struct RampState {
    bool active = false;
    int from = 0, to = 0;
    double total = 0.0, left = 0.0;
  } ramp;
  struct PanState {
    bool active = false;
    int from = 0, to = 0;
    double total = 0.0, left = 0.0;
  } panSweep;
  struct VibState {
    bool active = false;
    int period = 0, depth = 0, fine = 0;
    bool wheel = false;
    double phase = 0.0;
  } vib;
  struct LfoState {
    double period = 0.0, phase = 0.0;
  };
  LfoState lfo[2];
  struct RecEntry {
    int src = 0, op = 0, scale = 0;
  };
  std::vector<RecEntry> recVol{{7, 0, 0x100}}, recBend{{0x80, 0, 0x100}};
  bool pushedVol = false, pushedBend = false;
  int bendRangeDown = 2, bendRangeUp = 2;
  int age = 0, priority = 0;
  std::uint32_t ageSpeed = 0;
  std::optional<std::pair<int, int>> trap;

  const auto loadAdsr = [&](int id, std::optional<AdsrEntry>* slot) -> bool {
    const auto it = pool.adsrs.find(static_cast<std::uint16_t>(id));
    if (it == pool.adsrs.end()) return false;
    *slot = it->second;
    return true;
  };
  std::optional<AdsrEntry> adsr;
  { const auto m = pool.macros.find(static_cast<std::uint16_t>(options.macro)); if (m == pool.macros.end()) return out; }

  const int vol2 = options.velocity << 16;
  int vol = vol2;
  int pan = (options.pan & 0x80 ? 0x80 : options.pan) << 16;
  int note = options.note;
  int detune = 0;
  bool keyedOff = false;
  double keyOffAt = options.keyOffSec;
  bool stopReq = false;
  enum class Stage { Attack, Decay, Sustain, Release } stage = Stage::Sustain;
  double env = 1.0, envFrom = 1.0, envT = 0.0;
  bool sampleEver = false, sampleAlive = false;
  const SdirEntry* sample = nullptr;
  double samplePos = 0.0;

  int pcMacro = options.macro, pcStep = 0;
  std::vector<std::pair<int, int>> stack;
  bool stopped = false;
  bool unresolved = false;
  int steps = 0;
  std::uint32_t seed = options.seed;
  const auto rnd = [&]() {
    seed = seed * 1103515245u + 12345u;
    return static_cast<double>(seed) / 4294967296.0;
  };
  const auto startWait = [&](std::uint32_t w0, std::uint32_t w1) {
    const int b0 = static_cast<int>((w0 >> 24) & 0xFF), b1 = static_cast<int>((w0 >> 16) & 0xFF);
    const int b2 = static_cast<int>((w0 >> 8) & 0xFF);
    if ((b2 & 1) && keyedOff) return;
    if ((b0 & 1) && !sampleAlive) return;
    std::uint32_t n = w1 >> 16;
    if (b1 & 1) n = static_cast<std::uint32_t>(rnd() * 65536.0) % std::max<std::uint32_t>(1, n);
    waiting.active = true;
    waiting.infinite = n == 0xFFFFu;
    waiting.units = waiting.infinite ? 0.0 : (((w1 >> 8) & 1u) ? n * 256.0 : ticksToUnits(static_cast<int>(n)));
    waiting.keyOff = (b2 & 1) != 0;
    waiting.sampleEnd = (b0 & 1) != 0;
    if (!waiting.infinite && waiting.units == 0.0) waiting.active = false;
  };

  double tNow = 0.0;
  const std::int64_t totalSamples = static_cast<std::int64_t>(std::ceil(std::max(0.0, options.maxSec) * kMixRate));
  for (std::int64_t s = 0; s < totalSamples; s += kTickSamples) {
    tNow = static_cast<double>(s) / kMixRate;
    if (!keyedOff && tNow >= keyOffAt) {
      keyedOff = true;
      if (waiting.active && waiting.keyOff) waiting.active = false;
      if (trap.has_value()) {
        pcMacro = trap->first;
        pcStep = trap->second;
        waiting.active = false;
      }
    }
    if (waiting.active) {
      if (waiting.sampleEnd && !sampleAlive) waiting.active = false;
      else if (!waiting.infinite) {
        waiting.units -= kTickDt;
        if (waiting.units <= 0.0) waiting.active = false;
      }
    }

    while (!waiting.active && !stopped && steps++ < 200000) {
      const auto macroIt = pool.macros.find(static_cast<std::uint16_t>(pcMacro));
      if (macroIt == pool.macros.end()) { stopped = true; break; }
      const auto& code = macroIt->second;
      const std::size_t posBytes = static_cast<std::size_t>(pcStep) * 8;
      if (posBytes + 8 > code.size()) { stopped = true; break; }
      const std::uint32_t w0 = be32(code, posBytes), w1 = be32(code, posBytes + 4);
      const int op = static_cast<int>(w0 & 0x7Fu);
      const int b0 = static_cast<int>(w0 >> 24), b1 = static_cast<int>((w0 >> 16) & 0xFF);
      const int b2 = static_cast<int>((w0 >> 8) & 0xFF);
      ++pcStep;
      ++out.opcodes;
      switch (op) {
        case 0x00: if (!stack.empty()) { pcMacro = stack.back().first; pcStep = stack.back().second; stack.pop_back(); } else stopped = true; break;
        case 0x01: if (b2 && !stack.empty()) { pcMacro = stack.back().first; pcStep = stack.back().second; stack.pop_back(); } else stopped = true; break;
        case 0x03: if (b2 <= (vol >> 16)) { pcMacro = static_cast<int>(w0 >> 16); pcStep = static_cast<int>(w1 & 0xFFFFu); } break;
        case 0x04: startWait(w0, w1); break;
        case 0x07: startWait(w0, w1 | 0x100u); break;
        case 0x06: if (pool.macros.count(static_cast<std::uint16_t>(w0 >> 16)) && stack.size() < 16) {
            stack.emplace_back(pcMacro, pcStep);
            pcMacro = static_cast<int>(w0 >> 16); pcStep = static_cast<int>(w1 & 0xFFFFu);
          } break;
        case 0x0C: loadAdsr(static_cast<int>((w0 >> 8) & 0xFFFFu), &adsr); break;
        case 0x0D: {
          const int baseVol = ((w1 >> 8) & 0xFFu) != 0 ? vol2 : vol;
          vol = clamp64((static_cast<std::int64_t>(baseVol) * b2 >> 7) +
                            (static_cast<std::int64_t>(b1) << 16),
                        0x7F0000);
          if (!out.starts.empty() && out.starts.back().timeSec == tNow) {
            out.starts.back().volume = vol;
          }
          break;
        }
        case 0x0E: {
          const int t = static_cast<int>(((w0 >> 16) & 0xFFFFu) * 256u);
          const int a = b2 << 16;
          const int d = sq(static_cast<int>(w1 & 0xFFu)) << 16;
          pan = a;
          panSweep = {t != 0, a, a + d, static_cast<double>(t), static_cast<double>(t)};
          if (t == 0) pan = clamp64(static_cast<std::int64_t>(a) + d, 0x7F0000);
          break;
        }
        case 0x0F: {
          const double t = ((w1 >> 8) & 1u) ? static_cast<double>((w1 >> 16) & 0xFFFFu) * 256.0
                                            : ticksToUnits(static_cast<int>(w1 >> 16));
          const int target = clamp64(((static_cast<std::int64_t>(vol) * b2) >> 7) + (static_cast<std::int64_t>(b1) << 16), 0x7F0000);
          ramp = {true, vol, target, std::max(256.0, t), std::max(256.0, t)};
          if (!out.starts.empty()) out.starts.back().hadRamp = true;
          break;
        }
        case 0x10: {
          const int id = static_cast<int>((w0 >> 8) & 0xFFFFu);
          const SdirEntry* sd = findSample(sdir, id);
          if (sd != nullptr) {
            const int maxFrame = sd->frames > 0 ? static_cast<int>(sd->frames - 1) : 0;
            std::int64_t rawOff = 0;
            if (b0 == 0) {
              rawOff = static_cast<std::int64_t>(w1);
            } else if (b0 == 1) {
              rawOff = (static_cast<std::int64_t>(127 - (vol >> 16)) *
                        static_cast<std::int64_t>(w1)) /
                       127;
            } else if (b0 == 2) {
              rawOff = (static_cast<std::int64_t>(vol >> 16) * static_cast<std::int64_t>(w1)) / 127;
            } else {
              rawOff = static_cast<std::int64_t>(w1);
            }
            const int off = static_cast<int>(std::clamp<std::int64_t>(rawOff, 0, maxFrame));
            sample = sd;
            sampleEver = true;
            sampleAlive = true;
            samplePos = off;
            stage = adsr.has_value() ? Stage::Attack : Stage::Sustain;
            env = adsr.has_value() ? 0.0 : 1.0;
            envT = 0.0;
            MusyxVmStart st;
            st.timeSec = tNow;
            st.sampleId = id;
            st.startOffset = static_cast<std::uint32_t>(off);
            st.startOffsetVariable = (b0 != 0);
            st.pitch = static_cast<double>(note) + detune / 100.0;
            st.volume = vol;
            st.pan = pan >> 16;
            st.hasAdsr = adsr.has_value();
            if (adsr.has_value()) st.adsr = *adsr;
            st.hadRamp = ramp.active;
            out.starts.push_back(st);
          }
          break;
        }
        case 0x11: if (sampleEver) { stage = Stage::Release; envFrom = env; envT = 0.0; } break;
        case 0x12: stopReq = true; break;
        case 0x18: case 0x19: case 0x1A: {
          const int base = op == 0x19 ? 0 : (op == 0x18 && b0 == 0 ? note : options.note);
          note = std::clamp(base + sq(b2), 0, 127);
          detune = sq(b1);
          startWait(0, w1);
          break;
        }
        case 0x17: {
          const bool relative = ((w1 >> 8) & 0xFF) != 0;
          const int lo = relative ? std::clamp(note - b2, 0, 127) : std::min(b0, b2);
          const int hi = relative ? std::clamp(note + b0, 0, 127) : std::max(b0, b2);
          std::uint32_t sd = (static_cast<std::uint32_t>(pcMacro) << 12) + static_cast<std::uint32_t>(posBytes) + 1u;
          const auto r16 = [&]() { sd = sd * 1103515245u + 12345u; return static_cast<int>((sd >> 16) & 0xFFFFu); };
          note = lo + (hi > lo ? r16() % (hi - lo + 1) : 0);
          detune = (w1 & 0xFFu) ? (r16() % 201) - 100 : sq(b1);
          break;
        }
        case 0x1C: {
          const double t = ((w1 >> 8) & 1u) ? static_cast<double>((w1 >> 16) & 0xFFFFu) * 256.0
                                            : ticksToUnits(static_cast<int>(w1 >> 16));
          if (t > 0.0) {
            const int d = sq(b2);
            vib = {true, static_cast<int>(std::lround(t)), d < 0 ? -d : d, b1, (b0 & 3) != 0, d < 0 ? t / 2.0 : 0.0};
          } else vib.active = false;
          break;
        }
        case 0x28: trap = std::make_pair(static_cast<int>(w0 >> 16), static_cast<int>(w1 & 0xFFFFu)); break;
        case 0x30: age += static_cast<std::int16_t>((b0 << 8) | b1); break;
        case 0x31: age = static_cast<std::uint16_t>((b0 << 8) | b1); break;
        case 0x33: bendRangeDown = b2; bendRangeUp = b1; break;
        case 0x36: priority = static_cast<int>((b0 << 8) | b1); break;
        case 0x37: priority += static_cast<std::int16_t>((b0 << 8) | b1); break;
        case 0x38: ageSpeed = static_cast<std::uint32_t>((b0 << 8) | b1); break;
        case 0x40: case 0x42: {
          const bool bend = op == 0x42;
          int src = b2;
          if (src == 0x81) src = 0x82; else if (src == 0x82) src = 0xA0;
          else if (src == 0x83) src = 0xA1; else if (src == 0x84) src = 0x83;
          else if (src == 0x85) src = 0x84;
          const int scale = static_cast<int>((static_cast<std::int16_t>((b0 << 8) | b1) * 256) / 100);
          auto& rec = bend ? recBend : recVol;
          bool& pushed = bend ? pushedBend : pushedVol;
          const int recOp = static_cast<int>(w1 >> 24);
          if (!pushed || recOp == 0) { rec.clear(); pushed = true; }
          if (rec.size() < 4) rec.push_back({src, recOp, scale});
          break;
        }
        case 0x50: {
          const int n = b2 & 1;
          const double period = static_cast<double>((b0 << 8) | b1) * 256.0;
          if (lfo[n].period != 0.0) lfo[n].phase = 0.0;
          lfo[n].period = period;
          break;
        }
        default:
          // The remaining opcodes in the manual (PIANOPAN, pitch sweeps, SEND_FLAG, REV_LEVEL,
          // AGECNTVEL and the variable arithmetic group) do not occur in this cartridge's 330
          // macros. Keep them visible as unsupported rather than silently doing something.
          unresolved = true;
          break;
      }
    }

    if (stopped && !(stage == Stage::Release && sampleAlive)) break;
    if (waiting.active && waiting.infinite && !sampleAlive && !(waiting.keyOff && std::isfinite(keyOffAt))) break;

    if (ramp.active) {
      ramp.left -= kTickDt;
      vol = ramp.left <= 0.0 ? ramp.to : static_cast<int>(std::llround(ramp.to - (ramp.to - ramp.from) * ramp.left / ramp.total));
      if (ramp.left <= 0.0) ramp.active = false;
    }
    if (panSweep.active) {
      panSweep.left -= kTickDt;
      pan = panSweep.left <= 0.0 ? panSweep.to : clamp64(static_cast<std::int64_t>(std::llround(panSweep.to - (panSweep.to - panSweep.from) * panSweep.left / panSweep.total)), 0x7F0000);
      if (panSweep.left <= 0.0) panSweep.active = false;
    }
    for (LfoState& l : lfo) if (l.period != 0.0) l.phase += kTickDt;
    if (stopReq) {
      stopReq = false;
      sampleAlive = false;
    }
    if (adsr.has_value() && stage != Stage::Sustain) {
      envT += kTickMs;
      const double sus = adsr->sustain / 4096.0;
      if (stage == Stage::Attack) {
        env = adsr->attack ? std::min(1.0, envT / adsr->attack) : 1.0;
        if (env >= 1.0) { stage = Stage::Decay; envT = 0.0; }
      } else if (stage == Stage::Decay) {
        env = adsr->decay ? 1.0 + (sus - 1.0) * std::min(1.0, envT / adsr->decay) : sus;
        if (envT >= adsr->decay) { stage = Stage::Sustain; env = sus; }
      } else if (stage == Stage::Release) {
        // The measured driver's opcode 0x11 calls musyxStartVoiceRelease(voice, 1): a fixed
        // 20 ms release fade (docs/reference/musyx-voice-mixing.md §3/§4). The raw ADSR release
        // word can carry a high-bit mode (0xdbda here), not a 56-second linear fade.
        const double r = 20.0;
        env = std::max(0.0, envFrom * (1.0 - envT / r));
        if (env <= 0.0) sampleAlive = false;
      }
    } else if (!adsr.has_value() && stage == Stage::Release) {
      envT += kTickMs;
      env = std::max(0.0, envFrom * (1.0 - envT / 20.0));
      if (env <= 0.0) sampleAlive = false;
    }
    if (sampleAlive && sample != nullptr) {
      const double rate = std::max(1.0, static_cast<double>(sample->rate) * std::pow(2.0, (static_cast<double>(note) + detune / 100.0 - sample->root) / 12.0));
      const double advance = rate / kMixRate * kTickSamples;
      if (sample->loopLength > 1 && sample->loopStart < sample->frames && sample->loopStart + sample->loopLength <= sample->frames) {
        if (samplePos >= sample->loopStart) samplePos = sample->loopStart + std::fmod(samplePos - sample->loopStart, static_cast<double>(sample->loopLength));
        samplePos += advance;
        if (samplePos >= sample->loopStart + sample->loopLength) samplePos = sample->loopStart + std::fmod(samplePos - sample->loopStart, static_cast<double>(sample->loopLength));
      } else {
        samplePos += advance;
        if (samplePos >= static_cast<double>(sample->frames > 0 ? sample->frames - 1 : 0)) sampleAlive = false;
      }
    }
    if (sampleAlive && sample != nullptr && !out.starts.empty()) {
      MusyxVmStart& st = out.starts.back();
      const double ratio = st.volume > 0
                               ? std::pow(std::max(0, vol) / static_cast<double>(st.volume), 2.2)
                               : 0.0;
      st.envelope.emplace_back(tNow - st.timeSec, std::min(4.0, env * ratio));
    }
    if (stopped && !(stage == Stage::Release && sampleAlive)) break;
    out.endSec = tNow + static_cast<double>(kTickSamples) / kMixRate;
  }
  if (out.endSec == 0.0) out.endSec = std::min(options.maxSec, keyOffAt + 0.05);
  for (std::size_t si = 0; si < out.starts.size(); ++si) {
    MusyxVmStart& st = out.starts[si];
    if (!st.hadRamp) {
      // No $0F volume ramp while this sample is live: the raw ADSR table is the exact envelope.
      if (st.hasAdsr) {
        st.fitAttack = st.adsr.attack / 1000.0;
        st.fitDecay = st.adsr.decay / 1000.0;
        st.fitSustain = std::clamp(st.adsr.sustain / 4096.0, 0.0, 1.0);
      }
      continue;
    }
    const double totalEnd = (si + 1 < out.starts.size() ? out.starts[si + 1].timeSec : out.endSec) -
                            st.timeSec;
    if (st.envelope.empty()) {
      if (st.hasAdsr) {
        st.fitAttack = std::max(0.0, totalEnd - 0.02);
        st.fitDecay = 0.0;
        st.fitSustain = 0.0;
      }
      continue;
    }
    double peak = 0.0;
    std::size_t peakAt = 0;
    for (std::size_t i = 0; i < st.envelope.size(); ++i) {
      if (st.envelope[i].second > peak) { peak = st.envelope[i].second; peakAt = i; }
    }
    if (peak <= 1e-9) {
      st.fitAttack = 0.0;
      st.fitSustain = 0.0;
      st.fitDecay = std::max(0.001, totalEnd);
      continue;
    }
    st.fitPeak = peak;
    // The measured envelope may hold (ADSR sustain, or no ADSR) and only later descend through the
    // macro's volume ramps/key-off. Collapse that into ADSR attack/decay/sustain up to the last
    // plateau point, then use the engine's linear RELEASE for the final descent. Fitting a single
    // decay across the whole trace made a 4.5 s string/pad note fade from tick 0 instead of holding
    // for its 2.7 s key-off wait and then releasing for 1.8 s.
    const auto norm = [&](std::size_t i) { return st.envelope[i].second / peak; };
    std::size_t holdAt = st.envelope.size() - 1;
    // Skip a silent tail after the ramp reaches zero (macro209 holds its last 20 ms at zero).
    const bool zeroTail = norm(st.envelope.size() - 1) <= 0.01;
    while (zeroTail && holdAt > peakAt + 1 &&
           std::abs(norm(holdAt - 1) - norm(holdAt)) <= 0.002) {
      --holdAt;
    }
    // Then walk back up the final descent to the plateau that preceded it.
    while (holdAt > peakAt) {
      if (norm(holdAt - 1) > norm(holdAt) + 0.002) {
        --holdAt;
      } else {
        break;
      }
    }
    st.fitAttack = st.hasAdsr ? st.adsr.attack / 1000.0 : 0.0;
    st.fitHold = st.envelope[holdAt].first;
    if (st.fitHold < st.fitAttack) st.fitAttack = st.fitHold;
    st.fitSustain = std::clamp(st.envelope[holdAt].second / peak, 0.0, 1.0);
    st.fitDecay = std::max(0.0, st.fitHold - st.fitAttack);
    if (st.hasAdsr) {
      const double rawSustain = std::clamp(st.adsr.sustain / 4096.0, 0.0, 1.0);
      if (std::abs(rawSustain - st.fitSustain) <= 0.02) {
        // The ADSR table's own decay reaches the measured sustain plateau; keep its duration
        // instead of stretching the decay across the hold (macro209: 1000 ms, not 2540 ms).
        st.fitDecay = std::max(0.0, st.adsr.decay / 1000.0);
      }
    }
    const double rawRelease = std::max(0.020, totalEnd - st.fitHold);
    double energy = 0.0;
    for (std::size_t i = holdAt; i + 1 < st.envelope.size(); ++i) {
      const double dt = st.envelope[i + 1].first - st.envelope[i].first;
      if (dt <= 0.0) continue;
      const double y1 = st.envelope[i].second;
      const double y2 = st.envelope[i + 1].second;
      energy += 0.5 * (y1 * y1 + y2 * y2) * dt;
    }
    const double y0 = st.envelope[holdAt].second;
    const double effectiveRelease = (y0 > 1e-9) ? (3.0 * energy / (y0 * y0)) : 0.020;
    st.fitRelease = std::clamp(effectiveRelease, 0.020, rawRelease);
  }
  (void)vib; (void)priority; (void)bendRangeDown; (void)bendRangeUp; (void)age; (void)ageSpeed; (void)unresolved;
  return out;
}

void addControl(std::vector<ControlBuild>* controls, std::uint32_t tick, int kind, int value) {
  controls->push_back({tick, kind, value});
}

void normalizeControls(std::vector<ControlBuild>* controls) {
  std::stable_sort(controls->begin(), controls->end(), [](const ControlBuild& a, const ControlBuild& b) {
    return a.tick < b.tick;
  });
}

}  // namespace

base::Result<driver::ImportedSong> importMusyxRom(Bytes rom, const driver::ImportOptions& options,
                                           MusyxEffects* effectsOut) {
  using driver::ImportedSong;
  ImportedSong result;
  result.sourceDriverId = std::string(kMusyxSourceDriverId);
  result.versionText = "Factor 5 MusyX (Rogue Squadron N64)";
  result.bankLabel = "MusyX pool_SND / samp_SND";

  auto cachedResult = loadOrGetCachedRom(rom);
  if (!cachedResult.ok()) {
    return fail<ImportedSong>(cachedResult.error.code, cachedResult.error.detail);
  }
  const std::shared_ptr<CachedMusyxRom>& cache = cachedResult.value;
  const RomAssets& ra = cache->ra;
  const auto assetBytes = [&](const std::string& path, std::vector<std::uint8_t>* out) -> bool {
    {
      std::lock_guard<std::mutex> lock(cache->mtx);
      if (const auto it = cache->songAssets.find(path); it != cache->songAssets.end()) {
        *out = it->second;
        return true;
      }
    }
    const auto found = ra.byPath.find(path);
    if (found == ra.byPath.end()) return false;
    auto bytes = readAsset(rom, ra, ra.assets[found->second]);
    if (!bytes.ok()) return false;
    *out = bytes.value;
    {
      std::lock_guard<std::mutex> lock(cache->mtx);
      cache->songAssets.emplace(path, std::move(bytes.value));
    }
    return true;
  };
  const std::vector<SdirEntry>& sdir = cache->sdir;
  const Pool& pool = cache->pool;
  const Project& project = cache->project;
  MusyxEffects fx;

  const bool sfx = options.sourceSlotKind == collection::SongKind::SoundEffect;
  std::vector<TrackBuild> builds;
  std::string songName;
  std::uint32_t sourceSongId = 0;
  Song song;
  const Group* group = nullptr;
  if (sfx) {
    if (options.sourceSlot < 0 || static_cast<std::size_t>(options.sourceSlot) >= project.sfx.size()) {
      return fail<ImportedSong>(Code::UnsupportedValue,
                                "MusyX: sound effect slot " + std::to_string(options.sourceSlot) +
                                    " is outside the " + std::to_string(project.sfx.size()) +
                                    " enumerated rows");
    }
    const SfxEntry& se = project.sfx[static_cast<std::size_t>(options.sourceSlot)];
    songName = "SFX 0x" + hex2(se.id);
    TrackBuild tb;
    tb.index = 0;
    tb.channel = 0;
    NoteBuild nb;
    nb.tick = 0;
    nb.originalKey = se.key;
    nb.velocity = se.velocity;
    nb.sourceProgram = se.macro;
    std::uint32_t duration = 1536;
    std::vector<std::pair<int, ResolvedVoice>> resolved;
    if (se.macro & 0x8000u) {
      for (ResolvedVoice v : resolveVoice(pool, se.macro, se.key, se.velocity, se.pan, 0)) {
        resolved.emplace_back(v.macro, v);
      }
    } else {
      resolved.emplace_back(se.macro, ResolvedVoice{se.macro, se.key, se.velocity, se.pan, 0});
    }
    for (const auto& [macroId, v] : resolved) {
      const auto m = pool.macros.find(static_cast<std::uint16_t>(macroId));
      if (m == pool.macros.end()) continue;
      nb.voices.push_back(v);
      duration = std::max(duration, macroNominalDurationTicks(m->second));
    }
    nb.duration = duration;
    tb.notes.push_back(std::move(nb));
    addControl(&tb.controls, 0, 1, 127);
    addControl(&tb.controls, 0, 2, 64);
    addControl(&tb.controls, 0, 3, 0);
    builds.push_back(std::move(tb));
    // SFX have no sequence file: use a default tempo.
    song.bpm = 120;
  } else {
    const std::vector<SongRow>& rows = cache->rows;
    if (options.sourceSlot < 0 || static_cast<std::size_t>(options.sourceSlot) >= rows.size()) {
      return fail<ImportedSong>(Code::UnsupportedValue,
                                "MusyX: song slot " + std::to_string(options.sourceSlot) +
                                    " is outside the " + std::to_string(rows.size()) + " song rows");
    }
    const SongRow& row = rows[static_cast<std::size_t>(options.sourceSlot)];
    songName = row.name;
    sourceSongId = row.id;
    std::vector<std::uint8_t> songBytes;
    if (!assetBytes(row.assetPath, &songBytes)) {
      return fail<ImportedSong>(Code::CorruptHeader,
                                "MusyX: song asset '" + row.assetPath + "' failed to decode");
    }
    auto parsed = parseSong(songBytes);
    if (!parsed.ok()) return fail<ImportedSong>(parsed.error.code, parsed.error.detail);
    song = std::move(parsed.value);
    const auto groupIt = project.groups.find(static_cast<std::uint16_t>(sourceSongId));
    if (groupIt != project.groups.end()) group = &groupIt->second;
    if (group == nullptr) {
      fx.notes.push_back("song id " + std::to_string(sourceSongId) +
                         " has no proj_SND group; all channels use program 0 with default controllers");
    }
    int silentNotes = 0;
    for (const Track& src : song.tracks) {
      TrackBuild tb;
      tb.index = src.index;
      tb.channel = src.channel;
      const int ch = std::clamp(src.channel, 0, 15);
      Setup state;
      if (group != nullptr) state = group->setup[static_cast<std::size_t>(ch)];
      int program = state.program;
      int volume = state.volume;
      int pan = state.pan;
      int reverb = state.reverb;
      addControl(&tb.controls, 0, 0, program);
      addControl(&tb.controls, 0, 1, volume);
      addControl(&tb.controls, 0, 2, pan);
      addControl(&tb.controls, 0, 3, reverb);
      for (const RegionUse& use : src.regions) {
        if (use.loopMarker) continue;
        if (use.program != 0xFF) addControl(&tb.controls, use.start, 0, use.program & 0x7F);
        if (use.volume != 0xFF) addControl(&tb.controls, use.start, 1, use.volume);
        const auto regionIt = song.regions.find(use.region);
        if (regionIt == song.regions.end()) continue;
        const Region& reg = regionIt->second;
        std::uint32_t laneTick = use.start;
        int bend = 0x2000;
        addControl(&tb.controls, laneTick, 4, bend);
        for (const LanePoint& x : reg.bend) {
          laneTick += x.dt;
          bend += x.dv;
          addControl(&tb.controls, laneTick, 4, bend);
          if (x.dv != 0) ++fx.bendEvents;
        }
        laneTick = use.start;
        int mod = 0;
        bool modPushed = false;
        for (const LanePoint& x : reg.mod) {
          laneTick += x.dt;
          mod += x.dv;
          addControl(&tb.controls, laneTick, 5, std::clamp(mod >> 7, 0, 127));
          if (x.dv != 0) {
            ++fx.modWheelEvents;
            modPushed = true;
          }
        }
        if (modPushed) {
          MusyxLfoMeasurement m;
          m.kind = MusyxLfoKind::ModWheelLane;
          m.track = src.index;
          m.target = "CC1 / mod wheel";
          m.shape = "accumulated 14-bit lane (not a fixed-rate oscillator)";
          m.evidence = "_SNG region lane: dt/dv varints accumulate into CC1; value = clamp(acc>>7,0,127)";
          fx.lfos.push_back(std::move(m));
        }
        for (const Event8& ev : reg.events) {
          const std::uint32_t tick = use.start + ev.tick;
          if (ev.a < 0x80) {
            NoteBuild nb;
            nb.tick = tick;
            nb.duration = ev.duration;
            nb.originalKey = std::clamp(static_cast<int>(ev.a) + use.transpose, 0, 127);
            nb.velocity = std::clamp(static_cast<int>(ev.b) + use.velocityAdd, 0, 127);
            nb.voices = {};
            nb.sourceProgram = -1;
            // Resolve after the sorted controls give the program in force at this tick. Stored in a
            // temporary pseudo-note with the original program; replaced below.
            tb.notes.push_back(std::move(nb));
          } else if (ev.b == 0) {
            addControl(&tb.controls, tick, 0, ev.a & 0x7F);
          } else if (ev.b >= 0x80) {
            ++fx.ccEvents;
            const int cc = ev.b & 0x7F;
            const int value = ev.a & 0x7F;
            if (cc == 7) addControl(&tb.controls, tick, 1, value);
            else if (cc == 10) addControl(&tb.controls, tick, 2, value);
            else if (cc == 91) addControl(&tb.controls, tick, 3, value);
            else if (cc == 1) addControl(&tb.controls, tick, 5, value);
          }
          // ev.b == 1 is the sequence's other control path; the reference song renderer treats it
          // as a controller event on the modulation lane. It is counted, not silently mapped to CC.
          else {
            ++fx.ccEvents;
          }
        }
      }
      normalizeControls(&tb.controls);
      std::stable_sort(tb.notes.begin(), tb.notes.end(), [](const NoteBuild& a, const NoteBuild& b) {
        return a.tick < b.tick;
      });
      std::size_t c = 0;
      for (NoteBuild& nb : tb.notes) {
        while (c < tb.controls.size() && tb.controls[c].tick <= nb.tick) {
          const ControlBuild& cb = tb.controls[c++];
          if (cb.kind == 0) program = cb.value;
          else if (cb.kind == 1) volume = cb.value;
          else if (cb.kind == 2) pan = cb.value;
          else if (cb.kind == 3) reverb = cb.value;
        }
        nb.sourceProgram = program;
        if (group == nullptr) {
          // No instrument table: make one direct macro voice at program 0 only if that macro exists.
          const auto m = pool.macros.find(0);
          if (m != pool.macros.end()) nb.voices.push_back({0, nb.originalKey, nb.velocity, 0x40, 0});
        } else {
          const auto& table = (ch == 9) ? group->drums : group->programs;
          const auto entry = table.find(program);
          if (entry != table.end()) {
            nb.voices = resolveVoice(pool, entry->second.target, nb.originalKey, nb.velocity, 0x40,
                                     entry->second.prio);
          }
        }
        if (nb.voices.empty()) ++silentNotes;
      }
      (void)volume;
      (void)pan;
      (void)reverb;
      builds.push_back(std::move(tb));
    }
    if (silentNotes > 0) {
      result.report.push_back("MusyX: " + std::to_string(silentNotes) +
                              " note(s) resolve through a silent keymap entry or an unknown macro");
      fx.notes.push_back(std::to_string(silentNotes) + " silently unresolved sequencer note(s)");
    }
  }

  // ---- the instruments are the SoundMacros the selected song/SFX resolves to ---------------
  // EXECUTE THE SOUNDMACRO VM per resolved voice. A voice is not one HubNote: every StartSample
  // along its macro path is a separate sample segment (first sample -> wait/keyoff/wait -> second
  // sample, with its own ADSR snapshot, note/detune and volume). Without this flattening the first
  // StartSample was repeated for the whole event and logo1's decaying plucks replaced the string
  // sustain samples. See runMusyxMacroVm.
  std::size_t vmInputVoices = 0, vmStartedVoices = 0, vmExtraVoices = 0, vmSilentVoices = 0,
              vmSegments = 0;
  std::vector<TrackBuild> segmentedBuilds;
  segmentedBuilds.reserve(builds.size());
  const auto vmTickRateAt = [&](std::uint32_t tick) {
    int bpm = song.bpm;
    for (const auto& [at, value] : song.tempos) {
      if (at <= tick && value != 0) bpm = static_cast<int>(value);
    }
    const double rate = std::floor(static_cast<double>(bpm) * 6.4);
    return rate > 0.0 ? rate : 768.0;
  };
  for (const TrackBuild& tb : builds) {
    TrackBuild stb;
    stb.index = tb.index;
    stb.channel = tb.channel;
    stb.controls = tb.controls;
    for (const NoteBuild& nb : tb.notes) {
      for (const ResolvedVoice& rv : nb.voices) {
        ++vmInputVoices;
        if (!pool.macros.count(static_cast<std::uint16_t>(rv.macro))) { ++vmSilentVoices; continue; }
        const double tickRate = vmTickRateAt(nb.tick);
        MusyxVmOptions vo;
        vo.macro = rv.macro;
        vo.note = rv.note;
        vo.velocity = rv.velocity;
        vo.pan = rv.pan;
        vo.keyOffSec = static_cast<double>(nb.duration) / tickRate;
        vo.tickRate = tickRate;
        vo.maxSec = vo.keyOffSec + 10.0;
        vo.seed = static_cast<std::uint32_t>(nb.tick * 8u + rv.macro + 1u);
        const MusyxVmTrace trace = runMusyxMacroVm(pool, sdir, vo);
        if (trace.starts.empty()) { ++vmSilentVoices; continue; }
        ++vmStartedVoices;
        if (trace.starts.size() > 1) ++vmExtraVoices;
        for (std::size_t i = 0; i < trace.starts.size(); ++i) {
          const MusyxVmStart& st = trace.starts[i];
          const SdirEntry* sd = findSample(sdir, st.sampleId);
          if (st.sampleId < 0 || sd == nullptr) continue;
          std::uint32_t segOffset = st.startOffset;
          if (st.startOffsetVariable && sd->frames > 0) {
            segOffset = std::min<std::uint32_t>((segOffset + 128u) & ~255u, sd->frames - 1);
          }
          NoteBuild sn;
          sn.tick = nb.tick + static_cast<std::uint32_t>(std::max(0L, std::lround(st.timeSec * tickRate)));
          const double endSec = i + 1 < trace.starts.size() ? trace.starts[i + 1].timeSec : trace.endSec;
          sn.duration = static_cast<std::uint32_t>(std::max(1L, std::lround((endSec - st.timeSec) * tickRate)));
          sn.originalKey = std::clamp(static_cast<int>(std::lround(st.pitch)), 0, 127);
          sn.velocity = std::clamp(static_cast<int>(std::lround(st.volume / 65536.0)), 0, 127);
          sn.sourceProgram = nb.sourceProgram;
          ResolvedVoice nv = rv;
          nv.vm = true;
          nv.vmSample = st.sampleId;
          nv.vmPitch = st.pitch;
          nv.vmVolume = st.volume;
          nv.vmHasAdsr = st.hasAdsr;
          nv.vmAdsr = st.adsr;
          nv.vmFirst = (i == 0);
          nv.vmAttack = st.fitAttack;
          nv.vmDecay = st.fitDecay;
          nv.vmSustain = st.fitSustain;
          nv.vmPeak = st.fitPeak;
          nv.vmRelease = st.fitRelease;
          nv.vmHoldTicks = st.fitHold >= 0.0
                               ? static_cast<int>(std::max(1L, std::lround(st.fitHold * tickRate)))
                               : -1;
          nv.vmStartOffset = segOffset;
          nv.velocity = sn.velocity;
          sn.voices.push_back(std::move(nv));
          stb.notes.push_back(std::move(sn));
          ++vmSegments;
        }
      }
    }
    segmentedBuilds.push_back(std::move(stb));
  }
  builds = std::move(segmentedBuilds);
  fx.notes.push_back("SoundMacro VM: " + std::to_string(vmInputVoices) + " voice(s), " +
                     std::to_string(vmStartedVoices) + " started, " + std::to_string(vmSegments) +
                     " sample segment(s), " + std::to_string(vmExtraVoices) +
                     " voice(s) with more than one StartSample, " + std::to_string(vmSilentVoices) +
                     " silent path(s)");

  using ArtKey = std::tuple<int, int, int, int, int, int, std::uint32_t>;
  std::map<ArtKey, int> artMap;
  std::vector<int> artToMacro;
  struct ArtVariant {
    int macro = 0, sample = -1;
    double attack = 0.0, decay = 0.0, sustain = 1.0;
    double release = 0.020;
    std::uint32_t startOffset = 0;
  };
  std::vector<ArtVariant> artVariant;
  for (const TrackBuild& tb : builds) {
    for (const NoteBuild& nb : tb.notes) {
      for (const ResolvedVoice& v : nb.voices) {
        if (!v.vm) continue;
        const int a = static_cast<int>(std::lround(v.vmAttack * 200.0));   // 5 ms bucket
        const int d = static_cast<int>(std::lround(v.vmDecay * 200.0));    // 5 ms bucket
        const int s = static_cast<int>(std::lround(v.vmSustain * 100.0));  // 1% bucket
        const int rel = static_cast<int>(std::lround(v.vmRelease * 20.0));  // 50 ms bucket
        const ArtKey key{v.macro, v.vmSample, a, d, s, rel, v.vmStartOffset};
        if (!artMap.count(key)) {
          const int index = static_cast<int>(artToMacro.size());
          artMap.emplace(key, index);
          artToMacro.push_back(v.macro);
          artVariant.push_back({v.macro, v.vmSample, v.vmAttack, v.vmDecay, v.vmSustain,
                                v.vmRelease, v.vmStartOffset});
        }
      }
    }
  }
  if (artToMacro.empty() && !builds.empty()) {
    return fail<ImportedSong>(Code::UnsupportedValue,
                              "MusyX: no selected note resolves to a SoundMacro with a sample");
  }

  result.bank.sourceDriverId = result.sourceDriverId;
  result.instrumentModel = {};
  auto native = std::make_shared<N64NativeBank>();
  std::unordered_map<int, MacroVibrato> vibratoCache;
  std::unordered_map<int, std::uint32_t> naturalTicksCache;
  std::vector<std::optional<AdsrEntry>> artAdsr;
  artAdsr.resize(artToMacro.size());
  double defaultTickRate = std::floor(static_cast<double>(song.bpm) * 6.4);
  if (defaultTickRate <= 0.0) defaultTickRate = 768.0;
  std::set<int> scannedMacros;
  struct EncodedSampleRow {
    std::uint32_t spuStart = 0, spuLoop = 0;
    std::uint32_t storedRateHz = 44100;
    int semitoneShift = 0;
    int centsShift = 0;
  };
  std::unordered_map<std::uint64_t, EncodedSampleRow> encodedCache;
  for (std::size_t a = 0; a < artVariant.size(); ++a) {
    const ArtVariant& av = artVariant[a];
    const int macroId = av.macro;
    const auto& macroData = pool.macros.at(static_cast<std::uint16_t>(macroId));
    const SdirEntry* sd = findSample(sdir, av.sample);
    if (sd == nullptr) {
      return fail<ImportedSong>(Code::UnsupportedValue,
                                "MusyX: macro " + std::to_string(macroId) + " starts an unknown sample");
    }
    const std::vector<std::int16_t> basePcm = getDecodedPcm(cache, *sd);
    const SlicedPcm sliced = sliceSamplePcm(basePcm, *sd, av.startOffset);
    N64NativeSample ns;
    ns.pcm = sliced.pcm;
    ns.sourceRateHz = sd->rate;
    ns.rootKey = sd->root;
    ns.rootKeyFull = sd->root;
    ns.looped = sliced.looped;
    ns.loopStartSamples = sliced.loopStart;
    ns.loopEndSamples = sliced.loopEnd;
    // Effective envelope measured by the VM (ADSR x macro volume ramp fit), not the raw ADSR alone:
    // e.g. macro 112's second sample starts with attack 100 ms and then its $0F ramp fades the
    // voice to zero over 1500 ms. The final ramp becomes the native release; key-off $11 alone is
    // the measured fixed 20 ms fade. A held pad keeps its plateau before that release.
    ns.hasNativeEnvelope = true;
    ns.attackSeconds = std::max(0.0, av.attack);
    ns.decaySeconds = std::max(0.0, av.decay);
    ns.sustainLevel = std::clamp(av.sustain, 0.0, 1.0);
    ns.releaseSeconds = std::max(0.020, av.release);
    ns.releaseHolds = false;
    // The canonical bank also gets a real PSX-ADPCM copy for the generic Player and the bank-driven
    // tools. Encode at the sample's native rate with rateTuningShift so no 44.1 kHz resample is
    // needed, and cache the encoded blocks in CachedMusyxRom across imports.
    const std::uint64_t spuKey = sampleSpuKey(sd->id, av.startOffset);
    EncodedSampleRow spuRow;
    if (const auto cached = encodedCache.find(spuKey); cached != encodedCache.end()) {
      spuRow = cached->second;
    } else {
      const CachedMusyxRom::EncodedSpu encoded =
          getEncodedSpu(cache, *sd, av.startOffset, sliced);
      spuRow.spuStart = static_cast<std::uint32_t>(result.bank.samples.size());
      result.bank.samples.insert(result.bank.samples.end(), encoded.blocks.begin(),
                                 encoded.blocks.end());
      spuRow.spuLoop = spuRow.spuStart + encoded.loopBlock * 16u;
      spuRow.storedRateHz = encoded.storedRateHz;
      spuRow.semitoneShift = encoded.semitoneShift;
      spuRow.centsShift = encoded.centsShift;
      encodedCache.emplace(spuKey, spuRow);
    }
    play::AkaoBank::SourcePcm sourcePcm;
    sourcePcm.pcm = ns.pcm;
    sourcePcm.loopStart = ns.looped ? ns.loopStartSamples : 0;
    sourcePcm.loopEnd = ns.looped ? ns.loopEndSamples : 0;
    sourcePcm.looped = ns.looped;
    sourcePcm.sampleRate = sd->rate;
    sourcePcm.rootKey = sd->root;
    result.bank.sourcePcm.push_back(std::move(sourcePcm));
    native->samples.push_back(std::move(ns));

    play::AkaoArticulation art;
    art.unityKey = sd->root - spuRow.semitoneShift;
    art.fineTuneCents = spuRow.centsShift;
    art.storedRateHz = spuRow.storedRateHz;
    art.spuStart = spuRow.spuStart;
    art.spuLoop = spuRow.spuLoop;
    art.sourceSampleId = static_cast<std::int16_t>(sd->id);
    art.sourceVolume = 127;
    result.bank.articulations.push_back(art);
    result.bank.articulationNames.push_back("MusyX macro " + std::to_string(macroId) + " / sample " +
                                            std::to_string(sd->id));
    result.bank.articulationSources.push_back("pool_SND SoundMacro " + std::to_string(macroId));
    result.bank.programMap.push_back(static_cast<std::int32_t>(a));

    hub::HubSample hs;
    hs.id = "n64musyx:smp:" + std::to_string(a);
    hs.name = "MusyX sample " + std::to_string(sd->id);
    hs.encoding = "pcm_s16";
    hs.sampleRate = sd->rate;
    hs.rootKey = sd->root;
    hs.encodedBytes = sd->frames;
    hs.loop.start = ns.loopStartSamples;
    hs.loop.end = ns.loopEndSamples;
    hs.loop.repeat = ns.looped;
    hs.dataRef = "embedded:musyx";
    result.hubScore.samples.push_back(std::move(hs));

    hub::HubInstrument hi;
    hi.id = "musyx:macro:" + std::to_string(macroId) + ":smp:" + std::to_string(sd->id) +
            ":env:" + std::to_string(a);
    hi.name = "MusyX macro " + std::to_string(macroId) + " / sample " + std::to_string(sd->id);
    hi.regions.push_back(hub::HubRegion{.lowKey = 0, .highKey = 127,
                                        .sample = "n64musyx:smp:" + std::to_string(a),
                                        .volume = 1.0, .pitchRatio = 1.0});
    result.hubScore.instruments.push_back(std::move(hi));

    config::Sample cs;
    cs.id = static_cast<int>(a);
    cs.name = "MusyX sample " + std::to_string(sd->id);
    cs.source = "Rogue Squadron sdir_SND";
    cs.unityKey = sd->root;
    result.instrumentModel.samples.push_back(std::move(cs));
    config::Instrument ci;
    ci.program = static_cast<int>(a);
    ci.name = "MusyX macro " + std::to_string(macroId) + " / sample " + std::to_string(sd->id);
    ci.source = "Rogue Squadron pool_SND";
    ci.samples.push_back(static_cast<int>(a));
    config::InstrumentRegion reg;
    reg.lowKey = 0;
    reg.highKey = 127;
    reg.sample = static_cast<int>(a);
    reg.volume = 127;
    ci.regions.push_back(reg);
    result.instrumentModel.instruments.push_back(std::move(ci));

    if (scannedMacros.insert(macroId).second) {
      const MacroVibrato mv = macroVibrato(macroData, defaultTickRate);
      vibratoCache.emplace(macroId, mv);
      naturalTicksCache.emplace(macroId, macroNaturalDurationTicks(macroData, defaultTickRate));
      scanMacroEffects(macroId, macroData, static_cast<double>(song.bpm), defaultTickRate, &fx);
    }
  }
  native->mixHeadroom = 1.0;

  // ---- hub score ---------------------------------------------------------------------------------
  auto& hub = result.hubScore;
  hub.schemaVersion = hub::kHubSchemaVersion;
  hub.provenance.sourceDriver = result.sourceDriverId;
  hub.provenance.sourceName = songName;
  hub.provenance.sourceContainer = "Star Wars: Rogue Squadron (N64) cartridge";
  hub.provenance.nativeAnchor = false;
  hub.timing.ticksPerQuarter = 384;
  // MusyX note velocity is a 7-bit volume index into the engine's nonlinear volume table
  // (C[32]~0.05, C[64]~0.21, C[96]~0.54, C[127]=1.0; roughly x^2.2). N64's hub already has the
  // squared-velocity law for the same shaped gain, so use it rather than linear velocity: linear
  // velocity made logo1's velocity-25 harp layer dominate the velocity-55+ string layer.
  hub.velocitySquared = true;
  hub.timing.meterMap.push_back({.tick = 0, .numerator = 4, .denominator = 4});
  std::vector<std::pair<std::uint32_t, std::uint32_t>> tempos;
  tempos.emplace_back(0, song.bpm);
  for (const auto& t : song.tempos) tempos.push_back(t);
  std::stable_sort(tempos.begin(), tempos.end(),
                   [](const auto& a, const auto& b) { return a.first < b.first; });
  for (std::size_t i = 0; i < tempos.size(); ++i) {
    if (tempos[i].second == 0) continue;
    const double ticksPerSecond = std::floor(static_cast<double>(tempos[i].second) * 6.4);
    if (i + 1 < tempos.size() && tempos[i + 1].first == tempos[i].first) continue;  // last wins
    hub::HubTempoPoint tp;
    tp.tick = static_cast<std::int32_t>(tempos[i].first);
    tp.bpm = ticksPerSecond > 0.0 ? ticksPerSecond / 6.4 : 120.0;
    if (!hub.timing.tempoMap.empty() && hub.timing.tempoMap.back().tick == tp.tick) {
      hub.timing.tempoMap.back() = tp;
    } else {
      hub.timing.tempoMap.push_back(tp);
    }
  }
  if (hub.timing.tempoMap.empty()) hub.timing.tempoMap.push_back({.tick = 0, .bpm = 120.0});

  std::int32_t lengthTicks = 1;
  for (const TrackBuild& tb : builds) {
    hub::HubTrack ht;
    ht.id = static_cast<int>(hub.tracks.size());
    ht.name = "MusyX track " + std::to_string(tb.index) + " (channel " + std::to_string(tb.channel) + ")";
    ht.voiceKind = "melodic";
    std::int32_t trackEnd = 0;
    std::set<std::tuple<int, int, int>> vibratoSeen;
    for (const NoteBuild& nb : tb.notes) {
      for (const ResolvedVoice& v : nb.voices) {
        if (!v.vm) continue;
        const ArtKey key{v.macro, v.vmSample,
                         static_cast<int>(std::lround(v.vmAttack * 200.0)),
                         static_cast<int>(std::lround(v.vmDecay * 200.0)),
                         static_cast<int>(std::lround(v.vmSustain * 100.0)),
                         static_cast<int>(std::lround(v.vmRelease * 20.0)),
                         v.vmStartOffset};
        const auto found = artMap.find(key);
        if (found == artMap.end()) continue;
        hub::HubNote hn;
        hn.startTick = static_cast<std::int32_t>(nb.tick);
        hn.durationTicks = static_cast<std::int32_t>(
            v.vmHoldTicks >= 0 ? static_cast<std::uint32_t>(std::max(1, v.vmHoldTicks))
                               : std::max<std::uint32_t>(1, nb.duration));
        hn.pitch = v.vmPitch;
        // The hub's squared-velocity engine law is calibrated so that velocity^2 matches the
        // MusyX C[vol] curve (~x^2.2): store the 1.1 power of the macro's effective 16.16 volume.
        hn.velocity = std::min(1.0, std::pow(std::clamp(v.vmVolume / 8323072.0, 0.0, 1.0), 1.1) *
                                        std::sqrt(std::max(0.0, v.vmPeak)));
        ht.notes.push_back(hn);
        hub::HubProgramChange hp;
        hp.tick = hn.startTick;
        hp.program = found->second;
        hp.instrumentId = "musyx:macro:" + std::to_string(v.macro) + ":smp:" +
                          std::to_string(v.vmSample) + ":env:" + std::to_string(found->second);
        ht.programs.push_back(std::move(hp));
        if (v.vmFirst) {
          const auto vib = vibratoCache.find(v.macro);
          if (vib != vibratoCache.end() && vib->second.present && vib->second.rateHz > 0.0 &&
              vib->second.depthSemitones > 0.0) {
            if (vibratoSeen.emplace(hn.startTick, static_cast<int>(std::lround(vib->second.rateHz * 100)),
                                    static_cast<int>(std::lround(vib->second.depthSemitones * 100)))
                    .second) {
              hub::HubVibrato hv;
              hv.tick = hn.startTick;
              hv.delayTicks = 0;
              hv.rateHz = vib->second.rateHz;
              hv.depthCents = vib->second.depthSemitones * 200.0;
              hv.shape = 0;
              hv.freeRunning = false;
              ht.vibratos.push_back(hv);
            }
          }
        }
        const double tailTicks = v.vmHoldTicks >= 0 ? v.vmRelease * vmTickRateAt(nb.tick) : 0.0;
        trackEnd = std::max<std::int32_t>(
            trackEnd, hn.startTick + hn.durationTicks +
                          static_cast<std::int32_t>(std::lround(tailTicks)));
      }
    }
    std::stable_sort(ht.notes.begin(), ht.notes.end(), [](const hub::HubNote& a, const hub::HubNote& b) {
      return a.startTick < b.startTick;
    });
    std::stable_sort(ht.programs.begin(), ht.programs.end(),
                     [](const hub::HubProgramChange& a, const hub::HubProgramChange& b) {
                       return a.tick < b.tick;
                     });
    std::unordered_map<int, std::pair<int, double>> lastLevel;
    for (const ControlBuild& cb : tb.controls) {
      if (cb.kind == 1 || cb.kind == 2 || cb.kind == 3) {
        hub::HubLevelParam param = cb.kind == 1 ? hub::HubLevelParam::Volume
                                  : cb.kind == 2 ? hub::HubLevelParam::Pan
                                                 : hub::HubLevelParam::ReverbSend;
        const double value =
            cb.kind == 1 ? std::pow(std::clamp(cb.value / 127.0, 0.0, 1.0), 2.2)
            : cb.kind == 2 ? std::clamp(cb.value / 63.5 - 1.0, -1.0, 1.0)
                           : std::clamp(cb.value / 127.0, 0.0, 1.0);
        auto& prev = lastLevel[static_cast<int>(param)];
        if (prev.first == static_cast<int>(std::lround(value * 10000.0)) &&
            prev.second == value) {
          continue;
        }
        prev = {static_cast<int>(std::lround(value * 10000.0)), value};
        hub::HubControlPoint cp;
        cp.tick = static_cast<std::int32_t>(cb.tick);
        cp.param = param;
        cp.value = value;
        cp.fadeTicks = 0;
        ht.controls.push_back(cp);
        trackEnd = std::max<std::int32_t>(trackEnd, cp.tick);
      }
    }
    std::stable_sort(ht.controls.begin(), ht.controls.end(),
                     [](const hub::HubControlPoint& a, const hub::HubControlPoint& b) {
                       return a.tick < b.tick;
                     });
    ht.endTick = trackEnd;
    lengthTicks = std::max(lengthTicks, trackEnd);
    hub.tracks.push_back(std::move(ht));
  }
  hub.timing.lengthTicks = lengthTicks;
  if (song.hasLoopMarker && song.loopEnd > song.loopTick) {
    hub.timing.loop.kind = hub::HubLoopKind::Infinite;
    hub.timing.loop.startTick = static_cast<std::int32_t>(song.loopTick);
    hub.timing.loop.endTick = static_cast<std::int32_t>(song.loopEnd);
  }
  hub.fidelity.push_back({.target = "*", .family = "n64musyx", .field = "sample/envelope",
                          .support = "translated", .reason =
                              "SoundMacro VM executed per voice; each StartSample becomes its own "
                              "hub note with the VM pitch, effective volume and ADSR snapshot"});
  hub.fidelity.push_back({.target = "*", .family = "n64musyx", .field = "pitch bend",
                          .support = "dropped", .reason =
                              "region 14-bit bend lanes are measured in the MusyX effect report; "
                              "the hub pitch lane is not yet driven by them"});
  hub.fidelity.push_back({.target = "*", .family = "n64musyx", .field = "controller records",
                          .support = "approximated", .reason =
                              "the VM tracks controller records and LFO phases; CC7/CC10/CC91 and the "
                              "macro's static sine vibrato still feed typed hub lanes"});

  if (!sfx && knownReverb(static_cast<int>(sourceSongId), &fx.reverb)) {
    fx.notes.push_back("reverb: " + fx.reverb.presetName + ", " +
                       std::to_string(fx.reverb.delayMs) + " ms tap, tap gain 0x" +
                       hex2((fx.reverb.tapGainQ15 >> 8) & 0xFF) + ", 4-tap FIR");
  } else {
    fx.notes.push_back("reverb: this song is not one of the measured menu/model-viewer presets; dry aux");
  }
  fx.notes.push_back("SoundMacro VM: all 28 opcodes used by this cartridge's 330 macros are executed "
                     "per audio tick (waits, call/return, conditional jumps, key-off traps, StartSample, "
                     "ADSR/volume/pan ramps, note/vibrato, controller records, LFO setup, age/priority); "
                     "per-sample volume is represented by segment velocity and native ADSR only");

  // ---- canonical AKAO-shaped display/export model ----------------------------------------------
  auto& seq = result.sequence;
  seq.ppqn = 384;
  seq.trackBits = hub.tracks.size() >= 64 ? ~0ull : ((1ull << hub.tracks.size()) - 1ull);
  for (std::size_t ti = 0; ti < hub.tracks.size(); ++ti) {
    const hub::HubTrack& ht = hub.tracks[ti];
    codec::akao::Track tr;
    tr.offset = static_cast<std::uint32_t>(ti);
    struct Item {
      std::int32_t tick = 0;
      int order = 0;
      codec::akao::Event event;
    };
    std::vector<Item> items;
    for (std::size_t i = 0; i < ht.notes.size() && i < ht.programs.size(); ++i) {
      const auto& hn = ht.notes[i];
      const auto& hp = ht.programs[i];
      codec::akao::Event pe;
      pe.opcode = 0xA1;
      pe.operandBytes = 1;
      pe.raw[0] = static_cast<std::uint8_t>(std::clamp(hp.program, 0, 255));
      pe.category = codec::akao::Category::Control;
      pe.mnemonic = "ProgramChange";
      pe.tick = hp.tick;
      pe.operand = hp.program;
      items.push_back({hp.tick, 0, pe});
      codec::akao::Event ne;
      ne.opcode = 0x80;
      ne.category = codec::akao::Category::Note;
      ne.mnemonic = "Note";
      ne.tick = hn.startTick;
      ne.deltaTime = hn.durationTicks;
      ne.duration = hn.durationTicks;
      ne.key = static_cast<int>(std::lround(hn.pitch));
      ne.operand = ne.key;
      ne.velocity = std::clamp(static_cast<int>(std::lround(hn.velocity * 127.0)), 1, 127);
      items.push_back({hn.startTick, 1, ne});
    }
    for (const auto& cp : ht.controls) {
      codec::akao::Event ce;
      ce.category = codec::akao::Category::Control;
      ce.tick = cp.tick;
      ce.operandBytes = 1;
      if (cp.param == hub::HubLevelParam::Volume) {
        ce.opcode = 0xA3;
        ce.mnemonic = "Volume";
        ce.raw[0] = static_cast<std::uint8_t>(std::clamp(static_cast<int>(std::lround(cp.value * 127.0)), 0, 127));
      } else if (cp.param == hub::HubLevelParam::Pan) {
        ce.opcode = 0xAA;
        ce.mnemonic = "Pan";
        ce.raw[0] = static_cast<std::uint8_t>(std::clamp(static_cast<int>(std::lround((cp.value + 1.0) * 63.5)), 0, 127));
      } else if (cp.param == hub::HubLevelParam::ReverbSend) {
        // The canonical rack vocabulary draws Reverb as the per-track send switch (0xC2 on / 0xC3
        // off). It also needs the depth event so the row is marked as used:
        // 0xEA carries the 16-bit depth on the 0..10240 scale the projection uses.
        const int depth = static_cast<int>(std::lround(std::clamp(cp.value, 0.0, 1.0) * 10240.0));
        codec::akao::Event de;
        de.category = codec::akao::Category::Control;
        de.tick = cp.tick;
        de.opcode = 0xEA;
        de.mnemonic = "ReverbDepth";
        de.operandBytes = 2;
        de.raw[0] = static_cast<std::uint8_t>(depth & 0xFF);
        de.raw[1] = static_cast<std::uint8_t>((depth >> 8) & 0xFF);
        de.operand = depth;
        items.push_back({cp.tick, 2, de});
        ce.opcode = cp.value > 0.0 ? 0xC2 : 0xC3;
        ce.mnemonic = cp.value > 0.0 ? "ReverbOn" : "ReverbOff";
        ce.operandBytes = 0;
        ce.raw[0] = 0;
      } else {
        continue;
      }
      ce.operand = ce.raw[0];
      items.push_back({cp.tick, 2, ce});
    }
    for (const auto& hv : ht.vibratos) {
      // Canonical vibrato arm/depth events give the Effect Rack a real Vibrato tab and editable
      // lane. For the n64musyx source the projection reads these two operands back as hundredths
      // of a Hz and a depth code (1 code = 1 cent), rather than an AKAO table index.
      const int rate100 = std::clamp(static_cast<int>(std::lround(hv.rateHz * 100.0)), 0, 65535);
      codec::akao::Event ve;
      ve.category = codec::akao::Category::Control;
      ve.opcode = 0xB4;
      ve.mnemonic = "VibratoOn";
      ve.operandBytes = 3;
      ve.tick = hv.tick;
      ve.raw[0] = static_cast<std::uint8_t>(std::clamp(hv.delayTicks, 0, 255));
      ve.raw[1] = static_cast<std::uint8_t>(rate100 & 0xFF);
      ve.raw[2] = static_cast<std::uint8_t>((rate100 >> 8) & 0xFF);
      ve.operand = rate100;
      items.push_back({hv.tick, 3, ve});
      codec::akao::Event vd;
      vd.category = codec::akao::Category::Control;
      vd.opcode = 0xB5;
      vd.mnemonic = "VibratoDepth";
      vd.operandBytes = 1;
      vd.tick = hv.tick;
      vd.raw[0] = static_cast<std::uint8_t>(
          std::clamp(static_cast<int>(std::lround(hv.depthCents)), 0, 127));
      vd.operand = vd.raw[0];
      items.push_back({hv.tick, 3, vd});
    }
    std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
      if (a.tick != b.tick) return a.tick < b.tick;
      return a.order < b.order;
    });
    for (std::size_t i = 0; i < items.size(); ++i) {
      items[i].event.offset = static_cast<std::uint32_t>(i);
      tr.events.push_back(std::move(items[i].event));
    }
    tr.endTick = ht.endTick;
    tr.reachedEnd = true;
    seq.tracks.push_back(std::move(tr));
  }
  if (seq.tracks.empty() && !builds.empty()) {
    seq.tracks.emplace_back();
    seq.tracks.front().reachedEnd = true;
  }
  seq.length = static_cast<std::uint32_t>(std::min<std::uint64_t>(seq.tracks.size() * 64ull + 16ull, 0xFFFFFFFFull));
  seq.size = 0;  // this is a synthesized canonical model, not a byte-backed AKAO stream

  result.bankLabel += " (" + std::to_string(scannedMacros.size()) + " used SoundMacros)";
  result.songName = songName;
  result.n64NativeBank = native;
  result.n64NotePoolSize = 32;
  result.n64VelocitySquared = true;
  result.hubProjectionProvided = true;
  result.hubProjectionAttempted = true;
  result.hubReport.push_back("MusyX hub: " + std::to_string(hub.tracks.size()) + " track(s), " +
                             std::to_string(hub.instruments.size()) + " instrument(s), " +
                             std::to_string(hub.samples.size()) + " decoded native sample row(s)");
  result.report.push_back("MusyX: " + songName + " — " + std::to_string(hub.tracks.size()) +
                          " track(s), " + std::to_string(scannedMacros.size()) + " SoundMacro(s)");
  result.report.push_back("MusyX: " + std::to_string(fx.lfos.size()) + " LFO measure(s), " +
                          std::to_string(fx.vibratoOps) + " sine vibrato, " +
                          std::to_string(fx.pitchRampOps) + " sawtooth pitch ramp, " +
                          std::to_string(fx.controllerSineOps) + " controller sine, " +
                          std::to_string(fx.modWheelEvents) + " mod-wheel updates");
  result.report.push_back("MusyX: " + std::to_string(fx.bendEvents) + " bend delta(s); bend lanes are "
                          "reported as a named approximation and are not replayed in the hub yet");
  result.report.push_back("MusyX: SoundMacro VM executed per voice tick; " + std::to_string(vmSegments) +
                          " sample segment(s) from " + std::to_string(vmInputVoices) + " voice(s); " +
                          std::to_string(vmExtraVoices) + " voice(s) change StartSample");
  result.musyxFx = std::make_shared<MusyxEffects>(std::move(fx));
  if (effectsOut != nullptr) *effectsOut = *result.musyxFx;
  return {.value = std::move(result), .error = {}};
}

}  // namespace akseq::codec::n64
