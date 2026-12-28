// The release feed's parsing and decision logic. See update_feed.h for what this is and why it is pure.

#include "akseq/update/update_feed.h"

#include "akseq/update/json.h"
#include "akseq/version.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace akseq::update {
namespace {

[[nodiscard]] std::string lowerAscii(std::string_view text) {
  std::string out(text);
  for (char& c : out) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return out;
}

[[nodiscard]] std::string_view trim(std::string_view text) {
  std::size_t begin = 0;
  std::size_t end = text.size();
  while (begin < end && (text[begin] == ' ' || text[begin] == '\t' || text[begin] == '\r' || text[begin] == '\n')) {
    ++begin;
  }
  while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r' ||
                         text[end - 1] == '\n')) {
    --end;
  }
  return text.substr(begin, end - begin);
}

[[nodiscard]] bool endsWithNoCase(std::string_view text, std::string_view suffix) {
  if (text.size() < suffix.size()) return false;
  return lowerAscii(text.substr(text.size() - suffix.size())) == lowerAscii(suffix);
}

// A release can carry one package per platform, and GitHub does not promise that the asset list follows
// upload order: v0.8.23 returns the macOS zip before the Windows zip. Picking the first `.zip` therefore
// handed a 33 MB macOS bundle to the Windows updater, which got as far as unpacking before refusing a Qt
// framework symlink. Match the platform the running updater serves, and treat a clearly foreign package as
// unusable rather than a generic fallback -- a static/local feed may still name its single zip anything.
[[nodiscard]] bool isCurrentPlatformPackage(std::string_view name) {
#if defined(_WIN32)
  return endsWithNoCase(name, "-win64.zip");
#elif defined(__APPLE__)
  const std::string lowered = lowerAscii(name);
  return endsWithNoCase(name, ".zip") && lowered.find("-macos") != std::string::npos;
#else
  (void)name;
  return false;
#endif
}

[[nodiscard]] bool isOtherPlatformPackage(std::string_view name) {
  const std::string lowered = lowerAscii(name);
  return lowered.find("-win64") != std::string::npos || lowered.find("-win32") != std::string::npos ||
         lowered.find("-macos") != std::string::npos || lowered.find("-darwin") != std::string::npos ||
         lowered.find("-linux") != std::string::npos;
}

// A version number is what a tag carries; the ceiling keeps a hostile feed from overflowing the parse.
constexpr int kMaxVersionPart = 1000000;

bool parseVersionPart(std::string_view text, std::size_t* pos, int* out) {
  std::size_t index = *pos;
  const std::size_t begin = index;
  long long value = 0;
  while (index < text.size() && text[index] >= '0' && text[index] <= '9') {
    value = value * 10 + (text[index] - '0');
    if (value > kMaxVersionPart) return false;
    ++index;
  }
  if (index == begin) return false;
  *out = static_cast<int>(value);
  *pos = index;
  return true;
}

bool isHex64(std::string_view text) {
  if (text.size() != 64) return false;
  for (const char c : text) {
    const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    if (!hex) return false;
  }
  return true;
}

// GitHub publishes "sha256:<hex>"; older feeds publish a bare hex. Anything else is left empty and the
// installer refuses the download rather than trusting it.
[[nodiscard]] std::string sha256FromDigest(std::string_view digest) {
  const std::string lowered = lowerAscii(digest);
  constexpr std::string_view kPrefix = "sha256:";
  if (lowered.rfind(kPrefix, 0) == 0) {
    const std::string hex = lowered.substr(kPrefix.size());
    return isHex64(hex) ? hex : std::string();
  }
  return isHex64(lowered) ? lowered : std::string();
}

[[nodiscard]] bool isSafeAssetName(std::string_view name) {
  if (name.empty() || name == "." || name == "..") return false;
  if (name.find("..") != std::string_view::npos) return false;
  for (const char c : name) {
    const auto byte = static_cast<unsigned char>(c);
    if (byte < 0x20u || c == '/' || c == '\\' || c == ':') return false;
  }
  return true;
}

[[nodiscard]] std::string basenameOf(std::string_view url) {
  // BOTH SEPARATORS, because a static/local feed names a file and Windows paths use '\\'. Splitting only on '/'
  // made the "name" of a local package the whole absolute path -- and the installer then joined that name onto
  // the download folder, landing back on the source file and failing with "the file is being used by another
  // process". That is exactly how the end-to-end update test failed until this was found.
  const std::size_t slash = url.find_last_of("/\\");
  if (slash == std::string_view::npos) return std::string(url);
  return std::string(url.substr(slash + 1));
}

// --- days-from-civil (Howard Hinnant's algorithm) ------------------------------------------------------
// Used only to put `published_at` on a comparable scale; the decision never depends on wall-clock time.
[[nodiscard]] std::int64_t daysFromCivil(int year, unsigned month, unsigned day) {
  year -= month <= 2 ? 1 : 0;
  const int era = (year >= 0 ? year : year - 399) / 400;
  const unsigned yearOfEra = static_cast<unsigned>(year - era * 400);
  const unsigned dayOfYear = (153u * (month > 2 ? month - 3 : month + 9) + 2u) / 5u + day - 1u;
  const unsigned dayOfEra =
      yearOfEra * 365u + yearOfEra / 4u - yearOfEra / 100u + dayOfYear;
  return static_cast<std::int64_t>(era) * 146097 + static_cast<std::int64_t>(dayOfEra) - 719468;
}

bool readFixedInt(std::string_view text, std::size_t begin, std::size_t count, int* out) {
  if (begin + count > text.size()) return false;
  int value = 0;
  for (std::size_t i = 0; i < count; ++i) {
    const char c = text[begin + i];
    if (c < '0' || c > '9') return false;
    value = value * 10 + (c - '0');
  }
  *out = value;
  return true;
}

}  // namespace

std::string Version::string() const {
  return std::to_string(major) + "." + std::to_string(minor) + "." + std::to_string(patch);
}

std::string Version::display() const {
  return stage.empty() ? string() : string() + " (" + stage + ")";
}

bool parseVersion(std::string_view text, Version* out) {
  if (out == nullptr) return false;
  *out = Version{};
  std::string_view rest = trim(text);
  if (rest.empty()) return false;
  // Tags routinely carry a "v" prefix; the number after it is the version. A lone "v" is not.
  if (rest.size() >= 2 && (rest[0] == 'v' || rest[0] == 'V') && rest[1] >= '0' && rest[1] <= '9') {
    rest.remove_prefix(1);
  }

  std::size_t pos = 0;
  if (!parseVersionPart(rest, &pos, &out->major)) return false;
  if (pos >= rest.size() || rest[pos] != '.') return false;
  ++pos;
  if (!parseVersionPart(rest, &pos, &out->minor)) return false;
  out->patch = 0;
  if (pos < rest.size() && rest[pos] == '.') {
    ++pos;
    if (!parseVersionPart(rest, &pos, &out->patch)) return false;
  }

  std::string_view tail = trim(rest.substr(pos));
  if (tail.empty()) {
    out->stage.clear();
  } else if (tail.front() == '(') {
    if (tail.back() != ')' || tail.size() < 2) return false;
    out->stage = std::string(trim(tail.substr(1, tail.size() - 2)));
  } else if (tail.front() == '-' || tail.front() == '+') {
    out->stage = std::string(trim(tail.substr(1)));
  } else if (tail.front() == ' ') {
    out->stage = std::string(trim(tail));
  } else {
    return false;  // e.g. "1.2.3.4" or "1.2.x" -- not a version this comparison can order
  }
  for (const char c : out->stage) {
    const bool safe = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      c == '.' || c == '-' || c == '_' || c == ' ';
    if (!safe) return false;
  }
  if (out->stage.find("..") != std::string::npos) return false;
  out->prerelease = !out->stage.empty() && out->stage != "release" && out->stage != "stable";
  return true;
}

int compareVersions(const Version& a, const Version& b) {
  if (a.major != b.major) return a.major < b.major ? -1 : 1;
  if (a.minor != b.minor) return a.minor < b.minor ? -1 : 1;
  if (a.patch != b.patch) return a.patch < b.patch ? -1 : 1;
  if (a.prerelease != b.prerelease) return a.prerelease ? -1 : 1;
  if (a.stage == b.stage) return 0;
  return a.stage < b.stage ? -1 : 1;
}

Version currentVersion() {
  Version version;
  version.major = akseq::version::kMajor;
  version.minor = akseq::version::kMinor;
  version.patch = akseq::version::kPatch;
  version.stage = akseq::version::kStage;
  version.prerelease = !version.stage.empty() && version.stage != "release" && version.stage != "stable";
  return version;
}

bool ReleaseAsset::isZip() const { return endsWithNoCase(name, ".zip"); }
bool ReleaseAsset::isChecksum() const { return endsWithNoCase(name, ".sha256"); }
bool ReleaseAsset::isManifest() const { return endsWithNoCase(name, "files.json"); }

const ReleaseAsset* ReleaseInfo::zipAsset() const {
  const ReleaseAsset* onlyZip = nullptr;
  std::size_t zipCount = 0;
  for (const ReleaseAsset& asset : assets) {
    if (!asset.isZip()) continue;
    ++zipCount;
    onlyZip = &asset;
    if (isCurrentPlatformPackage(asset.name)) return &asset;
  }
  // A single unlabelled zip is the static-feed/local-package shape (`payload.zip`). More than one zip with
  // none naming this platform is ambiguous, and a lone archive labelled for another OS is not ours.
  if (zipCount == 1 && onlyZip != nullptr && !isOtherPlatformPackage(onlyZip->name)) return onlyZip;
  return nullptr;
}

const ReleaseAsset* ReleaseInfo::checksumAsset() const {
  const ReleaseAsset* zip = zipAsset();
  if (zip != nullptr) {
    const std::string wanted = zip->name + ".sha256";
    for (const ReleaseAsset& asset : assets) {
      if (asset.isChecksum() && lowerAscii(asset.name) == lowerAscii(wanted)) return &asset;
    }
  }
  return nullptr;
}

const ReleaseAsset* ReleaseInfo::manifestAsset() const {
  for (const ReleaseAsset& asset : assets) {
    if (asset.isManifest()) return &asset;
  }
  return nullptr;
}

bool parseReleaseFeed(std::string_view body, ReleaseInfo* out, std::string* error) {
  if (error != nullptr) error->clear();
  if (out == nullptr) {
    if (error != nullptr) *error = "feed: no destination";
    return false;
  }
  *out = ReleaseInfo{};

  JsonValue root;
  std::string parseError;
  if (!parseJson(body, &root, &parseError)) {
    if (error != nullptr) *error = parseError;
    return false;
  }
  if (!root.isObject()) {
    if (error != nullptr) *error = "feed: the document is not a JSON object";
    return false;
  }

  std::string tag;
  if (!root.findString("tag_name", &tag) && !root.findString("tag", &tag) &&
      !root.findString("version", &tag)) {
    if (error != nullptr) *error = "feed: no tag_name, tag or version field";
    return false;
  }
  out->tag = tag;
  if (!parseVersion(tag, &out->version)) {
    if (error != nullptr) *error = "feed: '" + tag + "' is not a version number";
    return false;
  }

  if (!root.findString("name", &out->name)) out->name.clear();
  if (!root.findString("body", &out->notes) && !root.findString("notes", &out->notes) &&
      !root.findString("changelog", &out->notes)) {
    out->notes.clear();
  }
  // A release body is shown in a dialog; cap it so a pathological feed cannot produce a multi-megabyte UI.
  // THE CAP IS THE LARGEST REAL RELEASE BODY, not a guess: a release body is the release's own changelog file
  // (docs/releases/<version>.md, published by tools/publish_release.ps1 -NotesFile), and 0.8.1's is ~74 KB and
  // grows with every round. A smaller cap silently cuts the newest half of a changelog -- exactly the text the
  // dialog exists to show -- which is what the first 32 KB value did. GitHub itself refuses a release body over
  // 125 000 characters, so 120 KiB is the largest body a real feed can carry and still leaves headroom below
  // that limit; a feed that reaches this cap did not come from a release.
  constexpr std::size_t kMaxNotesChars = 120u * 1024u;
  if (out->notes.size() > kMaxNotesChars) {
    out->notes.resize(kMaxNotesChars);
    out->notes += "\n[...]";
  }
  if (!root.findString("html_url", &out->pageUrl) && !root.findString("release_url", &out->pageUrl)) {
    out->pageUrl.clear();
  }

  out->prerelease = out->version.prerelease;
  if (bool publishedPrerelease = false; root.findBool("prerelease", &publishedPrerelease)) {
    out->prerelease = publishedPrerelease || out->version.prerelease;
  }
  std::string publishedAt;
  if (root.findString("published_at", &publishedAt) || root.findString("date", &publishedAt)) {
    out->publishedUnix = parseIso8601Unix(publishedAt);
  }

  const std::vector<JsonValue>* assets = nullptr;
  if (root.findArray("assets", &assets) && assets != nullptr) {
    for (const JsonValue& element : *assets) {
      if (!element.isObject()) continue;
      ReleaseAsset asset;
      if (!element.findString("name", &asset.name)) asset.name.clear();
      if (!element.findString("browser_download_url", &asset.url) &&
          !element.findString("download_url", &asset.url) && !element.findString("url", &asset.url)) {
        continue;  // an asset entry with no URL is not an asset
      }
      if (asset.name.empty()) asset.name = basenameOf(asset.url);
      if (!isSafeAssetName(asset.name)) {
        if (error != nullptr) *error = "feed: unsafe asset name '" + asset.name + "'";
        return false;
      }
      (void)element.findUint64("size", &asset.size);
      std::string digest;
      if (element.findString("sha256", &digest)) {
        asset.sha256 = sha256FromDigest(digest);
      } else if (element.findString("digest", &digest)) {
        asset.sha256 = sha256FromDigest(digest);
      }
      out->assets.push_back(std::move(asset));
    }
  }

  // THE STATIC FEED. Used by `--update-source` while the repository is private, and by the tests. The same
  // fields are accepted at the top level so a maintainer can hand-write one file.
  if (out->assets.empty()) {
    std::string zipUrl;
    if (root.findString("zip_url", &zipUrl) || root.findString("zip", &zipUrl) ||
        root.findString("download_url", &zipUrl)) {
      ReleaseAsset zip;
      zip.url = zipUrl;
      zip.name = basenameOf(zipUrl);
      if (zip.name.empty()) zip.name = "8Cetra-" + out->version.string() + "-win64.zip";
      if (!isSafeAssetName(zip.name)) {
        if (error != nullptr) *error = "feed: unsafe package asset name '" + zip.name + "'";
        return false;
      }
      std::string hash;
      if (root.findString("zip_sha256", &hash) || root.findString("sha256", &hash)) {
        zip.sha256 = sha256FromDigest(hash);
      }
      out->assets.push_back(std::move(zip));
    }
    std::string checksumUrl;
    if (root.findString("checksum_url", &checksumUrl)) {
      ReleaseAsset checksum;
      checksum.url = checksumUrl;
      checksum.name = basenameOf(checksumUrl);
      if (checksum.name.empty()) checksum.name = "8Cetra-" + out->version.string() + "-win64.zip.sha256";
      if (!isSafeAssetName(checksum.name)) {
        if (error != nullptr) *error = "feed: unsafe checksum asset name '" + checksum.name + "'";
        return false;
      }
      out->assets.push_back(std::move(checksum));
    }
    std::string manifestUrl;
    if (root.findString("files_url", &manifestUrl) || root.findString("manifest_url", &manifestUrl)) {
      ReleaseAsset manifest;
      manifest.url = manifestUrl;
      manifest.name = "files.json";
      out->assets.push_back(std::move(manifest));
    }
  }

  if (out->pageUrl.empty()) {
    // A static feed may carry the human page under "url" only when that URL is not the package itself.
    std::string pageUrl;
    if (root.findString("url", &pageUrl) && !endsWithNoCase(pageUrl, ".zip")) {
      out->pageUrl = pageUrl;
    }
  }
  return true;
}

std::uint64_t parseIso8601Unix(std::string_view text) {
  // "YYYY-MM-DDTHH:MM:SS[.fff][Z|+HH:MM|-HH:MM]"
  if (text.size() < 19) return 0;
  int year = 0;
  int month = 0;
  int day = 0;
  int hour = 0;
  int minute = 0;
  int second = 0;
  if (!readFixedInt(text, 0, 4, &year) || text[4] != '-') return 0;
  if (!readFixedInt(text, 5, 2, &month) || text[7] != '-') return 0;
  if (!readFixedInt(text, 8, 2, &day)) return 0;
  if (text[10] != 'T' && text[10] != 't' && text[10] != ' ') return 0;
  if (!readFixedInt(text, 11, 2, &hour) || text[13] != ':') return 0;
  if (!readFixedInt(text, 14, 2, &minute) || text[16] != ':') return 0;
  if (!readFixedInt(text, 17, 2, &second)) return 0;
  if (month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || minute > 59 || second > 60) return 0;

  std::size_t pos = 19;
  if (pos < text.size() && text[pos] == '.') {
    ++pos;
    while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') ++pos;
  }
  std::int64_t offsetSeconds = 0;
  if (pos < text.size() && (text[pos] == 'Z' || text[pos] == 'z')) {
    ++pos;
  } else if (pos < text.size() && (text[pos] == '+' || text[pos] == '-')) {
    const int sign = text[pos] == '-' ? -1 : 1;
    ++pos;
    int offsetHours = 0;
    int offsetMinutes = 0;
    if (pos + 2 <= text.size() && readFixedInt(text, pos, 2, &offsetHours)) {
      pos += 2;
      if (pos < text.size() && text[pos] == ':') ++pos;
      if (pos + 2 <= text.size() && readFixedInt(text, pos, 2, &offsetMinutes)) pos += 2;
      offsetSeconds = sign * (static_cast<std::int64_t>(offsetHours) * 3600 + offsetMinutes * 60);
    }
  }
  const std::int64_t days = daysFromCivil(year, static_cast<unsigned>(month), static_cast<unsigned>(day));
  const std::int64_t seconds = days * 86400 + static_cast<std::int64_t>(hour) * 3600 +
                               static_cast<std::int64_t>(minute) * 60 + second - offsetSeconds;
  return seconds > 0 ? static_cast<std::uint64_t>(seconds) : 0;
}

const char* decisionName(UpdateDecision decision) {
  switch (decision) {
    case UpdateDecision::Newer:
      return "newer";
    case UpdateDecision::UpToDate:
      return "up-to-date";
    case UpdateDecision::Older:
      return "older";
    case UpdateDecision::Prerelease:
      return "prerelease";
    case UpdateDecision::Skipped:
      return "skipped";
  }
  return "unknown";
}

UpdateDecision decideUpdate(const Version& current, const ReleaseInfo& release,
                            bool allowPrerelease, std::string_view skippedVersion) {
  const int order = compareVersions(release.version, current);
  if (order < 0) return UpdateDecision::Older;
  if (order == 0) return UpdateDecision::UpToDate;
  // The numeric order already proved the release is newer, so the remaining filters only decide whether
  // THIS user wants it: a stable install is not moved to a beta, and one version can be skipped.
  if (release.prerelease && !allowPrerelease) return UpdateDecision::Prerelease;
  if (!skippedVersion.empty()) {
    Version skipped;
    if (parseVersion(skippedVersion, &skipped) && compareVersions(release.version, skipped) == 0) {
      return UpdateDecision::Skipped;
    }
    if (release.tag == skippedVersion) return UpdateDecision::Skipped;
  }
  return UpdateDecision::Newer;
}

}  // namespace akseq::update
