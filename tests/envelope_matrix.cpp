#include "akseq/hub/articulation_envelope.h"
#include "akseq/hub/envelope_matrix.h"

#include "akseq/chip/ym2612_eg.h"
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
  check(envelopeSystemForDriver("konamisnes") == EnvelopeHardwareSystem::SnesSdspAdsr,
        "konamisnes maps to SnesSdspAdsr");
  check(envelopeSystemForDriver("capcomsnes") == EnvelopeHardwareSystem::SnesSdspAdsr,
        "capcomsnes maps to SnesSdspAdsr");
  {
    const HubAdsrLane sr19 = envelopeLaneFromSdspRegisters(0x8F, 0xF3);
    const double expect19 = akseq::chip::snes::gainDecayToSilenceMs(19) / 1000.0;
    check(std::abs(sr19.sustainDecaySeconds - expect19) < 1e-3,
          "envelopeLaneFromSdspRegisters(8F,F3) matches -60 dB SR=19 law (~1.768 s)");
    const HubAdsrLane sr2 = envelopeLaneFromSdspRegisters(0x8F, 0x02);
    const double expect2 = akseq::chip::snes::gainDecayToSilenceMs(2) / 1000.0;
    check(std::abs(sr2.sustainDecaySeconds - expect2) < 1e-2,
          "envelopeLaneFromSdspRegisters(8F,02) matches -60 dB SR=2 law (~84.88 s)");
    const HubAdsrLane linInc = envelopeLaneFromSdspGain(0xD2);
    check(linInc.attackSeconds > 0.05 && linInc.sustainDecaySeconds == 0.0,
          "envelopeLaneFromSdspGain(0xD2) decodes linear-increase attack with no decay");
  }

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
    check(summary.find("FF4[") != std::string::npos && summary.find("WII[") != std::string::npos &&
              summary.find("N64[") != std::string::npos,
          "projectEnvelopeMatrixSummary emits complete multi-system row");
  }

  // 7. N64 (Zelda64/OoT RDRAM 0x1A7940 & SM64 240 Hz) release table, linear law, and round-trip.
  {
    check(!std::isfinite(n64OotDecayIndexReleaseSeconds(0)), "OoT decayIndex 0 holds indefinitely");
    check(std::abs(n64OotDecayIndexReleaseSeconds(1) - 22.0) < 1e-6, "OoT decayIndex 1 = 22.0 s");
    check(std::abs(n64OotDecayIndexReleaseSeconds(15) - 8.0) < 1e-6, "OoT decayIndex 15 = 8.0 s");
    check(std::abs(n64OotDecayIndexReleaseSeconds(16) - (508.0 / 60.0)) < 1e-6,
          "OoT decayIndex 16 = 8.4667 s");
    check(std::abs(n64OotDecayIndexReleaseSeconds(127) - (64.0 / 60.0)) < 1e-6,
          "OoT decayIndex 127 = 1.0667 s");
    check(std::abs(n64OotDecayIndexReleaseSeconds(128) - 2.05) < 1e-6, "OoT decayIndex 128 = 2.05 s");
    check(std::abs(n64OotDecayIndexReleaseSeconds(211) - (40.0 / 60.0)) < 1e-6,
          "OoT decayIndex 211 = 0.6667 s");
    check(std::abs(n64OotDecayIndexReleaseSeconds(235) - (16.0 / 60.0)) < 1e-6,
          "OoT decayIndex 235 = 0.2667 s");
    check(std::abs(n64OotDecayIndexReleaseSeconds(239) - 0.20) < 1e-6, "OoT decayIndex 239 = 0.20 s");
    check(std::abs(n64OotDecayIndexReleaseSeconds(250) - (1.0 / 60.0)) < 1e-6,
          "OoT decayIndex 250 = 16.67 ms");
    // Pin RDRAM 0x1A7940 tail 251..255 ordering (regression guard against inverted kTail[255 - idx]).
    const double t251 = n64OotDecayIndexReleaseSeconds(251);
    const double t252 = n64OotDecayIndexReleaseSeconds(252);
    const double t253 = n64OotDecayIndexReleaseSeconds(253);
    const double t254 = n64OotDecayIndexReleaseSeconds(254);
    const double t255 = n64OotDecayIndexReleaseSeconds(255);
    check(std::abs(t251 - (0.75 / 60.0)) < 1e-6, "OoT decayIndex 251 = 12.50 ms");
    check(std::abs(t252 - (0.66 / 60.0)) < 1e-6, "OoT decayIndex 252 = 11.00 ms");
    check(std::abs(t253 - (0.50 / 60.0)) < 1e-6, "OoT decayIndex 253 = 8.33 ms");
    check(std::abs(t254 - (0.33 / 60.0)) < 1e-6, "OoT decayIndex 254 = 5.50 ms");
    check(std::abs(t255 - (0.25 / 60.0)) < 1e-6, "OoT decayIndex 255 = 4.17 ms");
    check(t251 > t252 && t252 > t253 && t253 > t254 && t254 > t255,
          "OoT tail 251..255 decreases monotonically (251 slowest, 255 fastest)");

    // SM64 releaseRate * 24 @ 240 Hz
    check(!std::isfinite(n64Sm64ReleaseRateSeconds(0)), "SM64 releaseRate 0 holds indefinitely");
    check(std::abs(n64Sm64ReleaseRateSeconds(255) - (6.0 / 240.0)) < 1e-6,
          "SM64 releaseRate 255 = 6 ticks (25.0 ms)");

    const N64AdsrParams ootIn{N64EnvelopeAbi::Zelda64, 12, 48, 16384, 235};
    const HubAdsrLane ootLane = hubEnvelopeFromN64Adsr(ootIn);
    check(ootLane.linearRelease, "hubEnvelopeFromN64Adsr sets linearRelease = true");
    check(std::abs(ootLane.releaseSeconds - n64OotDecayIndexReleaseSeconds(235, ootLane.sustainLevel)) < 1e-6,
          "OoT linear release preserves sustain-scaled duration");
    const N64AdsrParams ootOut = n64AdsrFromHubEnvelope(ootLane, N64EnvelopeAbi::Zelda64);
    check(ootOut.attackTicks240 == ootIn.attackTicks240 && ootOut.decayTicks240 == ootIn.decayTicks240 &&
              ootOut.sustainLevel15 == ootIn.sustainLevel15 && ootOut.releaseParam == ootIn.releaseParam,
          "Zelda64 N64AdsrParams round-trips identically through HubAdsrLane");

    const N64AdsrParams smIn{N64EnvelopeAbi::Sm64, 4, 240, 24000, 20};
    const HubAdsrLane smLane = hubEnvelopeFromN64Adsr(smIn);
    const N64AdsrParams smOut = n64AdsrFromHubEnvelope(smLane, N64EnvelopeAbi::Sm64);
    check(smOut.attackTicks240 == smIn.attackTicks240 && smOut.decayTicks240 == smIn.decayTicks240 &&
              smOut.sustainLevel15 == smIn.sustainLevel15 && smOut.releaseParam == smIn.releaseParam,
          "SM64 N64AdsrParams round-trips identically through HubAdsrLane");
    // Coarse fast SM64 rates share a 240 Hz ceiling tick bucket; verify physical duration matches identically.
    const HubAdsrLane smFastLane = hubEnvelopeFromN64Adsr({N64EnvelopeAbi::Sm64, 4, 240, 24000, 180});
    const N64AdsrParams smFastOut = n64AdsrFromHubEnvelope(smFastLane, N64EnvelopeAbi::Sm64);
    check(std::abs(n64Sm64ReleaseRateSeconds(smFastOut.releaseParam, smFastLane.sustainLevel) -
                   smFastLane.releaseSeconds) < 1e-6,
          "SM64 coarse fast releaseRate preserves exact 240 Hz release duration on round-trip");

    const HubAdsrLane qOot = quantizeHubEnvelopeForTarget(ootLane, "oot");
    check(qOot.linearRelease, "quantizeHubEnvelopeForTarget for oot sets linearRelease = true");
    check(std::abs(qOot.releaseSeconds - ootLane.releaseSeconds) < 1e-6,
          "quantizeHubEnvelopeForTarget for oot preserves exact quantized release time");
  }

  // 8. Full output-driver classification + AKAO target ADSR spec (modes & release law).
  {
    check(envelopeSystemForDriver("ff3ds") == EnvelopeHardwareSystem::NdsNitroAdsr,
          "ff3ds maps to NdsNitroAdsr");
    check(envelopeSystemForDriver("ctds") == EnvelopeHardwareSystem::NdsNitroAdsr,
          "ctds maps to NdsNitroAdsr (not SnesSdspAdsr)");
    check(envelopeSystemForDriver("ff5psx") == EnvelopeHardwareSystem::PsxSpuAdsr,
          "ff5psx maps to PsxSpuAdsr (not SnesSdspAdsr)");
    check(envelopeSystemForDriver("ff6psx") == EnvelopeHardwareSystem::PsxSpuAdsr,
          "ff6psx maps to PsxSpuAdsr (not SnesSdspAdsr)");
    check(envelopeSystemForDriver("ctpsx") == EnvelopeHardwareSystem::PsxSpuAdsr,
          "ctpsx maps to PsxSpuAdsr (not SnesSdspAdsr)");
    check(envelopeSystemForDriver("ff9") == EnvelopeHardwareSystem::PsxSpuAdsr, "ff9 maps to PsxSpuAdsr");
    check(envelopeSystemForDriver("smw") == EnvelopeHardwareSystem::SnesSdspAdsr, "smw maps to SnesSdspAdsr");
    check(envelopeSystemForDriver("actraiser") == EnvelopeHardwareSystem::SnesSdspAdsr,
          "actraiser maps to SnesSdspAdsr");
    check(envelopeSystemForDriver("sd2") == EnvelopeHardwareSystem::SnesSdspAdsr, "sd2 maps to SnesSdspAdsr");
    check(envelopeSystemForDriver("sd3") == EnvelopeHardwareSystem::SnesSdspAdsr, "sd3 maps to SnesSdspAdsr");
    check(envelopeSystemForDriver("rd") == EnvelopeHardwareSystem::SnesSdspAdsr, "rd maps to SnesSdspAdsr");
    check(envelopeSystemForDriver("smrpg") == EnvelopeHardwareSystem::SnesSdspAdsr,
          "smrpg maps to SnesSdspAdsr");

    // PSX target must carry the exact same release rate + release mode (0xBF) as psxAdsrFromHubEnvelope,
    // and prefer exponential release at SL=0 when linear release would inflate early key-off release 16x.
    HubAdsrLane gcLink3Sustained;
    gcLink3Sustained.attackSeconds = 0.0;
    gcLink3Sustained.decaySeconds = 0.30;
    gcLink3Sustained.sustainLevel = 1.0;
    gcLink3Sustained.releaseSeconds = 0.528;
    const AkaoTargetAdsrSpec ff9Spec = akaoAdsrSpecForTarget(gcLink3Sustained, "ff9");
    const std::array<std::uint8_t, 8> bankFields = psxAdsrFromHubEnvelope(gcLink3Sustained);
    check(ff9Spec.fields == bankFields, "akaoAdsrSpecForTarget(ff9) matches psxAdsrFromHubEnvelope fields");
    check(ff9Spec.emitModes && ff9Spec.emitRelease, "ff9 target emits mode bytes and release rate");
    check(ff9Spec.fields[7] == 4 && ff9Spec.fields[4] == 12,
          "0.528 s at SL=1.0 resolves to exponential RR=12 (~0.505 s)");

    HubAdsrLane gcLink3Pluck;
    gcLink3Pluck.attackSeconds = 0.0;
    gcLink3Pluck.decaySeconds = 1.193;
    gcLink3Pluck.sustainLevel = 0.0;
    gcLink3Pluck.releaseSeconds = 1.493;
    const AkaoTargetAdsrSpec pluckSpec = akaoAdsrSpecForTarget(gcLink3Pluck, "ff9");
    check(pluckSpec.fields[7] == 4 && pluckSpec.fields[4] <= 17,
          "SL=0 non-linear envelope selects exponential release (avoiding RR=19 23.8s full-scale tail)");

    const AkaoTargetAdsrSpec ff5Spec = akaoAdsrSpecForTarget(gcLink3Sustained, "ff5");
    check(!ff5Spec.emitModes && !ff5Spec.emitRelease,
          "ff5 SNES S-DSP target omits 0xB2/0xB7/0xBB/0xBF commands");

    const AkaoTargetAdsrSpec ff4Spec = akaoAdsrSpecForTarget(gcLink3Sustained, "ff4");
    check(!ff4Spec.emitModes && ff4Spec.emitRelease,
          "ff4 GAIN target omits mode commands and keeps GAIN release");
  }

  // 9. YM2612 (Genesis / Mega Drive / 32X) envelope matrix.
  {
    check(envelopeSystemForDriver("genesis") == EnvelopeHardwareSystem::Ym2612Adsr,
          "genesis maps to Ym2612Adsr");
    check(envelopeSystemForDriver("genesis32x") == EnvelopeHardwareSystem::Ym2612Adsr,
          "genesis32x maps to Ym2612Adsr");
    check(envelopeSystemForDriver("segacd") == EnvelopeHardwareSystem::Ym2612Adsr,
          "segacd maps to Ym2612Adsr");
    check(envelopeSystemForDriver("megadrive") == EnvelopeHardwareSystem::Ym2612Adsr &&
              envelopeSystemForDriver("32x") == EnvelopeHardwareSystem::Ym2612Adsr,
          "megadrive and 32x aliases map to Ym2612Adsr");

    Ym2612AdsrParams ymIn;
    ymIn.attackRate = 20;
    ymIn.decayRate = 10;
    ymIn.sustainRate = 12;
    ymIn.sustainLevel = 6;
    ymIn.releaseRate = 7;
    const HubAdsrLane ymLane = hubEnvelopeFromYm2612Adsr(ymIn, 3);
    check(ymLane.tick == 3 && ymLane.exponentialAttack && !ymLane.linearRelease,
          "YM2612 lane keeps its tick and nonlinear attack / exponential release shape");
    check(std::abs(ymLane.sustainLevel - 0.125) < 1e-9,
          "YM2612 SL 6 is the 32-unit (3 dB) ladder: 18 dB down = 0.125 amplitude");
    check(std::abs(ymLane.attackSeconds - akseq::chip::ym2612::attackSeconds(20)) < 1e-9 &&
              std::abs(ymLane.decaySeconds - akseq::chip::ym2612::decaySeconds(10, 6)) < 1e-9 &&
              std::abs(ymLane.releaseSeconds - akseq::chip::ym2612::releaseSeconds(7, 6)) < 1e-9,
          "YM2612 lane carries the shared envelope-generator stage times");

    const Ym2612AdsrParams ymOut = ym2612AdsrFromHubEnvelope(ymLane);
    check(ymOut.attackRate == ymIn.attackRate && ymOut.decayRate == ymIn.decayRate &&
              ymOut.sustainRate == ymIn.sustainRate && ymOut.sustainLevel == ymIn.sustainLevel &&
              ymOut.releaseRate == ymIn.releaseRate,
          "YM2612 AR/DR/SL/SR/RR round-trip through the physical hub lane");

    check(akseq::chip::ym2612::attackSeconds(31) < 0.001 &&
              akseq::chip::ym2612::attackSeconds(0) >= 59.0,
          "YM2612 AR 31 is instant-ish and AR 0 is the 60 s hold floor");
    check(akseq::chip::ym2612::attackSeconds(24) < akseq::chip::ym2612::attackSeconds(16),
          "YM2612 attack time decreases as the rate number rises");
    check(akseq::chip::ym2612::decaySeconds(24, 6) <
              akseq::chip::ym2612::decaySeconds(12, 6),
          "YM2612 decay time decreases as the rate number rises");
    check(akseq::chip::ym2612::releaseSeconds(15, 6) <
              akseq::chip::ym2612::releaseSeconds(7, 6),
          "YM2612 release time decreases as the rate number rises");
    check(std::abs(hubEnvelopeFromYm2612Adsr(Ym2612AdsrParams{31, 0, 0, 0, 0}).sustainLevel - 1.0) < 1e-9 &&
              hubEnvelopeFromYm2612Adsr(Ym2612AdsrParams{31, 0, 0, 15, 0}).sustainLevel < 1.0e-4,
          "YM2612 SL 0 is full sustain and SL 15 is near silence");

    Ym2612AdsrParams held = ymIn;
    held.sustainRate = 0;
    check(hubEnvelopeFromYm2612Adsr(held).sustainDecaySeconds == 0.0,
          "YM2612 SR 0 is a held sustain (zero sustainDecaySeconds)");
    Ym2612AdsrParams slow = ymIn;
    slow.attackRate = 0;
    check(std::abs(hubEnvelopeFromYm2612Adsr(slow).attackSeconds - 60.0) < 1e-9,
          "YM2612 AR 0 maps to the 60 s finite hub floor");

    const EnvelopeMatrixRow row = projectEnvelopeAcrossSystems(ymLane);
    check(row.ym2612.attackRate == ymIn.attackRate && row.ym2612.decayRate == ymIn.decayRate &&
              row.ym2612.sustainLevel == ymIn.sustainLevel && row.ym2612.sustainRate == ymIn.sustainRate &&
              row.ym2612.releaseRate == ymIn.releaseRate,
          "projectEnvelopeAcrossSystems fills the YM2612 row");
    const std::string ymSummary = projectEnvelopeMatrixSummary(ymLane);
    check(ymSummary.find("YM2612[AR=20 DR=10 SL=6 SR=12 RR=7]") != std::string::npos,
          "projectEnvelopeMatrixSummary emits the YM2612 row");

    std::string note;
    const HubAdsrLane quantized = quantizeHubEnvelopeForTarget(ymLane, "genesis", &note);
    check(std::abs(quantized.attackSeconds - ymLane.attackSeconds) < 1e-6 &&
              std::abs(quantized.releaseSeconds - ymLane.releaseSeconds) < 1e-6 && !note.empty(),
          "quantizeHubEnvelopeForTarget to genesis keeps the quantized YM2612 stage times");
  }

  std::printf("envelope_matrix checks: %d passed, %d failed\n", g_checks - g_failures, g_failures);
  return g_failures == 0 ? 0 : 1;
}
