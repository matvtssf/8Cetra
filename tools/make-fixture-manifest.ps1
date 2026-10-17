# Regenerates tests/fixtures.manifest from a local fixture directory.
# The manifest records names, sizes and SHA-256 digests only - never file content.
param([string]$FixtureDir = "FF7PSF")

# AUDIT 04 S-13: a missing fixture directory must fail rather than emitting an empty manifest.
$ErrorActionPreference = 'Stop'

$rows = Get-ChildItem $FixtureDir -File | Sort-Object Name | ForEach-Object {
  $h = (Get-FileHash $_.FullName -Algorithm SHA256).Hash.ToLower()
  "{0}  {1,8}  {2}" -f $h, $_.Length, $_.Name
}
$header = @(
  "# FF7 PSF fixture set - reference manifest",
  "#",
  "# This file contains NO copyrighted content: only file names, byte sizes and",
  "# SHA-256 digests of a fixture set the user supplies themselves. It exists so a",
  "# passing gate means something, and so a mismatched fixture set is detected",
  "# rather than silently accepted.  See docs/04-verification-and-testing.md.",
  "#",
  "# Regenerate with:  tools/make-fixture-manifest.ps1",
  "#",
  "# sha256                                                             size  name"
)
Set-Content -Path tests\fixtures.manifest -Value ($header + $rows) -Encoding UTF8
Write-Output "wrote tests/fixtures.manifest ($($rows.Count) entries)"
