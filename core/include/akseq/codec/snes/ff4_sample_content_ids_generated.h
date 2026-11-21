// Akao Sequencer - FF4 cartridge sample CONTENT IDS.
// GENERATED-PROVENANCE generator-sha256=912d755a83c8bf003320e9360d7f808f36d74aa9db19ba7c7246140cf9c0279a generators=tools/make_ff4_sample_content_ids.py
// tools/make_ff4_sample_content_ids.py from FF4SNES/Final Fantasy IV (Japan).sfc.
//
// DO NOT EDIT. Regenerate with: python tools/make_ff4_sample_content_ids.py
//
// WHAT IT IS. One (length, FNV-1a 64) key per cartridge instrument sample (ids 1..22),
// computed over the sample's whole BRR stream exactly as the cartridge stores it (`u16`
// byte length at the pointer, then the blocks). A `.spc` does not name its samples: the
// driver's runtime record table at ARAM `$1F00` holds BRR start/loop pairs only. Walking a
// record from its start to its END-flagged block and fingerprinting those bytes recovers
// the CARTRIDGE SAMPLE ID the record holds, so the bank builder can give the row the
// game's own name (`library/banks/ff4.names.json`) instead of `Sample NN`.
//
// MEASURED. 414 of the 521 non-empty records across the 67 snapshots in FF4SNES/ match a
// row exactly; the ids they resolve to are the documented per-song manifests (The
// Prelude's records 0-2 -> 4, 1, 7 per docs/24 section 4 and docs/108). The records that
// match nothing are the PREVIOUS song's leftovers -- the APU's record table is not
// cleared between songs -- and they stay unnamed by design.
//
// A ROW IS IDENTIFIED ONLY WHEN LENGTH AND FINGERPRINT BOTH MATCH AND THE HIT IS UNIQUE.
// The generator refuses two rows that share a key, so a false identity needs a 64-bit
// collision against a same-length row.
//
// Sample bytes sha256 (all 22, in id order): b7fbada3f33c50e1dbec13e9f6055695e0bd6c5ee48e69f4fecf22a9f690505e
#pragma once

#include <cstddef>
#include <cstdint>

namespace akseq::codec::snes {

struct Ff4SampleContentId {
  std::uint16_t lengthBytes = 0;
  std::uint64_t fnv1a64 = 0;
};

// IN SAMPLE-ID ORDER: position p names sample id p + 1.
inline constexpr std::size_t kFf4SampleContentIdCount = 22;

inline constexpr Ff4SampleContentId kFf4SampleContentIds[22] = {
    { 6048u, 0x03CFAB576B24971CULL},  // sample id 1
    {  270u, 0x5881841BC1E52BD8ULL},  // sample id 2
    {  774u, 0x3884153779682B8AULL},  // sample id 3
    { 9009u, 0x4B2995D4BD025681ULL},  // sample id 4
    { 2880u, 0x1F044BD7CBB65576ULL},  // sample id 5
    {  432u, 0x26123DCD11D048DDULL},  // sample id 6
    {  387u, 0xFD2612972CB5A548ULL},  // sample id 7
    { 7884u, 0xD2D3E3579088079AULL},  // sample id 8
    { 1512u, 0xFEAEC2A6CA5EFD16ULL},  // sample id 9
    { 9009u, 0x3E098A7C0DF294E9ULL},  // sample id 10
    { 5364u, 0xFC1A412C06E24134ULL},  // sample id 11
    { 3942u, 0x21244C9D95F8AB16ULL},  // sample id 12
    { 1359u, 0x624617C3AA714F4AULL},  // sample id 13
    { 4788u, 0x51BB4E81CE5ADDD1ULL},  // sample id 14
    { 4788u, 0x6EA5E9F7C513C78FULL},  // sample id 15
    { 4869u, 0x2B155AFDFAAA4E3FULL},  // sample id 16
    { 1971u, 0xD144E2B02862AFE3ULL},  // sample id 17
    { 2259u, 0x35B6260FB28718A3ULL},  // sample id 18
    { 1134u, 0x13F336C28F69DE3FULL},  // sample id 19
    { 1863u, 0x8CD5EAA6E41AEBAAULL},  // sample id 20
    { 3942u, 0x73203EDB39841A7EULL},  // sample id 21
    { 1395u, 0xF9EA3DD67694B36CULL},  // sample id 22
};

}  // namespace akseq::codec::snes
