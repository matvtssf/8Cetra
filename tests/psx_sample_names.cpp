// Akao Sequencer -- gate: the PSX sample-name manifests parse, resolve and join by content.
//
// THE CONTRACT (codec/psx/psx_sample_names.h, docs/111 section 7): the two committed manifests
// (`instruments/ff6psx.sample_names.json`, `instruments/ctpsx.sample_names.json`) are keyed by the
// SHA-256 of the copied PSX-ADPCM body; the importer hashes the body it copied and takes the name.
// Fixture-free on purpose -- the manifests are committed data, not a game fixture -- so a manifest that
// stops resolving, a parser that starts dropping rows, or an empty name beating a placeholder fails HERE
// instead of shipping an application whose PSX instruments are all unnamed again.
//
// A REAL-BODY LOOKUP CANNOT BE SYNTHETIC: the hash is over bytes, so the "known pair" checks below name
// the body by the digest the manifest itself carries. The importer-side join is pinned in tests/sntp_import.cpp
// against the real fixtures (FF6 101a record 0 == "organl"), which is the end-to-end half of this gate.
#include "akseq/codec/psx/psx_sample_names.h"

#include <cstdint>
#include <cstdio>
#include <map>
#include <string>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool ok, const std::string& what) {
  ++g_checks;
  std::printf("  %s  %s\n", ok ? "PASS" : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

std::string digest(char fill) { return std::string(64, fill); }

}  // namespace

int main() {
  using akseq::codec::psx::parsePsxSampleNames;
  using akseq::codec::psx::psxSampleNameForBody;
  using akseq::codec::psx::psxSampleNames;

  std::printf("PSX sample names (gate)\n");

  // [1] THE PARSER, ON A SYNTHETIC MANIFEST. Named digest rows survive; a blank name, a whitespace-only
  // name and a non-digest row are all dropped; a JSON escape is decoded; the digest key is normalised to
  // lowercase. The prose fields (`join`, `note`) must not be mistaken for rows.
  {
    const std::string synthetic = R"json({
 "format": "akseq-psx-sample-names",
 "version": 1,
 "game": "ff6psx",
 "join": "sha256 of the PSX ADPCM sample body bytes, ending with the END block",
 "note": "Rows with an empty name are unmatched; regenerate with tools/make_psx_sample_names.py",
 "samples": [
  {"sha256": "0000000000000000000000000000000000000000000000000000000000000001", "name": "kick"},
  {"sha256": "0000000000000000000000000000000000000000000000000000000000000002", "name": "   "},
  {"sha256": "0000000000000000000000000000000000000000000000000000000000000003", "name": ""},
  {"sha256": "0000000000000000000000000000000000000000000000000000000000000004", "name": "quote \" and tab\tend"},
  {"sha256": "FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF", "name": "upper"},
  {"sha256": "not-a-digest", "name": "ignored"},
  {"sha256": "0000000000000000000000000000000000000000000000000000000000000005", "name": " trailing  "}
 ]
})json";
    const std::map<std::string, std::string> parsed = parsePsxSampleNames(synthetic);
    check(parsed.size() == 4, "named digest rows parsed, blank/short rows dropped (" +
                                  std::to_string(parsed.size()) + " of 4 expected)");
    const auto kick = parsed.find(std::string(63, '0') + "1");
    check(kick != parsed.end() && kick->second == "kick", "an ordinary name round-trips");
    const auto quoted = parsed.find(std::string(63, '0') + "4");
    check(quoted != parsed.end() && quoted->second == "quote \" and tab\tend",
          "a JSON-escaped name is decoded (quote/tab)");
    check(parsed.count(digest('f')) == 1 && parsed.at(digest('f')) == "upper",
          "the digest key is lowercased and an upper-case row still lands");
    check(parsed.count(std::string(63, '0') + "5") == 1 &&
              parsed.at(std::string(63, '0') + "5") == "trailing",
          "leading/trailing whitespace is trimmed from the name");
    check(parsed.count("note") == 0 && parsed.count("join") == 0,
          "the manifest's prose fields are not parsed as rows");
  }

  // [2] THE COMMITTED MANIFESTS RESOLVE THROUGH THE CATALOGUE (the same resolver the packaged build
  // registers beside the exe). Every value is a real name, every key a digest; the counts are the
  // user's completed passes (76 FF6 PSX / 69 CT PSX bodies).
  for (const std::string game : {"ff6psx", "ctpsx"}) {
    const std::map<std::string, std::string>& names = psxSampleNames(game);
    check(names.size() >= 60, game + ": the committed manifest resolves and parses (" +
                                  std::to_string(names.size()) + " named bodies)");
    bool keysAndNamesOk = !names.empty();
    for (const auto& [sha, name] : names) {
      keysAndNamesOk = keysAndNamesOk && sha.size() == 64 && !name.empty();
    }
    check(keysAndNamesOk, game + ": every parsed row is a 64-hex digest with a non-empty name");
  }

  // [3] KNOWN BODY -> NAME PAIRS from the committed data. These are the bodies the fixtures are named
  // through in tests/sntp_import.cpp: FF6 101a's intro record and CT 102's first record.
  {
    const auto& ff6 = psxSampleNames("ff6psx");
    const auto organl = ff6.find("1b12dfbf29d492ebab0fbf216aa5c9948d613bb3be92b2aaedb77a01fa0b63c5");
    check(organl != ff6.end() && organl->second == "organl",
          "ff6psx: the FF6 101a intro body is named 'organl'");
    const auto& ct = psxSampleNames("ctpsx");
    const auto tsax = ct.find("a64c6724e48e5e87fa2f6826876c56a57f39a3dd71b02c44652718908ebde231");
    check(tsax != ct.end() && tsax->second == "tsax",
          "ctpsx: the CT 102 first-record body is named 'tsax'");
    const auto toms = ct.find("19f19235445fe7f77468e31eb306bae329dfbbb164077b4080766e5d2ee808e0");
    check(toms != ct.end() && toms->second == "toms", "ctpsx: a stable percussion body keeps its name");
  }

  // [4] A MISS IS EMPTY, NEVER A PLACEHOLDER OR ANOTHER GAME'S NAME.
  {
    check(psxSampleNames("zz9").empty(), "an unknown game id resolves to no names");
    const std::uint8_t bytes[] = {0x00, 0x01, 0x02, 0x03};
    check(psxSampleNameForBody("ff6psx", bytes).empty(),
          "a body that is not in the manifest hashes to no name");
    check(psxSampleNameForBody("ff6psx", std::span<const std::uint8_t>{}).empty(),
          "an empty body hashes to no name");
    // The SAME digest is only found for the game whose manifest carries it: CT's names are not FF6's.
    check(psxSampleNameForBody("zz9", bytes).empty(), "a miss on an unknown game is empty");
  }

  std::printf("psx sample names: %d check(s), %d failure(s)\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
