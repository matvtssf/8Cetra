#include "akseq/play/akao_bank.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace akseq::play {
namespace {

constexpr std::size_t kArtSize = 0x40;
constexpr std::size_t kHeaderOffsetToSamples = 0x10;

std::uint32_t readLe32(const std::uint8_t* p) noexcept {
  return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

}  // namespace

// Compose the SPU's 32-bit ADSR register from the eight AKAO rate/mode bytes, exactly as VGMTrans
// does. The bit positions are the documented ones (see chip/spu_adsr.h): attack is shift 14-10 and
// step 9-8, so the 7-bit AKAO attack rate spans bits 14-8 directly; likewise sustain spans 12-6.
chip::spu::EnvelopeRegister adsrFromFields(const std::uint8_t* b) noexcept {
  const std::uint8_t attackRate = b[0];
  const std::uint8_t decayRate = b[1];
  const std::uint8_t sustainLevel = b[2];
  const std::uint8_t sustainRate = b[3];
  const std::uint8_t releaseRate = b[4];
  const std::uint8_t attackMode = b[5];
  const std::uint8_t sustainMode = b[6];
  const std::uint8_t releaseMode = b[7];

  const std::uint16_t adsr1 = static_cast<std::uint16_t>(
      ((attackMode & 4u) ? 0x8000u : 0u) | (static_cast<std::uint16_t>(attackRate & 0x7Fu) << 8) |
      (static_cast<std::uint16_t>(decayRate & 0x0Fu) << 4) |
      static_cast<std::uint16_t>(sustainLevel & 0x0Fu));
  const std::uint16_t adsr2 = static_cast<std::uint16_t>(
      ((sustainMode & 4u) ? 0x8000u : 0u) | ((sustainMode & 2u) ? 0x4000u : 0u) |
      (static_cast<std::uint16_t>(sustainRate & 0x7Fu) << 6) |
      ((releaseMode & 4u) ? 0x0020u : 0u) | static_cast<std::uint16_t>(releaseRate & 0x1Fu));

  const std::uint32_t word = (static_cast<std::uint32_t>(adsr2) << 16) | adsr1;
  return chip::spu::EnvelopeRegister::fromRegister(word);
}

namespace {

// A record is plausible when its addresses land inside the sample section, the sustain level field
// is clean, and enough of its twelve base pitches look like fixed-point rates rather than noise.
bool looksLikeArticulation(const std::uint8_t* p, std::uint32_t dest, std::uint32_t end) noexcept {
  const std::uint32_t start = readLe32(p);
  const std::uint32_t loop = readLe32(p + 4);
  if (start < dest || start > end) return false;
  if (loop < start || loop > end) return false;
  if ((p[0x0A] & 0xF0u) != 0) return false;
  int sane = 0;
  for (int k = 0; k < 12; ++k) {
    const std::uint32_t pitch = readLe32(p + 0x10 + 4 * k);
    if (pitch >= 0x0200u && pitch <= 0x10000u) ++sane;
  }
  return sane >= 8;
}

std::size_t runLength(const std::uint8_t* base, std::size_t available, std::uint32_t dest,
                      std::uint32_t end, std::size_t limit) noexcept {
  std::size_t n = 0;
  while (n < limit && (n + 1) * kArtSize <= available) {
    if (!looksLikeArticulation(base + n * kArtSize, dest, end)) break;
    ++n;
  }
  return n;
}

}  // namespace

std::optional<AkaoBank> AkaoBank::find(std::span<const std::uint8_t> image) {
  const std::uint8_t* data = image.data();
  const std::size_t size = image.size();
  if (size < 0x100) return std::nullopt;

  AkaoBank best;
  std::size_t bestRun = 0;

  // Walk every 4-byte aligned candidate for the destination/size header.
  for (std::size_t o = 0; o + kHeaderOffsetToSamples + 16 <= size; o += 4) {
    const std::uint32_t dest = readLe32(data + o);
    const std::uint32_t sampleSize = readLe32(data + o + 4);
    if (dest < 0x1000u || dest > 0x8000u) continue;
    if (sampleSize < 0x10000u || sampleSize > 0x80000u) continue;
    const std::size_t samplesAt = o + kHeaderOffsetToSamples;
    if (samplesAt + sampleSize > size) continue;
    // VGMTrans documents that a sample section begins with sixteen zero bytes, and articulation 0
    // starts exactly at the destination address. Both must hold.
    bool zeros = true;
    for (int i = 0; i < 16 && zeros; ++i) zeros = data[samplesAt + static_cast<std::size_t>(i)] == 0;
    if (!zeros) continue;

    const std::uint32_t end = dest + sampleSize;
    const std::size_t afterSamples = samplesAt + sampleSize;
    if (afterSamples + kArtSize > size) continue;

    // The table follows the samples, possibly after a little padding, so allow a small window.
    std::size_t bestHere = 0;
    std::size_t bestAt = 0;
    const std::size_t window = std::min<std::size_t>(size - afterSamples, 0x1000);
    for (std::size_t pad = 0; pad + kArtSize <= window; pad += 4) {
      const std::size_t n = runLength(data + afterSamples + pad, size - afterSamples - pad, dest,
                                      end, 400);
      if (n > bestHere) {
        bestHere = n;
        bestAt = afterSamples + pad;
      }
      if (bestHere >= 32) break;
    }
    if (bestHere > bestRun) {
      bestRun = bestHere;
      best.spuDest = dest;
      best.sampleOffsetInImage = static_cast<std::uint32_t>(samplesAt);
      best.sampleSize = sampleSize;
      best.samples.assign(data + samplesAt, data + samplesAt + sampleSize);
      best.articulations.clear();
      for (std::size_t i = 0; i < bestHere; ++i) {
        const std::uint8_t* p = data + bestAt + i * kArtSize;
        AkaoArticulation art;
        art.spuStart = readLe32(p);
        art.spuLoop = readLe32(p + 4);
        art.adsr = adsrFromFields(p + 8);
        std::memcpy(art.adsrFields.data(), p + 8, art.adsrFields.size());

        // Base pitch for C: the sample's natural playback rate as a 12.4-ish fixed point, where
        // 4096 means "plays at its own rate". Mirrors VGMTrans's unity-key derivation.
        const std::uint32_t basePitch = readLe32(p + 0x10);
        const double multiplier = static_cast<double>(basePitch) / 4096.0;
        const double cents = std::log2(multiplier > 0.0 ? multiplier : 1.0) * 1200.0;
        const auto coarse = static_cast<int>(cents / 100.0);
        art.unityKey = 72 - coarse;
        art.fineTuneCents = static_cast<int>(cents) % 100;
        best.articulations.push_back(art);
      }
    }
  }

  if (bestRun < 8 || best.articulations.empty()) return std::nullopt;
  return best;
}

void AkaoBank::upload(chip::spu::Ram& ram) const noexcept {
  if (samples.empty()) return;
  const std::uint32_t firstBlock = spuDest / 16u;
  const std::size_t blocks = samples.size() / 16u;
  for (std::size_t i = 0; i < blocks; ++i) {
    ram.writeFileBlock(firstBlock + static_cast<std::uint32_t>(i), samples.data() + i * 16u);
  }
}

std::uint16_t AkaoBank::pitchFor(int key, std::size_t articulation, unsigned outputRate) const noexcept {
  if (articulations.empty()) return chip::spu::kPitchUnity;
  const AkaoArticulation& art = articulations[std::min(articulation, articulations.size() - 1)];
  const double semitones = static_cast<double>(key - art.unityKey) + art.fineTuneCents / 100.0;
  const double ratio = std::pow(2.0, semitones / 12.0);
  // THE STEP IS IN SOURCE SAMPLES PER OUTPUT SAMPLE, SO UNITY IS ONLY 0x1000 AT 44100 Hz.
  //
  // This used to be `kPitchUnity * ratio` and nothing else, which is the hardware's answer only when
  // the output rate is the chip's own. The preview path (player.cpp's pitchFor) divides by
  // `sampleRate`; this one did not, because it did not know the rate at all. The consequence, measured
  // through the real Player: every song using the real bank played 48000/44100 = 1.08844x fast at
  // 48000 Hz - +147.0 cents, which is what "a bit sharp" was. At 44100 the factor is exactly 1, which
  // is why psfinfo, every test and every 44100 render were all correct and the fault only appeared
  // once this app moved to 48000.
  //
  // A voice at register p consumes (p / 0x1000) * outputRate source samples a second, so scaling the
  // register by kSpuNativeRate/outputRate makes that (p/0x1000) * 44100 - the sample's own rate,
  // independent of the host's - and 0x1000 means 44100 Hz again, as spu_pitch.h defines it.
  const double rateScale = outputRate > 0
                               ? static_cast<double>(chip::spu::kSpuNativeRate) /
                                     static_cast<double>(outputRate)
                               : 1.0;
  long value = std::lround(static_cast<double>(chip::spu::kPitchUnity) * ratio * rateScale);
  if (value < 1) value = 1;
  if (value >= chip::spu::kPitchMax) value = chip::spu::kPitchMax - 1;
  return static_cast<std::uint16_t>(value);
}

}  // namespace akseq::play
