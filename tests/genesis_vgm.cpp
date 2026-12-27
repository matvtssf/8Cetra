#include "akseq/codec/genesis/tfi.h"
#include "akseq/codec/genesis/vgm.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
  if (ok) return;
  ++failures;
  std::cerr << "FAIL: " << what << "\n";
}

std::vector<std::uint8_t> bytesFromFile(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(input),
                                   std::istreambuf_iterator<char>());
}

void putLe32(std::vector<std::uint8_t>& out, std::size_t at, std::uint32_t value) {
  out[at] = static_cast<std::uint8_t>(value);
  out[at + 1] = static_cast<std::uint8_t>(value >> 8);
  out[at + 2] = static_cast<std::uint8_t>(value >> 16);
  out[at + 3] = static_cast<std::uint8_t>(value >> 24);
}

std::vector<std::uint8_t> makeMinimalVgm() {
  std::vector<std::uint8_t> out(0x40, 0);
  out[0] = 'V'; out[1] = 'g'; out[2] = 'm'; out[3] = ' ';
  putLe32(out, 0x08, 0x150);
  putLe32(out, 0x0C, 3579545);
  putLe32(out, 0x18, 736);
  putLe32(out, 0x2C, 7670454);
  putLe32(out, 0x34, 0x0C);
  // 0x52 0x28 0xF0 (key-on ch0, all operators), 0x50 0x9F (PSG ch0 silence),
  // wait 735 samples, then end.
  out.push_back(0x52); out.push_back(0x28); out.push_back(0xF0);
  out.push_back(0x50); out.push_back(0x9F);
  out.push_back(0x61); out.push_back(0xDF); out.push_back(0x02);
  out.push_back(0x66);
  putLe32(out, 0x04, static_cast<std::uint32_t>(out.size() - 4));
  return out;
}

void testTfi() {
  std::vector<std::uint8_t> raw(42, 0);
  raw[0] = 5;  // algorithm
  raw[1] = 3;  // feedback
  // TFI operator 0 (S1): mul, detune(-2 -> 1), tl, ks, ar, dr, sr, rr, sl, ssgeg
  const std::uint8_t op[10] = {4, 1, 12, 2, 31, 7, 19, 8, 4, 0};
  for (std::size_t i = 0; i < 10; ++i) raw[2 + i] = op[i];
  raw[2 + 10 + 0] = 7;   // TFI slot 1 = S3
  raw[2 + 20 + 0] = 9;   // TFI slot 2 = S2
  std::string error;
  auto patch = akseq::codec::genesis::parseTfi(raw, &error);
  check(patch.has_value(), "TFI parses: " + error);
  if (patch.has_value()) {
    check(patch->algorithm == 5 && patch->feedback == 3, "TFI algorithm/feedback");
    check(patch->operators[0].mul == 4 && patch->operators[0].detune == 6,
          "TFI S1 maps to logical operator 0 with YM detune code 6");
    check(patch->operators[2].mul == 7 && patch->operators[1].mul == 9,
          "TFI S3/S2 map to logical operators 2/1");
    auto written = akseq::codec::genesis::writeTfi(*patch);
    check(std::equal(written.begin(), written.end(), raw.begin()), "TFI round trip is byte exact");
  }
  auto shortPatch = akseq::codec::genesis::parseTfi(std::vector<std::uint8_t>(41, 0), &error);
  check(!shortPatch.has_value() && !error.empty(), "TFI refuses a short file");
}

void testMinimalVgm() {
  const auto bytes = makeMinimalVgm();
  std::string error;
  auto parsed = akseq::codec::genesis::parseVgm(bytes, &error);
  check(parsed.has_value(), "minimal VGM parses: " + error);
  if (!parsed.has_value()) return;
  check(parsed->header.totalSamples == 736, "VGM total samples comes from the header");
  check(parsed->writes.size() == 2, "VGM flattened two chip writes");
  if (parsed->writes.size() == 2) {
    check(parsed->writes[0].kind == akseq::codec::genesis::VgmWriteKind::Ym2612 &&
              parsed->writes[0].reg == 0x28 && parsed->writes[0].value == 0xF0,
          "VGM YM2612 write keeps port/register/value");
    check(parsed->writes[1].kind == akseq::codec::genesis::VgmWriteKind::Sn76489 &&
              parsed->writes[1].value == 0x9F,
          "VGM PSG write keeps its byte");
  }
  auto corrupt = bytes;
  corrupt[0] = 'X';
  check(!akseq::codec::genesis::parseVgm(corrupt, &error).has_value() && !error.empty(),
        "VGM refuses a wrong magic");
}

void testFixtures() {
  namespace fs = std::filesystem;
  const fs::path root = AKSEQ_SONIC_DIR;
  if (!fs::exists(root)) {
    std::cout << "SKIP (genesis fixtures absent): " << root << "\n";
    return;
  }
  struct Case {
    const char* path;
    std::uint8_t baseBlockType;  // 0 none, 2 RF5C164, 3 PWM
    bool ym;
  };
  const Case cases[] = {
      {"s1/02 Green Hill Zone.vgz", 0, true},
      {"s2/01 Title.vgz", 0, true},
      {"kc/03 - Door Into Summer.vgz", 3, true},
      {"scd/01 Palmtree Panic 'P' Mix.vgz", 2, false},
  };
  for (const Case& item : cases) {
    std::string error;
    const fs::path path = root / item.path;
    auto parsed = akseq::codec::genesis::parseVgm(bytesFromFile(path), &error);
    if (!parsed.has_value()) {
      check(false, std::string("fixture ") + item.path + " parses: " + error);
      continue;
    }
    const bool hasYm = std::any_of(parsed->writes.begin(), parsed->writes.end(), [](const auto& w) {
      return w.kind == akseq::codec::genesis::VgmWriteKind::Ym2612;
    });
    const bool hasPsg = std::any_of(parsed->writes.begin(), parsed->writes.end(), [](const auto& w) {
      return w.kind == akseq::codec::genesis::VgmWriteKind::Sn76489;
    });
    check(hasYm == item.ym, std::string(item.path) + " YM2612 presence");
    if (item.ym) check(hasPsg, std::string(item.path) + " PSG presence");
    if (item.baseBlockType != 0) {
      bool hasBlock = false;
      for (const auto& block : parsed->blocks) hasBlock = hasBlock || block.type == item.baseBlockType;
      check(hasBlock, std::string(item.path) + " data block type");
    }
    std::cout << item.path << ": writes=" << parsed->writes.size()
              << " streamCommands=" << parsed->streamCommands.size()
              << " blocks=" << parsed->blocks.size()
              << " samples=" << parsed->header.totalSamples << "\n";
    if (item.baseBlockType == 2) {
      int shown = 0;
      for (const auto& write : parsed->writes) {
        if (write.kind != akseq::codec::genesis::VgmWriteKind::Rf5c164Memory) continue;
        std::cout << "  rf5c mem @" << write.address << " n=" << write.bytes.size()
                  << " first=" << static_cast<int>(write.bytes.empty() ? 0 : write.bytes[0]) << "\n";
        if (++shown >= 3) break;
      }
    }
  }
}

}  // namespace

int main() {
  testTfi();
  testMinimalVgm();
  testFixtures();
  if (failures != 0) {
    std::cerr << failures << " genesis VGM/TFI check(s) failed\n";
    return 1;
  }
  std::cout << "genesis_vgm: all checks passed\n";
  return 0;
}
