# Runs EVERY `--selftest-*` flag with the FIXTURE IT NEEDS, and reports one table.
#
# WHY THIS EXISTS. The AGENTS.md section 7 bar says "every `--selftest-*` flag exits 0", and more than one
# round has reported that item as NOT MET -- "three selftests need absent fixtures" -- because they were run
# bare. Run bare, four of the seven exit 1 with "no song is loaded" / "no ROM is open", which looks exactly
# like a product defect and is not one: the fixtures are in the tree, and each flag documents what it wants.
#
# The invocations below were DERIVED, not guessed -- each fixture was found in the tree and each flag's own
# refusal message was read to learn what it needed:
#
#   selftest-snes-modal    "no ROM is open"                         -> --rom, the FF6 ROM
#   selftest-reverb-bank   "playback holds no replaced bank"        -> a song loaded WITH --replace-bank
#   selftest-edit          "no song loaded"                         -> any song, positionally
#   selftest-nes-import    "no NES ROM is open (pass --nes-rom)"    -> --nes-rom
#   selftest-dividers      needs nothing
#   selftest-transport     needs nothing (reports "nothing to test" and exits 0)
#   selftest-ui            needs nothing
#   selftest-songlist-preview  no argument, but it opens one song from each of the FF7/FF8/FF9
#                              fixture folders, so all three folders must exist
#   selftest-hex           no argument; it loads the FF7 PSF fixture itself and picks one FF5 `.spc` from
#                              the FF5SNES folder, both compiled into the app as its fixture directories,
#                              so both folders must exist (docs/89)
#
# MEASURED 2026-10-13, all seven exit 0 with these fixtures. If a fixture is genuinely missing on this
# machine the run says SKIP for that flag and the table shows it, so a missing fixture can never be
# mistaken for a pass -- and never for a failure either. The 2026-10-18 round added
# `selftest-songlist-preview` (the FF8/FF9 song-list preview fix), and it follows the same SKIP rule:
# the three fixture FOLDERS are checked, not only file arguments.
param(
  [string]$BuildDir = "build-ui",
  [int]$ExitAfterMs = 20000,
  [switch]$Quiet
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root "$BuildDir\ui\akseq-qt.exe"
if (-not (Test-Path $exe)) { Write-Output "FAIL: no app at $exe"; exit 1 }

$env:QT_QPA_PLATFORM = "offscreen"
# THE KIT'S DIRECTORY NAME IS NOT STABLE, and this line used to hardcode the wrong one. Qt's online
# installer puts the kit at `win64_msvc2022_64` on this machine while other packagings use
# `msvc2022_64`; the old path did not exist, so the offscreen plugin under it was never on PATH and
# every test below died on the platform plugin (measured: all seven exit 0xC0000409 with no verdict
# line, which reads as seven product crashes and is not one). Try both, and say so if neither is there
# rather than silently running windowed.
$qtBin = $null
foreach ($candidate in @("C:\Qt\6.12.0\win64_msvc2022_64\bin", "C:\Qt\6.12.0\msvc2022_64\bin")) {
  if (Test-Path (Join-Path $candidate "qoffscreen.dll")) { $qtBin = $candidate; break }
}
if (-not $qtBin) {
  Write-Output "note: no Qt kit's offscreen plugin found; running on the default platform (the checks still run)"
  Remove-Item Env:QT_QPA_PLATFORM
} else {
  $env:Path = "$qtBin;$env:Path"
}

$ff6 = Join-Path $root "FF6SNES\Final Fantasy VI (Japan).sfc"
$psf = Join-Path $root "FF7PSF\101 The Prelude.minipsf"
$nes = Join-Path $root "FF123NES\Final Fantasy (USA).nes"

# flag, extra argument array, what fixture it needs
$cases = @(
  @{ flag = "selftest-dividers";     args = @();                                                        needs = "nothing" },
  @{ flag = "selftest-ui";           args = @();                                                        needs = "nothing" },
  @{ flag = "selftest-transport";    args = @($psf);                                                    needs = "a song" },
  @{ flag = "selftest-edit";         args = @($psf);                                                    needs = "a song" },
  @{ flag = "selftest-snes-modal";   args = @("--rom", $ff6);                                           needs = "the FF6 ROM" },
  @{ flag = "selftest-reverb-bank";  args = @("--rom", $ff6, "--snes-song", "0", "--replace-bank");     needs = "a REPLACED bank" },
  @{ flag = "selftest-nes-import";   args = @("--nes-rom", $nes);                                       needs = "a NES ROM" },
  @{ flag = "selftest-songlist-preview"; args = @();                                                    needs = "the FF7/FF8/FF9 fixture folders";
     needsPaths = @("FF7PSF", "FF8PSF", "FF9PSF") },
  # THE PLAYSTATION NON-AKAO IMPORTS THROUGH THE REAL OPEN PATH (2026-10-20, docs/100-105): FF5 PSX,
  # FF6 PSX and FF1 Origins documents are opened by `openSong` and the session state is asserted (source
  # driver, notes, the song's own sample bank, the default ff9 target). CTPSX is included only when the
  # real ct.psflib is beside its songs; the check reports SKIP for it otherwise.
  @{ flag = "selftest-psx";          args = @();                                                        needs = "the FFAPSX/FF12PSF folders (CT optional)";
     needsPaths = @("FFAPSX", "FF12PSF") },
  # INDIVIDUAL SPC/PSF FILES (docs/108). The user's request: "start supporting individual SPC files PSF
  # files? (without psflibs) ... individual SPCs and PSFs will only take the sample libraries from those
  # files". The check opens a lone FF4 `.spc`, a self-contained PSF and a PSF whose `_lib` names an absent
  # library, and asserts the loaded song, the bank built from the file, and the enclosed-samples notice in
  # the status bar. It writes one crafted PSF to `scratch/selftest-individual` and needs the FF7 PSF set for
  # the "full library present, so no notice" case.
  @{ flag = "selftest-individual";   args = @();                                                        needs = "the FF4/FF5/CT/FF9/FF7 fixture folders";
     needsPaths = @("FF4SNES", "FF5SNES", "CTSNES", "FF9PSF", "FF7PSF") },
  # THE PS1 -> SNES CONVERT (the user's 2026-10-19 scenario 1). The FF7 fixture is opened under ff4/ff5/ff6
  # by the check itself, Convert Original is answered through the same function the modal's accept button
  # calls, and each exported `.spc` is re-decoded: bank, sample manifest and sequence are asserted. It writes
  # one file per writer to `scratch/selftest-convert`.
  @{ flag = "selftest-convert";      args = @($psf);                                                    needs = "a song" },
  # THE SAME-GAME CHRONO TRIGGER ROW: `--spc` a CT snapshot with the same flag, and the check exercises the
  # `ct` OUTPUT target (docs/94 §9) instead of a PS1 conversion: the loaded snapshot is the driver base, the
  # song is re-encoded in CT's V4-CT vocabulary, and the written file must re-decode to what the sequencer
  # plays. It SKIPs when CTSNES/ is absent, like every fixture-backed row.
  @{ flag = "selftest-convert";      args = @("--spc", (Join-Path $root "CTSNES\102 Chrono Trigger.spc"));
     needs = "the CT snapshot"; needsPaths = @("CTSNES") },
  # THE HEX VIEWER (docs/89). Its two halves are the FF7 PSF fixture (loaded by the check itself) and one FF5
  # `.spc` chosen from FF5SNES — both directories are compiled into the app (`AKSEQ_FIXTURE_DIR` /
  # `AKSEQ_SPC_FIXTURE_DIR`), so the FOLDERS are what it needs.
  @{ flag = "selftest-hex";          args = @();                                                        needs = "the FF7 PSF + FF5 SPC folders";
     needsPaths = @("FF7PSF", "FF5SNES") }
)

$rows = @()
$failed = 0
$skipped = 0
foreach ($case in $cases) {
  # A missing fixture is a SKIP, named as such, never a pass and never a failure.
  $skip = $false
  foreach ($a in $case.args) {
    if ($a -like "*.sfc" -or $a -like "*.nes" -or $a -like "*.minipsf") {
      if (-not (Test-Path $a)) { $skip = $true }
    }
  }
  # A flag whose FIXTURES ARE FOLDERS cannot say so in `args`, so it names them separately.
  foreach ($p in @($case.needsPaths)) {
    if ($p -and -not (Test-Path (Join-Path $root $p))) { $skip = $true }
  }
  if ($skip) {
    $rows += [pscustomobject]@{ flag = $case.flag; exit = "SKIP"; fixture = "MISSING ($($case.needs))" }
    $skipped++
    continue
  }

  $argv = @($case.args) + @("--$($case.flag)", "--exit-after", "$ExitAfterMs")
  $out = & $exe @argv 2>&1 | Out-String
  $code = $LASTEXITCODE
  if ($code -ne 0) { $failed++ }
  $line = ($out -split "`n" | Where-Object { $_ -match 'self-test:|PASS|FAIL|nothing to test' } | Select-Object -Last 1)
  $rows += [pscustomobject]@{
    flag    = $case.flag
    exit    = $code
    fixture = $case.needs
    verdict = if ($line) { $line.Trim() } else { "(no verdict line)" }
  }
}

$rows | Format-Table -AutoSize -Wrap
Write-Output ""

# AUDIT 04 T-07: the verification bar also says `--ui-strings` resolves in BOTH locales, and nothing ran
# that here -- so a one-locale run (or a second English run, the historical bug) passed unnoticed. Run each
# locale, require exit 0 with no UNRESOLVED/FAIL line, and require the two reports to DIFFER.
$localeReports = @{}
foreach ($loc in @('en', 'ja')) {
  $argv = @('--locale', $loc, '--ui-strings', '--exit-after', '8000')
  $out = & $exe @argv 2>&1 | Out-String
  $code = $LASTEXITCODE
  $bad = @($out -split "`n" | Where-Object { $_ -match 'UNRESOLVED|FAIL' }).Count
  $localeReports[$loc] = $out
  $rows += [pscustomobject]@{
    flag    = "ui-strings-$loc"
    exit    = $code
    fixture = 'nothing'
    verdict = if ($bad -eq 0) { "$loc resolved" } else { "$bad UNRESOLVED/FAIL line(s)" }
  }
  if ($code -ne 0 -or $bad -gt 0) { $failed++ }
}
if ($localeReports['en'] -eq $localeReports['ja']) {
  $failed++
  Write-Output "FAIL: --ui-strings produced identical output for en and ja (the old one-locale bug)"
}
$rows | Format-Table -AutoSize -Wrap
Write-Output ""
Write-Output ("selftests: {0} run, {1} failed, {2} skipped (of {3} flag(s))" -f ($rows.Count - $skipped), $failed, $skipped, $rows.Count)
if ($failed -gt 0) { exit 1 }
exit 0
