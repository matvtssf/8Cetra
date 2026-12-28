// THE RELEASE FEED: WHAT A "NEW VERSION EXISTS" ANSWER IS MADE OF (docs/146).
//
// The updater reads the GitHub Releases API's latest release (a public repository, because a private one's
// releases cannot be read by a shipped client without shipping a token). This module is the pure half: it
// parses that answer, compares versions, and decides whether the user should be offered the build. Nothing
// here talks to the network or touches the filesystem, so the whole decision is testable with fixtures.
//
// IT ALSO ACCEPTS A STATIC FEED. A release's assets may carry a files.json manifest; a maintainer testing
// the flow before the repository is public needs a feed they can point at a local file, and a static JSON
// document with `version`/`notes`/`zip_url` is that. Both shapes are parsed here because supporting one
// only would leave the self-update path untestable until launch day.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace akseq::update {

// A three-part version. The project deliberately keeps ONE source of truth in `akseq/version.h`, and this
// struct is only the parsed form of what a tag says; it never becomes the place a version is edited.
struct Version {
  int major = 0;
  int minor = 0;
  int patch = 0;
  bool prerelease = false;
  std::string stage;  // "pre-preview", "beta.1", ... empty for a stable tag

  [[nodiscard]] std::string string() const;   // "0.7.2"
  [[nodiscard]] std::string display() const;  // "0.7.2 (pre-preview)" / "0.8.0"
};

// Accepts the forms that occur in practice: "v0.8.0", "0.7.2", "0.7.2 (pre-preview)",
// "0.8.0-beta.1", "0.8.0+20261024". Rejects anything that is not a version (a tag named "nightly" is not
// one, and must fail loudly rather than compare as 0.0.0).
bool parseVersion(std::string_view text, Version* out);

// Numeric order first, then the stable > prerelease rule for identical numbers, then the stage text. The
// result is the sign of (a - b), like qsort: <0, 0, >0.
int compareVersions(const Version& a, const Version& b);

// The version this binary was compiled with, from akseq/version.h.
[[nodiscard]] Version currentVersion();

struct ReleaseAsset {
  std::string name;
  std::string url;
  std::string sha256;  // lowercase hex, empty when the feed publishes none
  std::uint64_t size = 0;

  [[nodiscard]] bool isZip() const;       // name ends ".zip", case-insensitive
  [[nodiscard]] bool isChecksum() const;  // name ends ".sha256"
  [[nodiscard]] bool isManifest() const;  // name ends "files.json"
};

struct ReleaseInfo {
  std::string tag;       // as published, e.g. "v0.8.0"
  std::string name;      // release title, may be empty
  std::string notes;     // markdown body; shown in the dialog as plain text
  std::string pageUrl;   // the human-facing release page
  Version version;
  bool prerelease = false;
  std::uint64_t publishedUnix = 0;
  std::vector<ReleaseAsset> assets;

  // The package for the platform this updater runs on. A release may list macOS and Windows archives in any
  // order; a lone unlabelled zip is accepted for static feeds, while an archive labelled for another OS is not.
  [[nodiscard]] const ReleaseAsset* zipAsset() const;
  // The `.sha256` belonging to `zipAsset()` by name, so a multi-platform release cannot pair a Windows zip with
  // the macOS checksum merely because the checksum was listed first.
  [[nodiscard]] const ReleaseAsset* checksumAsset() const;
  [[nodiscard]] const ReleaseAsset* manifestAsset() const;
};

// Parses either a GitHub "release" object or the static feed above. `error` names the field/offset that
// made the document unusable; a document that parses but carries no version is an error, because every
// later decision depends on it.
bool parseReleaseFeed(std::string_view body, ReleaseInfo* out, std::string* error);

// The decision, as its own type because "no update" and "update exists but the user skipped it" are
// different outcomes for the UI (silent vs silent-for-now), and a bool would collapse them.
enum class UpdateDecision : std::uint8_t { Newer, UpToDate, Older, Prerelease, Skipped };

[[nodiscard]] const char* decisionName(UpdateDecision decision);

// `allowPrerelease` is the channel switch (a stable install must not be moved to a beta by accident);
// `skippedVersion` suppresses exactly one version -- the one the user pressed "Skip this version" on.
[[nodiscard]] UpdateDecision decideUpdate(const Version& current, const ReleaseInfo& release,
                                          bool allowPrerelease, std::string_view skippedVersion);

// "2026-10-24T22:00:00Z" -> seconds since the Unix epoch, 0 when the text is not an ISO-8601 instant. Only
// used for ordering/logging, so a feed that omits it is not a failure.
[[nodiscard]] std::uint64_t parseIso8601Unix(std::string_view text);

}  // namespace akseq::update
