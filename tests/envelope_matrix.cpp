#include "akseq/hub/envelope_matrix.h"

#include "akseq/codec/nds/nds_envelope.h"
#include "akseq/codec/snes/snes_conversion_table.h"
#include "akseq/play/psx_envelope_law.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <string>

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const char* label) {
  ++g_checks;
  if (!condition) {
    ++g_failures;
    std::fprintf(stderr, "FAIL: %s\n", label);
  }
}

}  // namespace

int main() {
  using namespace akseq::hub;

  // 1. Driver classification checks (ordering edge cases: ff4ds vs ff4, mm9 vs mm).
  check(envelopeSystemForDriver("ff4") == EnvelopeHardwareSystem::Ff4Gain, "ff4 maps to Ff4Gain");
  check(envelopeSystemForDriver("ff4ds") == EnvelopeHardwareSystem::NdsNitroAdsr,
        "ff4ds maps to NdsNitroAdsr (not Ff4Gain)");
  check(envelopeSystemForDriver("ff5") == EnvelopeHardwareSystem::SnesSdspAdsr, "ff5 maps to SnesSdspAdsr");
  check(envelopeSystemForDriver("ff6") == EnvelopeHardwareSystem::SnesSdspAdsr, "ff6 maps to SnesSdspAdsr");
  check(envelopeSystemForDriver("lufia2") == EnvelopeHardwareSystem::SnesSdspAdsr,
        "lufia2 maps to SnesSdspAdsr");
  check(envelopeSystemForDriver("ff7") == EnvelopeHardwareSystem::PsxSpuAdsr, "ff7 maps to PsxSpuAdsr");
  check(envelopeSystemForDriver("nds") == EnvelopeHardwareSystem::NdsNitroAdsr, "nds maps to NdsNitroAdsr");
  check(envelopeSystemForDriver("wiishop") == EnvelopeHardwareSystem::GcWiiJaudio,
        "wiishop maps to GcWiiJaudio");
  check(envelopeSystemForDriver("mm9") == EnvelopeHardwareSystem::GcWiiJaudio, "mm9 maps to GcWiiJaudio");
  check(envelopeSystemForDriver("mm") == EnvelopeHardwareSystem::N64Adsr, "mm (Majora) maps to N64Adsr");
  check(envelopeSystemForDriver("n64") == EnvelopeHardwareSystem::N64Adsr, "n64 maps to N64Adsr");

  // 2. FF4 GAIN <-> Hub <-> PSX round-trip & conversion_table alignment.
  {
    const HubAdsrLane gain17 = hubEnvelopeFromFf4Gain(17);
    check(gain17.attackSeconds == 0.0, "FF4 GAIN has zero attack stage");
    check(gain17.sustainLevel == 1.0, "FF4 GAIN hold floor starts at 1.0");
    check(gain17.sustainDecaySeconds > 2.4 && gain17.sustainDecaySeconds < 2.9,
          "FF4 GAIN 17 -60 dB decay-to-silence matches chip::snes::gainDecayToSilenceMs (2.65 s)");

    const Ff4GainResult rtGain = ff4GainFromHubEnvelope(gain17);
    check(rtGain.gainRate == 17, "FF4 GAIN 17 round-trips back to GAIN 17");

    const std::array<std::uint8_t, 8> psx17 = psxAdsrFromHubEnvelope(gain17);
    check(psx17[6] == akseq::codec::snes::kPsxSustainModeExponentialDecrease,
          "FF4 GAIN 17 maps to PSX exponential decrease sustain mode");
    const unsigned tableSr = akseq::codec::snes::psxSustainRateForGainRate(17);
    check(std::abs(static_cast<int>(psx17[3]) - static_cast<int>(tableSr)) <= 2,
          "FF4 GAIN 17 PSX SR agrees closely with snes_conversion_table anchor");
  }

  // 3. PSX <-> Hub exact measurement & round-trip (sustained + hold).
  {
    const std::array<std::uint8_t, 8> psxIn = {57, 3, 5, 0x7F, 7, 4, 0, 4};
    const HubAdsrLane lane = hubEnvelopeFromPsxAdsr(psxIn);
    const akseq::play::PsxEnvelopeTimes rawTimes = akseq::play::measurePsxEnvelope(psxIn);
    check(std::abs(lane.attackSeconds - rawTimes.attackSeconds) < 1e-9,
          "hubEnvelopeFromPsxAdsr preserves exact attackSeconds");
    check(std::abs(lane.decaySeconds - rawTimes.decaySeconds) < 1e-9,
          "hubEnvelopeFromPsxAdsr preserves exact decaySeconds");
    check(std::abs(lane.sustainLevel - rawTimes.sustainLevel) < 1e-9,
          "hubEnvelopeFromPsxAdsr preserves exact sustainLevel");
    check(std::abs(lane.releaseSeconds - rawTimes.releaseSeconds) < 1e-9,
          "hubEnvelopeFromPsxAdsr preserves exact releaseSeconds");
    const std::array<std::uint8_t, 8> psxOut = psxAdsrFromHubEnvelope(lane);
    check(psxOut[1] == psxIn[1] && psxOut[2] == psxIn[2] && psxOut[4] == psxIn[4],
          "psxAdsrFromHubEnvelope round-trips DR/SL/RR");
  }

  // 4. SNES S-DSP ADSR <-> Hub round-trip & KOFF release constraint.
  {
    const SdspAdsrParams snesIn{12, 4, 3, 18};
    const HubAdsrLane snesLane = hubEnvelopeFromSdspAdsr(snesIn);
    check(std::abs(snesLane.sustainLevel - 0.5) < 1e-9, "S-DSP SL=3 corresponds to 4/8 = 0.5");
    check(std::abs(snesLane.releaseSeconds - 0.008) < 1e-6, "S-DSP KOFF release is 8 ms");
    const SdspAdsrParams snesOut = sdspAdsrFromHubEnvelope(snesLane);
    check(snesOut.ar == snesIn.ar && snesOut.dr == snesIn.dr &&
              snesOut.sl == snesIn.sl && snesOut.sr == snesIn.sr,
          "SNES S-DSP ADSR round-trips identically through HubAdsrLane");

    std::string note;
    HubAdsrLane longRel = snesLane;
    longRel.releaseSeconds = 0.75;
    const HubAdsrLane qSnes = quantizeHubEnvelopeForTarget(longRel, "ff6", &note);
    check(std::abs(qSnes.releaseSeconds - 0.008) < 1e-6 && !note.empty(),
          "quantizeHubEnvelopeForTarget to ff6 enforces 8 ms KOFF and emits explanatory note");
  }

  // 5. NDS Nitro <-> Hub square sustain law & decay/release agreement.
  {
    const NdsAdsrParams ndsIn{96, 85, 90, 110};
    const HubAdsrLane ndsLane = hubEnvelopeFromNdsAdsr(ndsIn);
    const double expectedSus = std::pow(90.0 / 127.0, 2.0);
    check(std::abs(ndsLane.sustainLevel - expectedSus) < 1e-9,
          "NDS sustain level uses exact Nitro (s/127)^2 square amplitude law");
    const NdsAdsrParams ndsOut = ndsAdsrFromHubEnvelope(ndsLane);
    check(std::abs(static_cast<int>(ndsOut.sustain) - 90) <= 1, "NDS sustain round-trips");
    check(std::abs(static_cast<int>(ndsOut.attack) - 96) <= 1, "NDS attack round-trips");
    check(std::abs(static_cast<int>(ndsOut.release) - 110) <= 1, "NDS release round-trips");
  }

  // 6. Wii RBNK measured tuple & non-127 approximation.
  {
    bool approx = true;
    const HubAdsrLane exactWii = hubEnvelopeFromWiiRbnkAdsr({127, 127, 127, 120, 0}, &approx);
    check(!approx, "Wii RBNK 127/127/127/120/0 uses measured exact table");
    check(std::abs(exactWii.releaseSeconds - 0.0453) < 1e-6, "Wii RBNK rel=120 is 45.3 ms");

    bool approx2 = false;
    const HubAdsrLane approxWii = hubEnvelopeFromWiiRbnkAdsr({100, 90, 80, 112, 0}, &approx2);
    check(approx2 && approxWii.attackSeconds > 0.005 && approxWii.sustainLevel < 0.6,
          "Wii RBNK non-127 tuple falls back through Nitro-lineage matrix with approx flag");

    const std::string summary = projectEnvelopeMatrixSummary(exactWii);
    check(summary.find("FF4[") != std::string::npos && summary.find("WII[") != std::string::npos,
          "projectEnvelopeMatrixSummary emits complete multi-system row");
  }

  std::printf("envelope_matrix checks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
