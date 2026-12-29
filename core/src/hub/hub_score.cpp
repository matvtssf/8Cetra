// Akao Sequencer — neutral hub schema v0: JSON serialisation (docs/154, docs/156 increment 3).
//
// The writer always emits the same field order and number spellings, so `hubScoreToJson(score)` is a stable
// interchange artifact. The reader is strict: every failure names the JSON path, and nothing is defaulted
// silently — a file that omits a required field is refused rather than half-read.

#include "akseq/hub/hub_score.h"

#include "json_lite.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace akseq::hub {
namespace {

using detail::Json;

const char* kUnknown = "?";

bool fail(std::string* error, const std::string& path, const std::string& what) {
  if (error != nullptr) *error = "Hub JSON: " + path + ": " + what;
  return false;
}

const Json* member(const Json& object, const char* key, const std::string& path, std::string* error) {
  if (object.type != Json::Type::Object) {
    fail(error, path, "expected an object");
    return nullptr;
  }
  const Json* value = object.find(key);
  if (value == nullptr) {
    fail(error, path + "." + key, "missing required field");
    return nullptr;
  }
  return value;
}

bool readString(const Json* value, const std::string& path, std::string* out, std::string* error) {
  if (value == nullptr) return false;
  if (value->type != Json::Type::String) return fail(error, path, "expected a string");
  *out = value->string;
  return true;
}

bool readBool(const Json* value, const std::string& path, bool* out, std::string* error) {
  if (value == nullptr) return false;
  if (value->type != Json::Type::Bool) return fail(error, path, "expected true/false");
  *out = value->boolean;
  return true;
}

bool readInt(const Json* value, const std::string& path, std::int64_t* out, std::string* error,
             std::int64_t minimum, std::int64_t maximum) {
  if (value == nullptr) return false;
  if (value->type != Json::Type::Number || value->string.empty()) {
    return fail(error, path, "expected an integer");
  }
  std::int64_t parsed = 0;
  const char* begin = value->string.data();
  const char* end = begin + value->string.size();
  const auto result = std::from_chars(begin, end, parsed);
  if (result.ec != std::errc{} || result.ptr != end) return fail(error, path, "malformed integer");
  if (parsed < minimum || parsed > maximum) return fail(error, path, "integer out of range");
  *out = parsed;
  return true;
}

bool readDouble(const Json* value, const std::string& path, double* out, std::string* error) {
  if (value == nullptr) return false;
  if (value->type != Json::Type::Number) return fail(error, path, "expected a number");
  *out = value->number;
  return true;
}

bool readOptionalDouble(const Json* value, const std::string& path, std::optional<double>* out,
                        std::string* error) {
  if (value == nullptr) return false;
  if (value->type == Json::Type::Null) {
    out->reset();
    return true;
  }
  double parsed = 0.0;
  if (!readDouble(value, path, &parsed, error)) return false;
  *out = parsed;
  return true;
}

bool readOptionalInt(const Json* value, const std::string& path, std::optional<int>* out,
                     std::string* error) {
  if (value == nullptr) return false;
  if (value->type == Json::Type::Null) {
    out->reset();
    return true;
  }
  std::int64_t parsed = 0;
  if (!readInt(value, path, &parsed, error, -1, 1 << 30)) return false;
  *out = static_cast<int>(parsed);
  return true;
}

bool readArray(const Json* value, const std::string& path, std::string* error) {
  if (value == nullptr) return false;
  if (value->type != Json::Type::Array) return fail(error, path, "expected an array");
  return true;
}

// ---- writers --------------------------------------------------------------------------------

Json number(double value) { return Json::numberValue(value); }
Json integer(std::int64_t value) { return Json::numberValue(static_cast<double>(value)); }
Json text(std::string value) { return Json::stringValue(std::move(value)); }

// A HOLD IS NOT A JSON NUMBER. An ADSR lane can legitimately carry a non-finite release (the PSX
// envelope law's sample-rate formula, N64's "holds for ever"), and `snprintf("%.17g")` writes `inf` or
// `nan`, which is not valid JSON: the FF8 hub dump was refused by every reader for exactly this reason.
// The schema stores seconds, so a hold is written as a long finite duration instead - the SF2 writer
// already clamps every envelope time to 100 s, so this cannot change the exported sound. Negative
// durations are clamped to zero for the same reason a reader must never see a value it cannot use.
double finiteSeconds(double value) {
  if (!std::isfinite(value)) return 1000.0;
  return value > 0.0 ? value : 0.0;
}

Json writeProvenance(const HubProvenance& provenance) {
  return Json::objectValue({
      {"source_driver", text(provenance.sourceDriver)},
      {"source_name", text(provenance.sourceName)},
      {"source_container", text(provenance.sourceContainer)},
      {"decoded_at", text(provenance.decodedAt)},
      {"native_anchor", Json::booleanValue(provenance.nativeAnchor)},
  });
}

Json writeTiming(const HubTiming& timing) {
  std::vector<Json> tempos;
  for (const HubTempoPoint& point : timing.tempoMap) {
    tempos.push_back(Json::objectValue({{"tick", integer(point.tick)}, {"bpm", number(point.bpm)}}));
  }
  std::vector<Json> meters;
  for (const HubMeterPoint& point : timing.meterMap) {
    meters.push_back(Json::objectValue({{"tick", integer(point.tick)},
                                        {"numerator", integer(point.numerator)},
                                        {"denominator", integer(point.denominator)}}));
  }
  Json loop = Json::objectValue({
      {"kind", text(hubLoopKindName(timing.loop.kind))},
      {"start_tick", integer(timing.loop.startTick)},
      {"end_tick", integer(timing.loop.endTick)},
      {"executions", integer(timing.loop.executions)},
  });
  return Json::objectValue({
      {"ticks_per_quarter", integer(timing.ticksPerQuarter)},
      {"length_ticks", integer(timing.lengthTicks)},
      {"tempo_map", Json::arrayValue(std::move(tempos))},
      {"meter_map", Json::arrayValue(std::move(meters))},
      {"loop", std::move(loop)},
  });
}

Json writeTrack(const HubTrack& track) {
  std::vector<Json> notes;
  for (const HubNote& note : track.notes) {
    notes.push_back(Json::objectValue({{"start_tick", integer(note.startTick)},
                                       {"duration_ticks", integer(note.durationTicks)},
                                       {"pitch", number(note.pitch)},
                                       {"velocity", number(note.velocity)},
                                       {"slur", Json::booleanValue(note.slurred)}}));
  }
  std::vector<Json> programs;
  for (const HubProgramChange& change : track.programs) {
    programs.push_back(Json::objectValue({{"tick", integer(change.tick)},
                                          {"program", integer(change.program)},
                                          {"instrument_id", text(change.instrumentId)}}));
  }
  std::vector<Json> controls;
  for (const HubControlPoint& control : track.controls) {
    controls.push_back(Json::objectValue({{"tick", integer(control.tick)},
                                          {"param", text(hubLevelParamName(control.param))},
                                          {"value", number(control.value)},
                                          {"fade_ticks", integer(control.fadeTicks)}}));
  }
  std::vector<Json> vibratos;
  for (const HubVibrato& vibrato : track.vibratos) {
    vibratos.push_back(Json::objectValue({{"tick", integer(vibrato.tick)},
                                          {"delay_ticks", integer(vibrato.delayTicks)},
                                          {"rate_hz", number(vibrato.rateHz)},
                                          {"depth_cents", number(vibrato.depthCents)},
                                          {"shape", integer(vibrato.shape)}}));
  }
  std::vector<Json> slides;
  for (const HubPitchSlide& slide : track.slides) {
    slides.push_back(Json::objectValue({{"tick", integer(slide.tick)},
                                        {"duration_ticks", integer(slide.durationTicks)},
                                        {"end_pitch", number(slide.endPitch)}}));
  }
  std::vector<Json> envelopes;
  for (const HubAdsrLane& envelope : track.envelopes) {
    std::vector<std::pair<std::string, Json>> fields{
        {"tick", integer(envelope.tick)},
        {"attack_seconds", number(finiteSeconds(envelope.attackSeconds))},
        {"decay_seconds", number(finiteSeconds(envelope.decaySeconds))},
        {"sustain_level", number(std::isfinite(envelope.sustainLevel)
                                     ? std::clamp(envelope.sustainLevel, 0.0, 1.0)
                                     : 0.0)},
        {"sustain_decay_seconds", number(finiteSeconds(envelope.sustainDecaySeconds))},
        {"release_seconds", number(finiteSeconds(envelope.releaseSeconds))},
        {"exponential_attack", Json::booleanValue(envelope.exponentialAttack)},
    };
    if (envelope.linearRelease) {
      fields.emplace_back("linear_release", Json::booleanValue(true));
    }
    envelopes.push_back(Json::objectValue(std::move(fields)));
  }
  // THE RESONANT LOW-PASS (HubFilterPoint, 2026-11-28): the central lane both of this project's filtered sources
  // state. Only the fields the point can mean are written (`cutoff_hz` only when it is absolute, `fade_ticks` only
  // when a ramp exists), so a key-tracked filter round-trips without a fabricated frequency.
  std::vector<Json> filters;
  for (const HubFilterPoint& filter : track.filters) {
    std::vector<std::pair<std::string, Json>> fields{
        {"tick", integer(filter.tick)},
        {"cutoff_semitones", number(filter.cutoffSemitones)},
        {"resonance", number(filter.resonance)},
        {"enabled", Json::booleanValue(filter.enabled)},
    };
    if (filter.cutoffHz > 0.0) fields.emplace_back("cutoff_hz", number(filter.cutoffHz));
    if (filter.fadeTicks != 0) fields.emplace_back("fade_ticks", integer(filter.fadeTicks));
    filters.push_back(Json::objectValue(std::move(fields)));
  }
  // THE PAN LFO (HubPanLfo): a lane the engine already sounded but no stored hub carried, so a `.8ct` project
  // - and an export reading one - lost it.
  std::vector<Json> panLfos;
  for (const HubPanLfo& lfo : track.panLfos) {
    panLfos.push_back(Json::objectValue({{"tick", integer(lfo.tick)},
                                         {"rate_hz", number(lfo.rateHz)},
                                         {"depth", number(lfo.depth)},
                                         {"shape", integer(lfo.shape)}}));
  }
  std::vector<Json> priorities;
  for (const HubPriorityPoint& point : track.priorities) {
    priorities.push_back(Json::objectValue({{"tick", integer(point.tick)},
                                            {"priority", integer(point.priority)},
                                            {"release_priority", integer(point.releasePriority)}}));
  }
  std::vector<std::pair<std::string, Json>> effectFields{
      {"vibrato", Json::arrayValue(std::move(vibratos))},
      {"pitch_slide", Json::arrayValue(std::move(slides))},
      {"adsr", Json::arrayValue(std::move(envelopes))},
      {"pan_lfo", Json::arrayValue(std::move(panLfos))},
      {"filter", Json::arrayValue(std::move(filters))},
  };
  // THE PRIORITY LANE is written only when the source stated one, so a hub without it stays byte-identical
  // to the documents written before the lane existed.
  if (!priorities.empty()) {
    effectFields.emplace_back("priorities", Json::arrayValue(std::move(priorities)));
  }
  Json effects = Json::objectValue(std::move(effectFields));
  return Json::objectValue({
      {"id", integer(track.id)},
      {"name", text(track.name)},
      {"voice_kind", text(track.voiceKind)},
      {"end_tick", integer(track.endTick)},
      {"notes", Json::arrayValue(std::move(notes))},
      {"programs", Json::arrayValue(std::move(programs))},
      {"controls", Json::arrayValue(std::move(controls))},
      {"effects", std::move(effects)},
  });
}

Json writeInstrument(const HubInstrument& instrument) {
  std::vector<Json> regions;
  for (const HubRegion& region : instrument.regions) {
    regions.push_back(Json::objectValue({
        {"low_key", integer(region.lowKey)},
        {"high_key", integer(region.highKey)},
        {"sample", text(region.sample)},
        {"volume", number(region.volume)},
        // THE SOURCE'S PITCH MULTIPLIER (HubRegion::pitchRatio, docs/194 §194.7): a JAS region's frequency ratio.
        // It was in the struct but in no serialised hub, so a `.8ct` project - and every consumer of a stored hub -
        // read the field's default 1.0 and the pitch the export baked was not the one the document stated.
        {"pitch_ratio", number(region.pitchRatio)},
        {"velocity_low", integer(region.velocityLow)},
        {"velocity_high", integer(region.velocityHigh)},
        {"pan", region.pan.has_value() ? number(*region.pan) : Json::null()},
        {"reverb", region.reverb.has_value() ? integer(*region.reverb) : Json::null()},
    }));
  }
  std::vector<Json> drums;
  for (const HubDrumRecord& record : instrument.drumRecords) {
    drums.push_back(Json::objectValue({
        {"key", integer(record.key)},
        {"sample", text(record.sample)},
        {"rel_unity_key", integer(record.relUnityKey)},
        {"volume", integer(record.volume)},
        {"pan", record.pan.has_value() ? number(*record.pan) : Json::null()},
        {"reverb", record.reverb.has_value() ? integer(*record.reverb) : Json::null()},
    }));
  }
  std::vector<std::pair<std::string, Json>> fields{
      {"id", text(instrument.id)},
      {"name", text(instrument.name)},
      {"kind", text(instrument.kind == HubInstrument::Kind::Drum ? "drum" : "melodic")},
      {"gm", Json::objectValue({{"bank", integer(instrument.gmBank)},
                                {"patch", integer(instrument.gmPatch)}})},
      {"regions", Json::arrayValue(std::move(regions))},
      {"drum_records", Json::arrayValue(std::move(drums))},
  };
  // THE INSTRUMENT'S OWN PITCH-LFO (docs/246 §246.2) is written only when present, so every hub written
  // before it existed stays byte-identical.
  if (instrument.vibratoRateHz > 0.0 || instrument.vibratoDepthCents > 0.0) {
    fields.emplace_back("vibrato", Json::objectValue({
                                       {"rate_hz", number(instrument.vibratoRateHz)},
                                       {"depth_cents", number(instrument.vibratoDepthCents)},
                                       {"delay_seconds", number(instrument.vibratoDelaySeconds)},
                                   }));
  }
  return Json::objectValue(std::move(fields));
}

Json writeSample(const HubSample& sample) {
  std::vector<std::pair<std::string, Json>> fields{
      {"id", text(sample.id)},
      {"name", text(sample.name)},
      {"encoding", text(sample.encoding)},
      {"sample_rate", integer(sample.sampleRate)},
      {"root_key", integer(sample.rootKey)},
      {"tune_cents", integer(sample.tuneCents)},
      {"encoded_bytes", integer(sample.encodedBytes)},
      {"loop", Json::objectValue({{"start", integer(sample.loop.start)},
                                  {"end", integer(sample.loop.end)},
                                  {"repeat", Json::booleanValue(sample.loop.repeat)}})},
      {"data_ref", text(sample.dataRef)},
  };
  if (sample.storedRateHz > 0) fields.emplace_back("stored_rate_hz", integer(sample.storedRateHz));
  return Json::objectValue(std::move(fields));
}

Json writeFidelity(const HubFidelityEntry& entry) {
  return Json::objectValue({{"target", text(entry.target)},
                            {"family", text(entry.family)},
                            {"field", text(entry.field)},
                            {"support", text(entry.support)},
                            {"reason", text(entry.reason)}});
}

Json writeEcho(const HubEchoState& echo) {
  std::vector<Json> fir;
  fir.reserve(echo.fir.size());
  for (const int coefficient : echo.fir) fir.push_back(integer(coefficient));
  Json object = Json::objectValue({
      {"enabled", Json::booleanValue(echo.enabled)},
      {"delay_units_16ms", integer(echo.delayUnits16Ms)},
      {"feedback_signed", integer(echo.feedbackSigned)},
      {"volume", number(echo.volume)},
      {"fir", Json::arrayValue(std::move(fir))},
      {"routing_mask", integer(echo.routingMask)},
      {"source", text(echo.source)},
  });
  if (!echo.volumePoints.empty()) {
    std::vector<Json> points;
    points.reserve(echo.volumePoints.size());
    for (const HubEchoVolumePoint& point : echo.volumePoints) {
      points.push_back(Json::objectValue({
          {"tick", integer(point.tick)},
          {"volume", number(point.volume)},
      }));
    }
    object.object.emplace_back("volume_points", Json::arrayValue(std::move(points)));
  }
  return object;
}

Json writeNoise(const HubNoiseState& noise) {
  std::vector<Json> maskPoints;
  maskPoints.reserve(noise.maskPoints.size());
  for (const HubNoiseMaskPoint& point : noise.maskPoints) {
    maskPoints.push_back(Json::objectValue({
        {"tick", integer(point.tick)},
        {"voice_mask", integer(point.voiceMask)},
    }));
  }
  std::vector<Json> clockPoints;
  clockPoints.reserve(noise.clockPoints.size());
  for (const HubNoiseClockPoint& point : noise.clockPoints) {
    clockPoints.push_back(Json::objectValue({
        {"tick", integer(point.tick)},
        {"clock", integer(point.clock)},
    }));
  }
  return Json::objectValue({
      {"voice_mask", integer(noise.voiceMask)},
      {"clock", integer(noise.clock)},
      {"mask_points", Json::arrayValue(std::move(maskPoints))},
      {"clock_points", Json::arrayValue(std::move(clockPoints))},
  });
}

Json writePitchModulation(const HubPitchModState& pmon) {
  std::vector<Json> maskPoints;
  maskPoints.reserve(pmon.maskPoints.size());
  for (const HubPitchModMaskPoint& point : pmon.maskPoints) {
    maskPoints.push_back(Json::objectValue({
        {"tick", integer(point.tick)},
        {"voice_mask", integer(point.voiceMask)},
    }));
  }
  return Json::objectValue({
      {"voice_mask", integer(pmon.voiceMask)},
      {"mask_points", Json::arrayValue(std::move(maskPoints))},
  });
}

// ---- readers --------------------------------------------------------------------------------

bool readProvenance(const Json& object, const std::string& path, HubProvenance* out,
                    std::string* error) {
  return readString(member(object, "source_driver", path, error), path + ".source_driver",
                    &out->sourceDriver, error) &&
         readString(member(object, "source_name", path, error), path + ".source_name", &out->sourceName,
                    error) &&
         readString(member(object, "source_container", path, error), path + ".source_container",
                    &out->sourceContainer, error) &&
         readString(member(object, "decoded_at", path, error), path + ".decoded_at", &out->decodedAt,
                    error) &&
         readBool(member(object, "native_anchor", path, error), path + ".native_anchor",
                  &out->nativeAnchor, error);
}

bool readTiming(const Json& object, const std::string& path, HubTiming* out, std::string* error) {
  std::int64_t integerValue = 0;
  if (!readInt(member(object, "ticks_per_quarter", path, error), path + ".ticks_per_quarter",
               &integerValue, error, 1, 960)) {
    return false;
  }
  out->ticksPerQuarter = static_cast<int>(integerValue);
  if (!readInt(member(object, "length_ticks", path, error), path + ".length_ticks", &integerValue,
               error, 0, (1ll << 40))) {
    return false;
  }
  out->lengthTicks = static_cast<std::int32_t>(integerValue);

  const Json* tempos = member(object, "tempo_map", path, error);
  if (!readArray(tempos, path + ".tempo_map", error)) return false;
  out->tempoMap.clear();
  for (std::size_t i = 0; i < tempos->array.size(); ++i) {
    const std::string itemPath = path + ".tempo_map[" + std::to_string(i) + "]";
    HubTempoPoint point;
    if (!readInt(member(tempos->array[i], "tick", itemPath, error), itemPath + ".tick", &integerValue,
                 error, 0, (1ll << 40))) {
      return false;
    }
    point.tick = static_cast<std::int32_t>(integerValue);
    if (!readDouble(member(tempos->array[i], "bpm", itemPath, error), itemPath + ".bpm", &point.bpm,
                    error)) {
      return false;
    }
    out->tempoMap.push_back(point);
  }
  const Json* meters = member(object, "meter_map", path, error);
  if (!readArray(meters, path + ".meter_map", error)) return false;
  out->meterMap.clear();
  for (std::size_t i = 0; i < meters->array.size(); ++i) {
    const std::string itemPath = path + ".meter_map[" + std::to_string(i) + "]";
    HubMeterPoint point;
    if (!readInt(member(meters->array[i], "tick", itemPath, error), itemPath + ".tick", &integerValue,
                 error, 0, (1ll << 40))) {
      return false;
    }
    point.tick = static_cast<std::int32_t>(integerValue);
    if (!readInt(member(meters->array[i], "numerator", itemPath, error), itemPath + ".numerator",
                 &integerValue, error, 1, 255) ||
        !readInt(member(meters->array[i], "denominator", itemPath, error), itemPath + ".denominator",
                 &integerValue, error, 1, 255)) {
      // The second read's path is reused only on failure; redo it cleanly for the denominator value.
      return false;
    }
    out->meterMap.push_back(point);
  }
  // The meter numerator/denominator reads above share `integerValue`; parse them again with the right owners
  // so the values land in the point (the strict reads already validated the types/ranges).
  for (std::size_t i = 0; i < meters->array.size(); ++i) {
    const std::string itemPath = path + ".meter_map[" + std::to_string(i) + "]";
    std::int64_t numerator = 0;
    std::int64_t denominator = 0;
    if (!readInt(meters->array[i].find("numerator"), itemPath + ".numerator", &numerator, error, 1, 255) ||
        !readInt(meters->array[i].find("denominator"), itemPath + ".denominator", &denominator, error, 1,
                 255)) {
      return false;
    }
    out->meterMap[i].numerator = static_cast<int>(numerator);
    out->meterMap[i].denominator = static_cast<int>(denominator);
  }

  const Json* loop = member(object, "loop", path, error);
  if (loop == nullptr) return false;
  const std::string loopPath = path + ".loop";
  std::string kind;
  if (!readString(member(*loop, "kind", loopPath, error), loopPath + ".kind", &kind, error)) return false;
  const auto parsedKind = hubLoopKindFromName(kind);
  if (!parsedKind.has_value()) return fail(error, loopPath + ".kind", "unknown loop kind '" + kind + "'");
  out->loop.kind = *parsedKind;
  if (!readInt(member(*loop, "start_tick", loopPath, error), loopPath + ".start_tick", &integerValue,
               error, 0, (1ll << 40))) {
    return false;
  }
  out->loop.startTick = static_cast<std::int32_t>(integerValue);
  if (!readInt(member(*loop, "end_tick", loopPath, error), loopPath + ".end_tick", &integerValue, error,
               0, (1ll << 40))) {
    return false;
  }
  out->loop.endTick = static_cast<std::int32_t>(integerValue);
  if (!readInt(member(*loop, "executions", loopPath, error), loopPath + ".executions", &integerValue,
               error, 0, 1000000)) {
    return false;
  }
  out->loop.executions = static_cast<int>(integerValue);
  return true;
}

bool readEcho(const Json& value, const std::string& path, std::optional<HubEchoState>* out,
              std::string* error) {
  if (value.type == Json::Type::Null) {
    out->reset();
    return true;
  }
  if (value.type != Json::Type::Object) return fail(error, path, "expected an object or null");
  HubEchoState echo;
  std::int64_t integerValue = 0;
  if (!readBool(member(value, "enabled", path, error), path + ".enabled", &echo.enabled, error) ||
      !readInt(member(value, "delay_units_16ms", path, error), path + ".delay_units_16ms",
               &integerValue, error, 0, 15)) {
    return false;
  }
  echo.delayUnits16Ms = static_cast<int>(integerValue);
  if (!readInt(member(value, "feedback_signed", path, error), path + ".feedback_signed",
               &integerValue, error, -128, 127)) {
    return false;
  }
  echo.feedbackSigned = static_cast<int>(integerValue);
  if (!readDouble(member(value, "volume", path, error), path + ".volume", &echo.volume, error)) {
    return false;
  }
  const Json* fir = member(value, "fir", path, error);
  if (!readArray(fir, path + ".fir", error)) return false;
  if (fir->array.size() != 8) return fail(error, path + ".fir", "expected exactly 8 coefficients");
  for (std::size_t i = 0; i < 8; ++i) {
    std::int64_t coefficient = 0;
    if (!readInt(&fir->array[i], path + ".fir[" + std::to_string(i) + "]", &coefficient, error, -128,
                 127)) {
      return false;
    }
    echo.fir[i] = static_cast<int>(coefficient);
  }
  if (!readInt(member(value, "routing_mask", path, error), path + ".routing_mask", &integerValue,
               error, 0, 255)) {
    return false;
  }
  echo.routingMask = static_cast<std::uint8_t>(integerValue);
  if (!readString(member(value, "source", path, error), path + ".source", &echo.source, error)) {
    return false;
  }
  // OPTIONAL (older documents do not carry it): the song's own echo-volume automation.
  if (const Json* points = value.find("volume_points"); points != nullptr && points->type != Json::Type::Null) {
    if (!readArray(points, path + ".volume_points", error)) return false;
    echo.volumePoints.clear();
    for (std::size_t i = 0; i < points->array.size(); ++i) {
      const std::string itemPath = path + ".volume_points[" + std::to_string(i) + "]";
      HubEchoVolumePoint point;
      if (!readInt(member(points->array[i], "tick", itemPath, error), itemPath + ".tick", &integerValue,
                   error, 0, (1ll << 40)) ||
          !readDouble(member(points->array[i], "volume", itemPath, error), itemPath + ".volume", &point.volume,
                      error)) {
        return false;
      }
      point.tick = static_cast<std::int32_t>(integerValue);
      echo.volumePoints.push_back(point);
    }
  }
  *out = std::move(echo);
  return true;
}

bool readNoise(const Json& value, const std::string& path, std::optional<HubNoiseState>* out,
               std::string* error) {
  if (value.type == Json::Type::Null) {
    out->reset();
    return true;
  }
  if (value.type != Json::Type::Object) return fail(error, path, "expected an object or null");
  HubNoiseState noise;
  std::int64_t integerValue = 0;
  if (!readInt(member(value, "voice_mask", path, error), path + ".voice_mask", &integerValue, error, 0, 255)) {
    return false;
  }
  noise.voiceMask = static_cast<std::uint8_t>(integerValue);
  if (!readInt(member(value, "clock", path, error), path + ".clock", &integerValue, error, 0, 31)) {
    return false;
  }
  noise.clock = static_cast<std::uint8_t>(integerValue);
  const Json* maskPoints = member(value, "mask_points", path, error);
  if (!readArray(maskPoints, path + ".mask_points", error)) return false;
  for (std::size_t i = 0; i < maskPoints->array.size(); ++i) {
    const std::string itemPath = path + ".mask_points[" + std::to_string(i) + "]";
    HubNoiseMaskPoint point;
    std::int64_t tickValue = 0;
    if (!readInt(member(maskPoints->array[i], "tick", itemPath, error), itemPath + ".tick",
                 &tickValue, error, 0, (1ll << 40)) ||
        !readInt(member(maskPoints->array[i], "voice_mask", itemPath, error), itemPath + ".voice_mask",
                 &integerValue, error, 0, 255)) {
      return false;
    }
    point.tick = static_cast<std::int32_t>(tickValue);
    point.voiceMask = static_cast<std::uint8_t>(integerValue);
    noise.maskPoints.push_back(point);
  }
  const Json* clockPoints = member(value, "clock_points", path, error);
  if (!readArray(clockPoints, path + ".clock_points", error)) return false;
  for (std::size_t i = 0; i < clockPoints->array.size(); ++i) {
    const std::string itemPath = path + ".clock_points[" + std::to_string(i) + "]";
    HubNoiseClockPoint point;
    std::int64_t tickValue = 0;
    if (!readInt(member(clockPoints->array[i], "tick", itemPath, error), itemPath + ".tick",
                 &tickValue, error, 0, (1ll << 40)) ||
        !readInt(member(clockPoints->array[i], "clock", itemPath, error), itemPath + ".clock",
                 &integerValue, error, 0, 31)) {
      return false;
    }
    point.tick = static_cast<std::int32_t>(tickValue);
    point.clock = static_cast<std::uint8_t>(integerValue);
    noise.clockPoints.push_back(point);
  }
  *out = std::move(noise);
  return true;
}

bool readPitchModulation(const Json& value, const std::string& path,
                         std::optional<HubPitchModState>* out, std::string* error) {
  if (value.type == Json::Type::Null) {
    out->reset();
    return true;
  }
  if (value.type != Json::Type::Object) return fail(error, path, "expected an object or null");
  HubPitchModState pmon;
  std::int64_t integerValue = 0;
  if (!readInt(member(value, "voice_mask", path, error), path + ".voice_mask", &integerValue, error, 0,
               255)) {
    return false;
  }
  pmon.voiceMask = static_cast<std::uint8_t>(integerValue);
  const Json* maskPoints = member(value, "mask_points", path, error);
  if (!readArray(maskPoints, path + ".mask_points", error)) return false;
  for (std::size_t i = 0; i < maskPoints->array.size(); ++i) {
    const std::string itemPath = path + ".mask_points[" + std::to_string(i) + "]";
    HubPitchModMaskPoint point;
    std::int64_t tickValue = 0;
    if (!readInt(member(maskPoints->array[i], "tick", itemPath, error), itemPath + ".tick",
                 &tickValue, error, 0, (1ll << 40)) ||
        !readInt(member(maskPoints->array[i], "voice_mask", itemPath, error), itemPath + ".voice_mask",
                 &integerValue, error, 0, 255)) {
      return false;
    }
    point.tick = static_cast<std::int32_t>(tickValue);
    point.voiceMask = static_cast<std::uint8_t>(integerValue);
    pmon.maskPoints.push_back(point);
  }
  *out = std::move(pmon);
  return true;
}

bool readTrack(const Json& object, const std::string& path, HubTrack* out, std::string* error) {
  std::int64_t integerValue = 0;
  if (!readInt(member(object, "id", path, error), path + ".id", &integerValue, error, 0, 1024)) {
    return false;
  }
  out->id = static_cast<int>(integerValue);
  if (!readString(member(object, "name", path, error), path + ".name", &out->name, error)) return false;
  if (!readString(member(object, "voice_kind", path, error), path + ".voice_kind", &out->voiceKind,
                  error)) {
    return false;
  }
  if (out->voiceKind != "melodic" && out->voiceKind != "percussion") {
    return fail(error, path + ".voice_kind", "expected 'melodic' or 'percussion'");
  }
  if (!readInt(member(object, "end_tick", path, error), path + ".end_tick", &integerValue, error, 0,
               (1ll << 40))) {
    return false;
  }
  out->endTick = static_cast<std::int32_t>(integerValue);
  const Json* notes = member(object, "notes", path, error);
  if (!readArray(notes, path + ".notes", error)) return false;
  for (std::size_t i = 0; i < notes->array.size(); ++i) {
    const std::string itemPath = path + ".notes[" + std::to_string(i) + "]";
    HubNote note;
    if (!readInt(member(notes->array[i], "start_tick", itemPath, error), itemPath + ".start_tick",
                 &integerValue, error, 0, (1ll << 40))) {
      return false;
    }
    note.startTick = static_cast<std::int32_t>(integerValue);
    if (!readInt(member(notes->array[i], "duration_ticks", itemPath, error),
                 itemPath + ".duration_ticks", &integerValue, error, 0, (1ll << 40)) ||
        !readDouble(member(notes->array[i], "pitch", itemPath, error), itemPath + ".pitch", &note.pitch,
                    error) ||
        !readDouble(member(notes->array[i], "velocity", itemPath, error), itemPath + ".velocity",
                    &note.velocity, error)) {
      return false;
    }
    note.durationTicks = static_cast<std::int32_t>(integerValue);
    // `slur` IS OPTIONAL ON READ (see HubNote::slurred): an older document makes no claim.
    if (const Json* slur = notes->array[i].find("slur"); slur != nullptr) {
      if (!readBool(slur, itemPath + ".slur", &note.slurred, error)) return false;
    }
    out->notes.push_back(note);
  }
  // `programs` IS OPTIONAL ON READ (schema v1 added it; docs/189 P2): a v0 document has no such key and must
  // keep loading, so absence is "the source stated no program assignment", never a parse failure.
  if (const Json* programs = object.find("programs"); programs != nullptr) {
    if (!readArray(programs, path + ".programs", error)) return false;
    for (std::size_t i = 0; i < programs->array.size(); ++i) {
      const std::string itemPath = path + ".programs[" + std::to_string(i) + "]";
      HubProgramChange change;
      if (!readInt(member(programs->array[i], "tick", itemPath, error), itemPath + ".tick", &integerValue,
                   error, 0, (1ll << 40))) {
        return false;
      }
      change.tick = static_cast<std::int32_t>(integerValue);
      if (!readInt(member(programs->array[i], "program", itemPath, error), itemPath + ".program",
                   &integerValue, error, -1, 255)) {
        return false;
      }
      change.program = static_cast<int>(integerValue);
      if (!readString(member(programs->array[i], "instrument_id", itemPath, error),
                      itemPath + ".instrument_id", &change.instrumentId, error)) {
        return false;
      }
      out->programs.push_back(std::move(change));
    }
  }
  const Json* controls = member(object, "controls", path, error);
  if (!readArray(controls, path + ".controls", error)) return false;
  for (std::size_t i = 0; i < controls->array.size(); ++i) {
    const std::string itemPath = path + ".controls[" + std::to_string(i) + "]";
    HubControlPoint control;
    std::string param;
    if (!readInt(member(controls->array[i], "tick", itemPath, error), itemPath + ".tick", &integerValue,
                 error, 0, (1ll << 40))) {
      return false;
    }
    control.tick = static_cast<std::int32_t>(integerValue);
    if (!readString(member(controls->array[i], "param", itemPath, error), itemPath + ".param", &param,
                    error)) {
      return false;
    }
    const auto parsed = hubLevelParamFromName(param);
    if (!parsed.has_value()) return fail(error, itemPath + ".param", "unknown control '" + param + "'");
    control.param = *parsed;
    if (!readDouble(member(controls->array[i], "value", itemPath, error), itemPath + ".value",
                    &control.value, error) ||
        !readInt(member(controls->array[i], "fade_ticks", itemPath, error), itemPath + ".fade_ticks",
                 &integerValue, error, 0, 100000)) {
      return false;
    }
    control.fadeTicks = static_cast<int>(integerValue);
    out->controls.push_back(control);
  }
  const Json* effects = member(object, "effects", path, error);
  if (effects == nullptr) return false;
  const std::string effectsPath = path + ".effects";
  const Json* vibratos = member(*effects, "vibrato", effectsPath, error);
  if (!readArray(vibratos, effectsPath + ".vibrato", error)) return false;
  for (std::size_t i = 0; i < vibratos->array.size(); ++i) {
    const std::string itemPath = effectsPath + ".vibrato[" + std::to_string(i) + "]";
    HubVibrato vibrato;
    if (!readInt(member(vibratos->array[i], "tick", itemPath, error), itemPath + ".tick", &integerValue,
                 error, 0, (1ll << 40)) ||
        !readDouble(member(vibratos->array[i], "rate_hz", itemPath, error), itemPath + ".rate_hz",
                    &vibrato.rateHz, error) ||
        !readDouble(member(vibratos->array[i], "depth_cents", itemPath, error),
                    itemPath + ".depth_cents", &vibrato.depthCents, error)) {
      return false;
    }
    vibrato.tick = static_cast<std::int32_t>(integerValue);
    if (!readInt(member(vibratos->array[i], "delay_ticks", itemPath, error), itemPath + ".delay_ticks",
                 &integerValue, error, 0, 100000)) {
      return false;
    }
    vibrato.delayTicks = static_cast<int>(integerValue);
    if (!readInt(member(vibratos->array[i], "shape", itemPath, error), itemPath + ".shape",
                 &integerValue, error, 0, 255)) {
      return false;
    }
    vibrato.shape = static_cast<int>(integerValue);
    out->vibratos.push_back(vibrato);
  }
  const Json* slides = member(*effects, "pitch_slide", effectsPath, error);
  if (!readArray(slides, effectsPath + ".pitch_slide", error)) return false;
  for (std::size_t i = 0; i < slides->array.size(); ++i) {
    const std::string itemPath = effectsPath + ".pitch_slide[" + std::to_string(i) + "]";
    HubPitchSlide slide;
    if (!readInt(member(slides->array[i], "tick", itemPath, error), itemPath + ".tick", &integerValue,
                 error, 0, (1ll << 40))) {
      return false;
    }
    slide.tick = static_cast<std::int32_t>(integerValue);
    if (!readInt(member(slides->array[i], "duration_ticks", itemPath, error),
                 itemPath + ".duration_ticks", &integerValue, error, 0, (1ll << 40)) ||
        !readDouble(member(slides->array[i], "end_pitch", itemPath, error), itemPath + ".end_pitch",
                    &slide.endPitch, error)) {
      return false;
    }
    slide.durationTicks = static_cast<std::int32_t>(integerValue);
    out->slides.push_back(slide);
  }
  const Json* envelopes = member(*effects, "adsr", effectsPath, error);
  if (!readArray(envelopes, effectsPath + ".adsr", error)) return false;
  for (std::size_t i = 0; i < envelopes->array.size(); ++i) {
    const std::string itemPath = effectsPath + ".adsr[" + std::to_string(i) + "]";
    HubAdsrLane envelope;
    if (!readInt(member(envelopes->array[i], "tick", itemPath, error), itemPath + ".tick",
                 &integerValue, error, 0, (1ll << 40))) {
      return false;
    }
    envelope.tick = static_cast<std::int32_t>(integerValue);
    if (!readDouble(member(envelopes->array[i], "attack_seconds", itemPath, error),
                    itemPath + ".attack_seconds", &envelope.attackSeconds, error) ||
        !readDouble(member(envelopes->array[i], "decay_seconds", itemPath, error),
                    itemPath + ".decay_seconds", &envelope.decaySeconds, error) ||
        !readDouble(member(envelopes->array[i], "sustain_level", itemPath, error),
                    itemPath + ".sustain_level", &envelope.sustainLevel, error) ||
        !readDouble(member(envelopes->array[i], "release_seconds", itemPath, error),
                    itemPath + ".release_seconds", &envelope.releaseSeconds, error) ||
        !readBool(member(envelopes->array[i], "exponential_attack", itemPath, error),
                  itemPath + ".exponential_attack", &envelope.exponentialAttack, error)) {
      return false;
    }
    if (const Json* sustainDecay = envelopes->array[i].find("sustain_decay_seconds"); sustainDecay != nullptr) {
      if (!readDouble(sustainDecay, itemPath + ".sustain_decay_seconds", &envelope.sustainDecaySeconds, error)) {
        return false;
      }
    }
    if (const Json* linearRelease = envelopes->array[i].find("linear_release"); linearRelease != nullptr) {
      if (!readBool(linearRelease, itemPath + ".linear_release", &envelope.linearRelease, error)) {
        return false;
      }
    }
    out->envelopes.push_back(envelope);
  }
  // `pan_lfo` IS OPTIONAL ON READ (it reached the schema after the first written hubs): absence means the source
  // stated no pan LFO, never a parse failure.
  if (const Json* panLfos = effects->find("pan_lfo"); panLfos != nullptr) {
    if (!readArray(panLfos, effectsPath + ".pan_lfo", error)) return false;
    for (std::size_t i = 0; i < panLfos->array.size(); ++i) {
      const std::string itemPath = effectsPath + ".pan_lfo[" + std::to_string(i) + "]";
      HubPanLfo lfo;
      if (!readInt(member(panLfos->array[i], "tick", itemPath, error), itemPath + ".tick", &integerValue,
                   error, 0, (1ll << 40))) {
        return false;
      }
      lfo.tick = static_cast<std::int32_t>(integerValue);
      if (!readDouble(member(panLfos->array[i], "rate_hz", itemPath, error), itemPath + ".rate_hz",
                      &lfo.rateHz, error) ||
          !readDouble(member(panLfos->array[i], "depth", itemPath, error), itemPath + ".depth", &lfo.depth,
                      error)) {
        return false;
      }
      if (const Json* shape = panLfos->array[i].find("shape"); shape != nullptr) {
        if (!readInt(shape, itemPath + ".shape", &integerValue, error, 0, 255)) return false;
        lfo.shape = static_cast<int>(integerValue);
      }
      out->panLfos.push_back(lfo);
    }
  }
  // `filter` IS OPTIONAL ON READ (it reached the schema after the first written hubs): absence means the source
  // drove no filter, never a parse failure. `cutoff_hz` and `fade_ticks` are optional the same way.
  if (const Json* filters = effects->find("filter"); filters != nullptr) {
    if (!readArray(filters, effectsPath + ".filter", error)) return false;
    for (std::size_t i = 0; i < filters->array.size(); ++i) {
      const std::string itemPath = effectsPath + ".filter[" + std::to_string(i) + "]";
      HubFilterPoint filter;
      if (!readInt(member(filters->array[i], "tick", itemPath, error), itemPath + ".tick", &integerValue,
                   error, 0, (1ll << 40))) {
        return false;
      }
      filter.tick = static_cast<std::int32_t>(integerValue);
      if (!readDouble(member(filters->array[i], "cutoff_semitones", itemPath, error),
                      itemPath + ".cutoff_semitones", &filter.cutoffSemitones, error) ||
          !readDouble(member(filters->array[i], "resonance", itemPath, error), itemPath + ".resonance",
                      &filter.resonance, error) ||
          !readBool(member(filters->array[i], "enabled", itemPath, error), itemPath + ".enabled",
                    &filter.enabled, error)) {
        return false;
      }
      if (const Json* hz = filters->array[i].find("cutoff_hz"); hz != nullptr) {
        if (!readDouble(hz, itemPath + ".cutoff_hz", &filter.cutoffHz, error)) return false;
      }
      if (const Json* fade = filters->array[i].find("fade_ticks"); fade != nullptr) {
        if (!readInt(fade, itemPath + ".fade_ticks", &integerValue, error, 0, (1ll << 20))) return false;
        filter.fadeTicks = static_cast<int>(integerValue);
      }
      out->filters.push_back(filter);
    }
  }
  // `priorities` IS OPTIONAL ON READ (it reached the schema after the first written hubs): absence means the
  // source stated no note-allocation priority, never a parse failure.
  if (const Json* priorities = effects->find("priorities"); priorities != nullptr) {
    if (!readArray(priorities, effectsPath + ".priorities", error)) return false;
    for (std::size_t i = 0; i < priorities->array.size(); ++i) {
      const std::string itemPath = effectsPath + ".priorities[" + std::to_string(i) + "]";
      HubPriorityPoint point;
      if (!readInt(member(priorities->array[i], "tick", itemPath, error), itemPath + ".tick",
                   &integerValue, error, 0, (1ll << 40))) {
        return false;
      }
      point.tick = static_cast<std::int32_t>(integerValue);
      if (!readInt(member(priorities->array[i], "priority", itemPath, error), itemPath + ".priority",
                   &integerValue, error, 0, 15)) {
        return false;
      }
      point.priority = static_cast<int>(integerValue);
      if (!readInt(member(priorities->array[i], "release_priority", itemPath, error),
                   itemPath + ".release_priority", &integerValue, error, 0, 15)) {
        return false;
      }
      point.releasePriority = static_cast<int>(integerValue);
      out->priorities.push_back(point);
    }
  }
  return true;
}

bool readInstrument(const Json& object, const std::string& path, HubInstrument* out,
                    std::string* error) {
  if (!readString(member(object, "id", path, error), path + ".id", &out->id, error) ||
      !readString(member(object, "name", path, error), path + ".name", &out->name, error)) {
    return false;
  }
  std::string kind;
  if (!readString(member(object, "kind", path, error), path + ".kind", &kind, error)) return false;
  if (kind == "drum") {
    out->kind = HubInstrument::Kind::Drum;
  } else if (kind == "melodic") {
    out->kind = HubInstrument::Kind::Melodic;
  } else {
    return fail(error, path + ".kind", "unknown instrument kind '" + kind + "'");
  }
  const Json* gm = member(object, "gm", path, error);
  if (gm == nullptr) return false;
  std::int64_t integerValue = 0;
  if (!readInt(member(*gm, "bank", path + ".gm", error), path + ".gm.bank", &integerValue, error, -1,
               255)) {
    return false;
  }
  out->gmBank = static_cast<int>(integerValue);
  if (!readInt(member(*gm, "patch", path + ".gm", error), path + ".gm.patch", &integerValue, error, -1,
               255)) {
    return false;
  }
  out->gmPatch = static_cast<int>(integerValue);
  const Json* regions = member(object, "regions", path, error);
  if (!readArray(regions, path + ".regions", error)) return false;
  for (std::size_t i = 0; i < regions->array.size(); ++i) {
    const std::string itemPath = path + ".regions[" + std::to_string(i) + "]";
    HubRegion region;
    if (!readInt(member(regions->array[i], "low_key", itemPath, error), itemPath + ".low_key",
                 &integerValue, error, 0, 127)) {
      return false;
    }
    region.lowKey = static_cast<int>(integerValue);
    if (!readInt(member(regions->array[i], "high_key", itemPath, error), itemPath + ".high_key",
                 &integerValue, error, 0, 127) ||
        !readString(member(regions->array[i], "sample", itemPath, error), itemPath + ".sample",
                    &region.sample, error) ||
        !readDouble(member(regions->array[i], "volume", itemPath, error), itemPath + ".volume",
                    &region.volume, error)) {
      return false;
    }
    region.highKey = static_cast<int>(integerValue);
    // `pitch_ratio` IS OPTIONAL ON READ (docs/194 §194.7): a hub written before it was serialised states no
    // ratio, and the honest reading is the field's own neutral 1.0.
    if (const Json* ratio = regions->array[i].find("pitch_ratio"); ratio != nullptr) {
      if (!readDouble(ratio, itemPath + ".pitch_ratio", &region.pitchRatio, error)) return false;
      if (!(region.pitchRatio > 0.0)) region.pitchRatio = 1.0;
    }
    if (!readOptionalDouble(member(regions->array[i], "pan", itemPath, error), itemPath + ".pan",
                            &region.pan, error) ||
        !readOptionalInt(member(regions->array[i], "reverb", itemPath, error),
                         itemPath + ".reverb", &region.reverb, error)) {
      return false;
    }
    // THE VELOCITY WINDOW IS OPTIONAL ON READ, like `pitch_ratio`: a hub written before the field existed states
    // none, and the honest reading is ONE LAYER covering every velocity (the field's own neutral). Present values
    // are clamped to the MIDI range and ordered, so a malformed pair cannot invert the window.
    if (const Json* low = regions->array[i].find("velocity_low"); low != nullptr) {
      std::int64_t value = 0;
      if (!readInt(low, itemPath + ".velocity_low", &value, error, 0, 127)) return false;
      region.velocityLow = static_cast<int>(value);
    }
    if (const Json* high = regions->array[i].find("velocity_high"); high != nullptr) {
      std::int64_t value = 0;
      if (!readInt(high, itemPath + ".velocity_high", &value, error, 0, 127)) return false;
      region.velocityHigh = static_cast<int>(value);
    }
    if (region.velocityHigh < region.velocityLow) region.velocityHigh = region.velocityLow;
    out->regions.push_back(region);
  }
  const Json* drums = member(object, "drum_records", path, error);
  if (!readArray(drums, path + ".drum_records", error)) return false;
  for (std::size_t i = 0; i < drums->array.size(); ++i) {
    const std::string itemPath = path + ".drum_records[" + std::to_string(i) + "]";
    HubDrumRecord record;
    std::int64_t key = 0;
    if (!readInt(member(drums->array[i], "key", itemPath, error), itemPath + ".key", &key, error, 0,
                 127)) {
      return false;
    }
    record.key = static_cast<int>(key);
    std::int64_t relUnity = 0;
    if (!readString(member(drums->array[i], "sample", itemPath, error), itemPath + ".sample",
                    &record.sample, error) ||
        !readInt(drums->array[i].find("rel_unity_key"), itemPath + ".rel_unity_key", &relUnity, error, 0,
                 127)) {
      return false;
    }
    record.relUnityKey = static_cast<int>(relUnity);
    if (!readInt(member(drums->array[i], "volume", itemPath, error), itemPath + ".volume", &integerValue,
                 error, 0, 255)) {
      return false;
    }
    record.volume = static_cast<int>(integerValue);
    if (!readOptionalDouble(member(drums->array[i], "pan", itemPath, error), itemPath + ".pan",
                            &record.pan, error) ||
        !readOptionalInt(member(drums->array[i], "reverb", itemPath, error), itemPath + ".reverb",
                         &record.reverb, error)) {
      return false;
    }
    out->drumRecords.push_back(record);
  }
  // THE INSTRUMENT'S OWN PITCH-LFO (docs/246 §246.2): optional on read - a hub written before the field
  // existed states none, and the honest reading is the struct default (no instrument vibrato).
  if (const Json* vibrato = object.find("vibrato"); vibrato != nullptr) {
    const std::string vibratoPath = path + ".vibrato";
    if (!readDouble(member(*vibrato, "rate_hz", vibratoPath, error), vibratoPath + ".rate_hz",
                    &out->vibratoRateHz, error) ||
        !readDouble(member(*vibrato, "depth_cents", vibratoPath, error), vibratoPath + ".depth_cents",
                    &out->vibratoDepthCents, error) ||
        !readDouble(member(*vibrato, "delay_seconds", vibratoPath, error), vibratoPath + ".delay_seconds",
                    &out->vibratoDelaySeconds, error)) {
      return false;
    }
  }
  return true;
}

bool readSample(const Json& object, const std::string& path, HubSample* out, std::string* error) {
  if (!readString(member(object, "id", path, error), path + ".id", &out->id, error) ||
      !readString(member(object, "name", path, error), path + ".name", &out->name, error) ||
      !readString(member(object, "encoding", path, error), path + ".encoding", &out->encoding, error)) {
    return false;
  }
  std::int64_t integerValue = 0;
  if (!readInt(member(object, "sample_rate", path, error), path + ".sample_rate", &integerValue, error, 1,
               1000000)) {
    return false;
  }
  out->sampleRate = static_cast<std::uint32_t>(integerValue);
  std::int64_t rootKey = 0;
  std::int64_t tuneCents = 0;
  if (!readInt(member(object, "root_key", path, error), path + ".root_key", &rootKey, error, 0, 127) ||
      !readInt(member(object, "tune_cents", path, error), path + ".tune_cents", &tuneCents, error, -1200,
               1200)) {
    return false;
  }
  out->rootKey = static_cast<int>(rootKey);
  out->tuneCents = static_cast<int>(tuneCents);
  std::int64_t encodedBytes = 0;
  if (!readInt(member(object, "encoded_bytes", path, error), path + ".encoded_bytes", &encodedBytes,
               error, 0, (1ll << 40))) {
    return false;
  }
  out->encodedBytes = static_cast<std::uint32_t>(encodedBytes);
  const Json* loop = member(object, "loop", path, error);
  if (loop == nullptr) return false;
  std::int64_t loopValue = 0;
  if (!readInt(member(*loop, "start", path + ".loop", error), path + ".loop.start", &loopValue, error, 0,
               (1ll << 40)) ||
      !readInt(member(*loop, "end", path + ".loop", error), path + ".loop.end", &loopValue, error, 0,
               (1ll << 40)) ||
      !readBool(member(*loop, "repeat", path + ".loop", error), path + ".loop.repeat", &out->loop.repeat,
                error)) {
    return false;
  }
  // Re-read the two loop offsets cleanly (the strict reads above validated types and ranges).
  std::int64_t start = 0;
  std::int64_t end = 0;
  if (!readInt(loop->find("start"), path + ".loop.start", &start, error, 0, (1ll << 40)) ||
      !readInt(loop->find("end"), path + ".loop.end", &end, error, 0, (1ll << 40))) {
    return false;
  }
  out->loop.start = static_cast<std::uint32_t>(start);
  out->loop.end = static_cast<std::uint32_t>(end);
  if (!readString(member(object, "data_ref", path, error), path + ".data_ref", &out->dataRef, error)) {
    return false;
  }
  if (const Json* storedRate = object.find("stored_rate_hz"); storedRate != nullptr) {
    std::int64_t rate = 0;
    if (!readInt(storedRate, path + ".stored_rate_hz", &rate, error, 0, 1000000)) return false;
    out->storedRateHz = static_cast<std::uint32_t>(rate);
  }
  return true;
}

}  // namespace

const char* hubLoopKindName(HubLoopKind kind) noexcept {
  switch (kind) {
    case HubLoopKind::None: return "none";
    case HubLoopKind::Infinite: return "infinite";
    case HubLoopKind::Counted: return "counted";
  }
  return kUnknown;
}

std::optional<HubLoopKind> hubLoopKindFromName(const std::string& name) {
  if (name == "none") return HubLoopKind::None;
  if (name == "infinite") return HubLoopKind::Infinite;
  if (name == "counted") return HubLoopKind::Counted;
  return std::nullopt;
}

const char* hubLevelParamName(HubLevelParam param) noexcept {
  switch (param) {
    case HubLevelParam::Volume: return "volume";
    case HubLevelParam::Expression: return "expression";
    case HubLevelParam::Pan: return "pan";
    case HubLevelParam::ReverbSend: return "reverb_send";
  }
  return kUnknown;
}

std::optional<HubLevelParam> hubLevelParamFromName(const std::string& name) {
  if (name == "volume") return HubLevelParam::Volume;
  if (name == "expression") return HubLevelParam::Expression;
  if (name == "pan") return HubLevelParam::Pan;
  if (name == "reverb_send") return HubLevelParam::ReverbSend;
  return std::nullopt;
}

std::optional<std::string> hubScoreToJson(const HubScore& score, std::string* error) {
  if (score.schemaVersion != kHubSchemaVersion) {
    if (error != nullptr) {
      *error = "Hub JSON: this build writes schema version " + std::to_string(kHubSchemaVersion) +
               ", the score says " + std::to_string(score.schemaVersion);
    }
    return std::nullopt;
  }
  std::vector<Json> tracks;
  tracks.reserve(score.tracks.size());
  for (const HubTrack& track : score.tracks) tracks.push_back(writeTrack(track));
  std::vector<Json> instruments;
  instruments.reserve(score.instruments.size());
  for (const HubInstrument& instrument : score.instruments) instruments.push_back(writeInstrument(instrument));
  std::vector<Json> samples;
  samples.reserve(score.samples.size());
  for (const HubSample& sample : score.samples) samples.push_back(writeSample(sample));
  std::vector<Json> fidelity;
  fidelity.reserve(score.fidelity.size());
  for (const HubFidelityEntry& entry : score.fidelity) fidelity.push_back(writeFidelity(entry));
  std::vector<std::pair<std::string, Json>> rootFields{
      {"hub_version", integer(kHubSchemaVersion)},
      {"provenance", writeProvenance(score.provenance)},
      {"timing", writeTiming(score.timing)},
      {"echo", score.echo.has_value() ? writeEcho(*score.echo) : Json::null()},
      {"tracks", Json::arrayValue(std::move(tracks))},
      {"instruments", Json::arrayValue(std::move(instruments))},
      {"samples", Json::arrayValue(std::move(samples))},
      {"fidelity", Json::arrayValue(std::move(fidelity))},
  };
  // Written only when the source actually states the squared law, so every existing hub document stays
  // byte-identical.
  if (score.velocitySquared) {
    rootFields.emplace_back("velocity_squared", Json::booleanValue(true));
  }
  // Written only when the source states an S-DSP noise routing, so every existing hub document keeps
  // its exact byte image (the field is optional in the reader too).
  if (score.noise.has_value()) {
    rootFields.emplace_back("noise", writeNoise(*score.noise));
  }
  if (score.pitchModulation.has_value()) {
    rootFields.emplace_back("pitch_modulation", writePitchModulation(*score.pitchModulation));
  }
  const Json root = Json::objectValue(std::move(rootFields));
  return detail::writeJson(root);
}

std::optional<HubScore> hubScoreFromJson(const std::string& json, std::string* error) {
  const auto parsed = detail::parseJson(json, error);
  if (!parsed.has_value()) return std::nullopt;
  if (parsed->type != Json::Type::Object) {
    if (error != nullptr) *error = "Hub JSON: the document root must be an object";
    return std::nullopt;
  }
  std::int64_t version = 0;
  if (!readInt(parsed->find("hub_version"), "hub_version", &version, error, 0, 1000)) {
    return std::nullopt;
  }
  if (version < kHubOldestReadableSchemaVersion || version > kHubSchemaVersion) {
    if (error != nullptr) {
      *error = "Hub JSON: unsupported schema version " + std::to_string(version) + " (this build reads " +
               std::to_string(kHubOldestReadableSchemaVersion) + ".." + std::to_string(kHubSchemaVersion) +
               ")";
    }
    return std::nullopt;
  }
  HubScore score;
  score.schemaVersion = static_cast<int>(version);
  const Json* provenance = member(*parsed, "provenance", "root", error);
  if (provenance == nullptr) return std::nullopt;
  if (!readProvenance(*provenance, "provenance", &score.provenance, error)) return std::nullopt;
  const Json* timing = member(*parsed, "timing", "root", error);
  if (timing == nullptr) return std::nullopt;
  if (!readTiming(*timing, "timing", &score.timing, error)) return std::nullopt;
  if (const Json* velocitySquared = parsed->find("velocity_squared"); velocitySquared != nullptr) {
    if (!readBool(velocitySquared, "velocity_squared", &score.velocitySquared, error)) return std::nullopt;
  }
  const Json* echo = member(*parsed, "echo", "root", error);
  if (echo == nullptr) return std::nullopt;
  if (!readEcho(*echo, "echo", &score.echo, error)) return std::nullopt;
  if (const Json* noise = parsed->find("noise"); noise != nullptr && noise->type != Json::Type::Null) {
    if (!readNoise(*noise, "noise", &score.noise, error)) return std::nullopt;
  }
  if (const Json* pmon = parsed->find("pitch_modulation");
      pmon != nullptr && pmon->type != Json::Type::Null) {
    if (!readPitchModulation(*pmon, "pitch_modulation", &score.pitchModulation, error)) {
      return std::nullopt;
    }
  }
  const Json* tracks = member(*parsed, "tracks", "root", error);
  if (!readArray(tracks, "tracks", error)) return std::nullopt;
  for (std::size_t i = 0; i < tracks->array.size(); ++i) {
    HubTrack track;
    if (!readTrack(tracks->array[i], "tracks[" + std::to_string(i) + "]", &track, error)) {
      return std::nullopt;
    }
    score.tracks.push_back(std::move(track));
  }
  const Json* instruments = member(*parsed, "instruments", "root", error);
  if (!readArray(instruments, "instruments", error)) return std::nullopt;
  for (std::size_t i = 0; i < instruments->array.size(); ++i) {
    HubInstrument instrument;
    if (!readInstrument(instruments->array[i], "instruments[" + std::to_string(i) + "]", &instrument,
                        error)) {
      return std::nullopt;
    }
    score.instruments.push_back(std::move(instrument));
  }
  const Json* samples = member(*parsed, "samples", "root", error);
  if (!readArray(samples, "samples", error)) return std::nullopt;
  for (std::size_t i = 0; i < samples->array.size(); ++i) {
    HubSample sample;
    if (!readSample(samples->array[i], "samples[" + std::to_string(i) + "]", &sample, error)) {
      return std::nullopt;
    }
    score.samples.push_back(std::move(sample));
  }
  const Json* fidelity = member(*parsed, "fidelity", "root", error);
  if (!readArray(fidelity, "fidelity", error)) return std::nullopt;
  for (std::size_t i = 0; i < fidelity->array.size(); ++i) {
    const std::string itemPath = "fidelity[" + std::to_string(i) + "]";
    HubFidelityEntry entry;
    if (!readString(member(fidelity->array[i], "target", itemPath, error), itemPath + ".target",
                    &entry.target, error) ||
        !readString(member(fidelity->array[i], "family", itemPath, error), itemPath + ".family",
                    &entry.family, error) ||
        !readString(member(fidelity->array[i], "field", itemPath, error), itemPath + ".field",
                    &entry.field, error) ||
        !readString(member(fidelity->array[i], "support", itemPath, error), itemPath + ".support",
                    &entry.support, error) ||
        !readString(member(fidelity->array[i], "reason", itemPath, error), itemPath + ".reason",
                    &entry.reason, error)) {
      return std::nullopt;
    }
    const std::string& support = entry.support;
    if (support != "native" && support != "translated" && support != "approximated" &&
        support != "baked" && support != "dropped") {
      if (error != nullptr) {
        *error = "Hub JSON: " + itemPath + ".support: unknown support '" + support + "'";
      }
      return std::nullopt;
    }
    score.fidelity.push_back(std::move(entry));
  }
  return score;
}

}  // namespace akseq::hub
