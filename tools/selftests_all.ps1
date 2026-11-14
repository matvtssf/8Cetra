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
  # WHICH EXE TO RUN. Default is the canonical `akseq-qt.exe` in the build tree. The override exists for
  # `tools/build_verify_exe.ps1`: a user-launched akseq-qt holds the canonical name (LNK1104), so a build
  # tree under verification links the SAME objects as `akseq-verify.exe`, and this gate has to be able to
  # run THAT binary rather than report on the stale one. Nothing here copies an exe into `dist`; packaging
  # still requires the canonical link to succeed.
  [string]$Exe = "",
  [switch]$Quiet
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$exe = if ($Exe) { $Exe } else { Join-Path $root "$BuildDir\ui\akseq-qt.exe" }
if (-not (Test-Path $exe)) { Write-Output "FAIL: no app at $exe"; exit 1 }

$env:QT_QPA_PLATFORM = "offscreen"
# THE KIT'S DIRECTORY NAME IS NOT STABLE, and this line used to hardcode the wrong one. Qt's online
# installer puts the kit at `win64_msvc2022_64` on this machine while other packagings use
# `msvc2022_64`; the old path did not exist, so the offscreen plugin under it was never on PATH and
# every test below died on the platform plugin. Try both, and say so if neither is there rather than
# silently running windowed.
#
# THE PLUGIN IS IN `plugins\platforms\`, NOT IN `bin\` (measured 2026-10-20: the kit's bin has no
# qoffscreen.dll while plugins\platforms does). The old check looked in bin, concluded "no offscreen
# plugin", removed QT_QPA_PLATFORM and ran 15 visible windows; a hand-set QT_QPA_PLATFORM without the
# plugin path instead makes Qt pop up "could not find or load the platform plugin" and abort with
# 0xC0000409. So the check is on the real file, and QT_PLUGIN_PATH is exported so the DEPLOYED app
# (whose own platforms\ holds only qwindows.dll) can find it.
$qtRoot = $null
foreach ($candidate in @("C:\Qt\6.12.0\win64_msvc2022_64", "C:\Qt\6.12.0\msvc2022_64")) {
  if (Test-Path (Join-Path $candidate "plugins\platforms\qoffscreen.dll")) { $qtRoot = $candidate; break }
}
if (-not $qtRoot) {
  Write-Output "note: no Qt kit's offscreen plugin found; running on the default platform (the checks still run)"
  Remove-Item Env:QT_QPA_PLATFORM -ErrorAction SilentlyContinue
} else {
  $env:QT_PLUGIN_PATH = Join-Path $qtRoot "plugins"
  $env:Path = "$(Join-Path $qtRoot 'bin');$env:Path"
}

# THE APP MUST RUN IN A SETTINGS DIRECTORY WHOSE MCP PORT IS NOT ALREADY TAKEN, and this is measured not
# theoretical (2026-10-20): the repo-root `akseq-settings.txt` says `mcpActive=1 mcpPort=60380`, and the
# user's own running 8Cetra holds that port. A second instance started from the repo root then fails the
# bind and aborts AT EXIT with 0xC0000409 -- after printing a PASS verdict, which is exactly the shape
# that reads as 15 product crashes. Running every case from a scratch directory with its own settings
# file (written by the first run, `mcpActive` follows this process's own state) avoids the collision.
$workRoot = Join-Path $root "scratch\selftests-workdir"
if (-not (Test-Path $workRoot)) { New-Item -ItemType Directory -Force -Path $workRoot | Out-Null }
$settings = Join-Path $workRoot "akseq-settings.txt"
if (-not (Test-Path $settings)) {
  Set-Content -Path $settings -Encoding utf8 -Value @(
    "# selftests_all.ps1 run directory: the app's settings live beside the process's CWD.",
    "locale=en",
    "mcpActive=0",
    "audioDriver=wasapi",
    "audioSampleRate=44100",
    "audioBits=16",
    "audioQuality=normal"
  )
}
# ... AND ITS FIXTURE FOLDERS, as junctions to the real ones. SOME CHECKS OPEN SONGS BY A REPOSITORY-RELATIVE
# PATH (`selftest-songlist-preview` opens `FF7PSF/104 Anxious Heart.minipsf` from the CWD), so moving the
# process's directory without these turns a PASS into "could not open the FF7 control song". Junctions cost
# nothing on disk and keep the app's CWD isolated from the shared settings file.
foreach ($folder in @("FF4SNES", "FF5SNES", "FF6SNES", "FF7PSF", "FF8PSF", "FF9PSF", "FF12PSF", "FFAPSX",
                      "FF123NES", "CTSNES", "CTPSX")) {
  $source = Join-Path $root $folder
  $link = Join-Path $workRoot $folder
  if ((Test-Path $source) -and -not (Test-Path $link)) {
    New-Item -ItemType Junction -Path $link -Target $source | Out-Null
  }
}
Push-Location $workRoot
try {
$ff6 = Join-Path $root "FF6SNES\Final Fantasy VI (Japan).sfc"
$psf = Join-Path $root "FF7PSF\101 The Prelude.minipsf"
$nes = Join-Path $root "FF123NES\Final Fantasy (USA).nes"
# THE N64 ROUTE'S FIXTURE ROOT (docs/165-170, 2026-11-09): the open route takes the user's source path, and
# the self-test finds the fixtures through this environment variable rather than a compiled-in path. It is
# READ-ONLY: the check opens the ROMs/extracted sets and never writes them.
$env:AKSEQ_N64_DIR = $root

# flag, extra argument array, what fixture it needs
$cases = @(
  @{ flag = "selftest-dividers";     args = @();                                                        needs = "nothing" },
  @{ flag = "selftest-ui";           args = @();                                                        needs = "nothing" },
  @{ flag = "selftest-transport";    args = @($psf);                                                    needs = "a song" },
  @{ flag = "selftest-edit";         args = @($psf);                                                    needs = "a song" },
  # THE EDIT-TIME AUDIO SEAM (docs/161) — the user's "when a note or an effect is changed the entire song
  # clicks". Its own flag because it is the only check that measures PCM: it stands in for the audio device,
  # edits a note while the song is playing, and asserts the stream never stopped and the seam makes no step the
  # music itself does not make. It also runs one edit against the machine's own backend, so a pass is not a
  # statement about the simulation alone.
  # THE FIXTURE IS A SUSTAINED-STRINGS SONG ON PURPOSE: a held note is what a rebuilt Player drops, and the harp
  # arpeggio of the control song masks the dip with its next note. Measured 2026-11-08: Anxious Heart reads 0.00 of its
  # pre-edit level with the handover disabled and 0.39 with it on.
  @{ flag = "selftest-edit-audio";   args = @(Join-Path $root "FF7PSF\104 Anxious Heart.minipsf");      needs = "the sustained-strings song" },
  # THE .8CT PROJECT ROUND-TRIP THROUGH THE SESSION HELPERS (docs/155/156): save the song to a temp project,
  # reload it, adopt it, compare the HUB0/native payloads. Needs a song; writes only under %TEMP%.
  @{ flag = "selftest-project";      args = @($psf);                                                    needs = "a song" },
  @{ flag = "selftest-snes-modal";   args = @("--rom", $ff6);                                           needs = "the FF6 ROM" },
  # EVERY INPUT DRIVER TO EVERY OUTPUT DRIVER (the user's 2026-11-12 rule). Loads one fixture per input
  # family and maps it onto EVERY registered output driver, Impulse Tracker's output excepted. It is the
  # longest check here by design (456 pairs), so it carries its own timeout.
  @{ flag = "selftest-mapping-matrix"; args = @(); exitAfterMs = 600000;  # + the Convert-Original arm (docs/192)
     needs = "one fixture per input family (a missing family is a SKIP line)" },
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
  # THE MUSIC / SOUND EFFECTS TABS AND THE ISO CATALOGUE (2026-10-22, docs/124). Opens a retail FF1 and
  # FF4 cartridge through the shipping load paths, then drives BOTH list surfaces' real QTabBar (the
  # signal path a click fires) and asserts the catalogue, the active kind, the selected row and the
  # folder-mode hidden strip; it also opens one effect on each cartridge and checks the SNES resident-SFX
  # bank (docs/127 section 8) and FF1's listed-but-code-only refusal. The synthetic FF7 disc is optional
  # and NOT part of this row: `--iso scratch/lead/ff7-synthetic.iso --selftest-song-tabs` adds the disc
  # catalogue when tools/make_ff7_test_iso.py has been run (its output is gitignored).
  @{ flag = "selftest-song-tabs";    args = @();                                                        needs = "the FF1/FF4 fixture ROMs";
     needsPaths = @("FF123NES", "FF4SNES") },
  # THE HEX VIEWER (docs/89). Its two halves are the FF7 PSF fixture (loaded by the check itself) and one FF5
  # `.spc` chosen from FF5SNES — both directories are compiled into the app (`AKSEQ_FIXTURE_DIR` /
  # `AKSEQ_SPC_FIXTURE_DIR`), so the FOLDERS are what it needs.
  @{ flag = "selftest-hex";          args = @();                                                        needs = "the FF7 PSF + FF5 SPC folders";
     needsPaths = @("FF7PSF", "FF5SNES") },
  # THE NINTENDO 64 OPEN ROUTE (docs/165-170, 2026-11-09): a ROM/extracted set -> the loader-built set
  # image (SM64 structural locator; extracted-directory roles) -> the registered `n64` driver import ->
  # the session, plus the Song List rows. The SM64 ROM is the audible proof; the extracted OoT set and the
  # Zelda64 ROM are reported when present (the ROM's locator is a named refusal until its increment lands,
  # which the check prints as a SKIP-of-the-locator rather than a failure). `AKSEQ_N64_DIR` is set above.
  @{ flag = "selftest-n64";          args = @();                                                        needs = "the Mario64N64 fixture folder";
     needsPaths = @("Mario64N64") }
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

  # PER-CASE TIMEOUT: most flags are quick and keep the global default, but the mapping matrix sweeps every
  # input family against every output driver and needs its own budget.
  $ms = if ($case.ContainsKey("exitAfterMs")) { $case.exitAfterMs } else { $ExitAfterMs }
  $argv = @($case.args) + @("--$($case.flag)", "--exit-after", "$ms")
  $out = & $exe @argv 2>&1 | Out-String
  $code = $LASTEXITCODE
  if ($code -ne 0) { $failed++ }
  # A self-test that prints its own named verdict must show THAT line, not a layout line that happens to contain
  # "PASS" after it (the offscreen run dumps layout diagnostics at shutdown).
  $verdictLines = @($out -split "`n" | Where-Object { $_ -match 'self-test:|project self-test:|PASS|FAIL|nothing to test' })
  if ($case.flag -eq 'selftest-project') {
    $named = @($verdictLines | Where-Object { $_ -match 'project self-test:' })
    if ($named.Count -gt 0) { $verdictLines = $named }
  }
  $line = $verdictLines | Select-Object -Last 1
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
  # CASE-SENSITIVE and anchored on the report's own verdict tokens. The report also prints every key's VALUE,
  # and a value may legitimately contain the word "failed" ("Project open failed: %1" - added by the .8CT
  # project-file work on 2026-11-03). A case-insensitive `-match 'UNRESOLVED|FAIL'` counted those VALUE lines
  # as failures in both locales, so a fully resolved catalog reported "2 UNRESOLVED/FAIL line(s)". The
  # report's failure markers are uppercase: `[UNRESOLVED: shows the key]` and a final `...resolved FAIL`.
  $bad = @($out -split "`n" | Where-Object {
    $_ -cmatch 'UNRESOLVED' -or $_ -cmatch '^ui strings: .*FAIL'
  }).Count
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
} finally {
  Pop-Location
}
if ($failed -gt 0) { exit 1 }
exit 0
