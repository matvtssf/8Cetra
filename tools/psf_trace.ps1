<#
.SYNOPSIS
  Measure a PSF/MiniPSF with the PSF-SPU-Player's own emulator core, headlessly.

.DESCRIPTION
  Promoted from scratch\psfmcp-recon\psf_trace.ps1, which was verified during the
  PSF-SPU-Player recon. Behaviour is unchanged; this version adds a bounded-wait
  wrapper around both child processes (so it can never hang), a voice-activity
  summary derived from the trace, and a -RequireAkao gate.

  Two independent outputs, either or both:

    -Out <jsonl>     raw JSONL trace straight from psf_spu_trace.exe.
                     Records: w = SPU register write (undecimated),
                              v = voice snapshot (60 Hz),
                              c = core snapshot, s = run summary.

    -McpJson <path>  compact voice/pitch summary of the same song, obtained by
                     driving tools\psf_mcp_client.py over stdio and calling
                     open_song + list_voices + pitch_trajectory.

  Before rendering it runs a PRE-FLIGHT on the PSF container, because a MiniPSF's
  sample bank may live outside the file:

    * A MiniPSF with a `_lib` tag is NOT self-contained. The provider resolves that
      name beside the song (or in the CWD) via ao_get_lib; if it is missing,
      rendering fails with "library not found". This script fails early with that
      message instead of producing an empty trace. The FF7PSF collection is in this
      state: every song declares `_lib = Final Fantasy 7.psflib`.
    * A MiniPSF with NO `_lib` tag is self-contained and renders from its own bytes
      (verified during recon: a merged no-_lib file traces byte-identically to the
      original lib+minipsf pair). tools\psf_selfcontained.py builds one.

  The tag area needs no decompression: corlett.cc places it at
  16 + reservedSize + compressedSize, so `_lib` can be read directly.

.PARAMETER Psf
  The .minipsf / .psf to measure.

.PARAMETER Out
  Write the raw JSONL trace here.

.PARAMETER McpJson
  Write the MCP voice/pitch summary JSON here.

.PARAMETER Seconds
  How many seconds of the song to render. Default 30. 12 s is enough to see the
  AKAO driver start and key voices on in every FF7 fixture measured so far.

.PARAMETER RequireAkao
  Fail (exit 6) unless the trace's `s`/open record reports akaoDetected=1. Use this
  when the point of the run is to prove an AKAO driver was recognised.

.PARAMETER TimeoutSeconds
  Wall-clock budget for EACH child process (the trace render and the MCP summary).
  Both are killed and reported if they exceed it. Default 600.

.EXAMPLE
  .\psf_trace.ps1 -Psf 'C:\AI_Work\Akao_Sequencer\FF7PSF\101 The Prelude.minipsf' `
                  -Out '..\scratch\verify\psf-prelude.jsonl' -Seconds 12

.EXAMPLE
  .\psf_trace.ps1 -Psf '..\FF7PSF\318 You Can Hear the Cry of the Planet.minipsf' `
                  -Out '..\scratch\verify\psf-318.jsonl' `
                  -McpJson '..\scratch\verify\psf-318-summary.json' `
                  -Seconds 12 -RequireAkao

.NOTES
  Exit codes:
    0 ok
    2 bad arguments
    3 the trace tool is missing, failed, timed out, or wrote nothing
    4 pre-flight failed (not a PSF container, or a declared _lib is missing)
    5 the MCP summary failed or timed out
    6 -RequireAkao was given and the trace did not report akaoDetected=1

  Nothing is written outside the workspace: AKSEQ_SPU_CACHE and PSF_SPU_MCP_STATUS
  are pointed at -CacheDir, because the PSF-SPU-Player checkout is treated as
  read-only.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$Psf,

    [string]$Out,

    [double]$Seconds = 30,

    [string]$McpJson,

    [string]$TraceExe = $env:AKSEQ_SPU_TRACE,

    [string]$McpServer = $env:AKSEQ_SPU_MCP_SERVER,

    [string]$CacheDir,

    [int]$TimeoutSeconds = 600,

    [switch]$RequireAkao,

    [switch]$Quiet
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

# The checkout is C:\AI_Work\PSF-SPU-Player. Override with AKSEQ_PSF_PLAYER if it
# moves. Everything this script WRITES goes under the scratch dir, because the
# checkout itself is often read-only for an agent.
$PlayerRoot = if ($env:AKSEQ_PSF_PLAYER) { $env:AKSEQ_PSF_PLAYER } else { 'C:\AI_Work\PSF-SPU-Player' }
$Here = if ($PSScriptRoot) { $PSScriptRoot } else { (Get-Location).Path }
$RepoRoot = Split-Path -Parent $Here
if (-not $TraceExe) {
    $TraceExe = Join-Path $PlayerRoot 'source\build\mingw32-release\psf_spu_trace.exe'
}
if (-not $McpServer) { $McpServer = Join-Path $PlayerRoot 'tools\mcp_server.py' }
if (-not $CacheDir) { $CacheDir = Join-Path $RepoRoot 'scratch\verify\psf-cache' }

function Say([string]$m) { if (-not $Quiet) { Write-Output $m } }

function Fail([int]$code, [string]$message) {
    Write-Output "FAIL: $message"
    exit $code
}

# Run a child process with a hard wall-clock bound and redirected streams.
# Every external call in this script goes through here, which is what makes the
# "nothing may hang" rule true rather than aspirational.
function Invoke-Bounded {
    param(
        [Parameter(Mandatory = $true)][string]$Exe,
        [Parameter(Mandatory = $true)][string[]]$Argv,
        [Parameter(Mandatory = $true)][int]$Timeout,
        [Parameter(Mandatory = $true)][string]$OutFile,
        [Parameter(Mandatory = $true)][string]$ErrFile,
        [Parameter(Mandatory = $true)][string]$What
    )
    # Start-Process -ArgumentList joins its array with spaces WITHOUT quoting, so
    # each element is quoted here by hand. A song path containing spaces
    # ("101 The Prelude.minipsf") is otherwise silently split into several argv
    # entries and the tool fails with "open failed (-2)".
    $quoted = ($Argv | ForEach-Object { '"' + ($_ -replace '"', '\"') + '"' }) -join ' '
    foreach ($f in @($OutFile, $ErrFile)) {
        $d = Split-Path -Parent $f
        if ($d) { New-Item -ItemType Directory -Force -Path $d | Out-Null }
    }
    $p = Start-Process -FilePath $Exe -ArgumentList $quoted -NoNewWindow -PassThru `
                       -RedirectStandardOutput $OutFile -RedirectStandardError $ErrFile
    if (-not $p.WaitForExit($Timeout * 1000)) {
        try { $p.Kill() } catch { }
        try { [void]$p.WaitForExit(5000) } catch { }
        throw "$What exceeded its ${Timeout}s budget and was killed (pid $($p.Id)). It may be waiting on audio hardware, a missing _lib, or a wedged MCP server."
    }
    return $p.ExitCode
}

# ---------------------------------------------------------------- arguments
if ($Seconds -le 0) { Fail 2 "-Seconds must be > 0 (got $Seconds)" }
if (-not $Out -and -not $McpJson) { Fail 2 "give -Out and/or -McpJson; nothing to do" }
if ($TimeoutSeconds -lt 5) { Fail 2 "-TimeoutSeconds must be >= 5 (got $TimeoutSeconds)" }

# Resolve-Path returns nothing when it fails, and touching .Path on that nothing throws
# under StrictMode - which turned "song not found" into an unhandled error instead of the
# documented exit 2. Guard it explicitly.
$songPath = $null
$resolved = Resolve-Path -LiteralPath $Psf -ErrorAction SilentlyContinue
if ($resolved) { $songPath = $resolved.Path }
if (-not $songPath) { Fail 2 "song not found: $Psf" }
if (-not (Test-Path -LiteralPath $TraceExe)) {
    Fail 3 ("trace tool not built: $TraceExe`n" +
            "  Build it with: `$env:Path = 'C:\msys64\mingw32\bin;C:\msys64\usr\bin;' + `$env:Path;`n" +
            "                 cmake --build $PlayerRoot\source\build\mingw32-release --target psf_spu_trace`n" +
            "  See C:\AI_Work\PSF-SPU-Player\MCP-BUILD.md")
}

$songDir = Split-Path -Parent $songPath
$songName = Split-Path -Leaf $songPath

# ------------------------------------------------------------- pre-flight
# Read only the tag area; no decompression needed.
function Get-PsfTag([string]$path) {
    $bytes = [System.IO.File]::ReadAllBytes($path)
    if ($bytes.Length -lt 16) { return @{ ok = $false; why = 'file shorter than a PSF header' } }
    if (-not ($bytes[0] -eq 0x50 -and $bytes[1] -eq 0x53 -and $bytes[2] -eq 0x46)) {
        return @{ ok = $false; why = 'not a PSF container (missing PSF magic)' }
    }
    $reserved = [BitConverter]::ToUInt32($bytes, 4)
    $compSize = [BitConverter]::ToUInt32($bytes, 8)
    $tagOff = 16 + $reserved + $compSize
    if ($tagOff + 5 -gt $bytes.Length) { return @{ ok = $true; lib = $null } }  # no tag area
    $marker = [System.Text.Encoding]::ASCII.GetString($bytes, $tagOff, 5)
    if ($marker -ne '[TAG]') { return @{ ok = $true; lib = $null } }
    $text = [System.Text.Encoding]::GetEncoding(28591).GetString(
        $bytes, $tagOff + 5, $bytes.Length - $tagOff - 5)
    $lib = $null
    foreach ($line in ($text -split "`n")) {
        $clean = ($line -split "`0")[0].Trim()
        if ($clean -match '^_lib\s*=') { $lib = ($clean -replace '^_lib\s*=', '').Trim() }
    }
    return @{ ok = $true; lib = $lib }
}

$tag = Get-PsfTag $songPath
if (-not $tag.ok) { Fail 4 "$songName : $($tag.why)" }

$selfContained = -not $tag.lib
if ($selfContained) {
    Say "PREFLIGHT: $songName has NO _lib tag -> self-contained; renders from its own bytes."
}
else {
    $libPath = Join-Path $songDir $tag.lib
    if (-not (Test-Path -LiteralPath $libPath)) {
        Fail 4 ("$songName needs library '$($tag.lib)' but it is not beside the song. " +
                "Looked for: $libPath. Either place the .psflib there, or make the file " +
                "self-contained with tools\psf_selfcontained.py (merge the library image " +
                "in and drop the _lib tag).")
    }
    Say "PREFLIGHT: $songName needs library '$($tag.lib)' -> found at $libPath"
}

# Environment: keep all writes out of the (possibly read-only) checkout.
New-Item -ItemType Directory -Force -Path $CacheDir | Out-Null
$env:AKSEQ_SPU_CACHE = $CacheDir
if (-not $env:PSF_SPU_MCP_STATUS) {
    $env:PSF_SPU_MCP_STATUS = Join-Path $CacheDir 'mcp-live.json'
}

$result = [ordered]@{
    song           = $songName
    song_path      = $songPath
    seconds        = $Seconds
    self_contained = $selfContained
    lib            = $tag.lib
    trace          = $null
    trace_exit     = $null
    writes         = $null
    snapshots      = $null
    akao_detected  = $null
    mcp_json       = $null
}

# ------------------------------------------------------------------- trace
if ($Out) {
    $outPath = [System.IO.Path]::GetFullPath($Out)
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $outPath) | Out-Null
    if (Test-Path -LiteralPath $outPath) { Remove-Item -LiteralPath $outPath -Force }

    $stdoutFile = Join-Path $CacheDir 'trace.stdout.txt'
    $stderrFile = Join-Path $CacheDir 'trace.stderr.txt'
    $secs = $Seconds.ToString([System.Globalization.CultureInfo]::InvariantCulture)

    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    $traceExit = $null
    try {
        $traceExit = Invoke-Bounded -Exe $TraceExe -Argv @($songPath, $outPath, $secs) `
                        -Timeout $TimeoutSeconds -OutFile $stdoutFile -ErrFile $stderrFile `
                        -What 'psf_spu_trace'
    } catch {
        Fail 3 "$_"
    }
    $sw.Stop()
    $result.trace_exit = $traceExit
    $result.trace = $outPath

    $stderrText = if (Test-Path $stderrFile) { (Get-Content -LiteralPath $stderrFile -Raw) } else { '' }
    $stdoutText = if (Test-Path $stdoutFile) { (Get-Content -LiteralPath $stdoutFile -Raw) } else { '' }
    if ($stdoutText) { Say ("TRACE stdout: " + $stdoutText.Trim()) }
    if ($stderrText) { Say ("TRACE stderr: " + $stderrText.Trim()) }

    if ($traceExit -ne 0) { Fail 3 "psf_spu_trace exited $traceExit (see $stderrFile)" }
    if (-not (Test-Path -LiteralPath $outPath)) { Fail 3 "no trace written to $outPath" }
    if ((Get-Item -LiteralPath $outPath).Length -eq 0) { Fail 3 "trace at $outPath is empty" }

    # ---------------------------------------------------------- parse the trace
    # Streamed, not slurped: a 12 s trace is ~4 MB and 22k lines. The two `s`
    # records give identity and counts; the records in between give the proof that
    # voices actually sounded, which is what item D of task-4 has to show.
    # NOTE ON VOICE COUNT. This player emulates the PLAYSTATION SPU, not the SNES
    # SPC700: there are 24 voices (0..23), not 8, and the key-on/key-off registers are
    # named KEYON_HI/KEYON_LO/KEYOFF_HI/KEYOFF_LO, not KON/KOFF. Voice counts and names
    # are therefore discovered from the trace rather than assumed.
    $open = $null; $close = $null
    $reV = [regex]'"k":"v".*?"pos":(\d+).*?"voice":(\d+).*?"active":(-?\d+).*?"envx":(-?\d+)'
    $reW = [regex]'"k":"w".*?"reg":"([A-Za-z_0-9]+)".*?"voice":(-?\d+).*?"val":(-?\d+)'
    $activePerPos = @{}
    $voiceEnvxMax = @{}
    $voiceEnvxSeen = @{}
    $pitchWrites = @{}
    $regCensus = @{}
    $keyOnWrites = 0
    $keyOffWrites = 0
    $writes = 0
    $snapshots = 0

    foreach ($line in [System.IO.File]::ReadLines($outPath)) {
        if ($line.Length -lt 6) { continue }
        if ($line.StartsWith('{"k":"s"')) {
            $obj = $line | ConvertFrom-Json
            if ($obj.ev -eq 'open') { $open = $obj } elseif ($obj.ev -eq 'close') { $close = $obj }
            continue
        }
        if ($line.StartsWith('{"k":"v"')) {
            $snapshots++
            $m = $reV.Match($line)
            if (-not $m.Success) { continue }
            $pos = [int]$m.Groups[1].Value
            $vn = [int]$m.Groups[2].Value
            $act = [int]$m.Groups[3].Value
            $envx = [int]$m.Groups[4].Value
            if ($act -ne 0) { $activePerPos[$pos] = 1 + [int]($activePerPos[$pos]) }
            if ($envx -gt 0) {
                if (-not $voiceEnvxSeen.ContainsKey($vn)) { $voiceEnvxSeen[$vn] = 0 }
                $voiceEnvxSeen[$vn] = $voiceEnvxSeen[$vn] + 1
                if ($envx -gt [int]$voiceEnvxMax[$vn]) { $voiceEnvxMax[$vn] = $envx }
            }
            continue
        }
        if ($line.StartsWith('{"k":"w"')) {
            $writes++
            $m = $reW.Match($line)
            if (-not $m.Success) { continue }
            $reg = $m.Groups[1].Value
            $vn = [int]$m.Groups[2].Value
            $val = [int]$m.Groups[3].Value
            if (-not $regCensus.ContainsKey($reg)) { $regCensus[$reg] = 0 }
            $regCensus[$reg] = $regCensus[$reg] + 1
            if ($reg -like 'KEYON*' -and $val -ne 0) { $keyOnWrites++ }
            if ($reg -like 'KEYOFF*') { $keyOffWrites++ }
            if ($reg -eq 'PITCH' -and $vn -ge 0) {
                if (-not $pitchWrites.ContainsKey($vn)) { $pitchWrites[$vn] = 0 }
                $pitchWrites[$vn] = $pitchWrites[$vn] + 1
            }
            continue
        }
    }

    $maxSimul = 0
    foreach ($k in $activePerPos.Keys) { if ($activePerPos[$k] -gt $maxSimul) { $maxSimul = $activePerPos[$k] } }
    $envxVoices = @($voiceEnvxSeen.Keys | Sort-Object { [int]$_ })
    $pitchVoiceIds = @($pitchWrites.Keys | Sort-Object { [int]$_ })
    $envxMaxOrdered = [ordered]@{}
    $envxCountOrdered = [ordered]@{}
    foreach ($v in $envxVoices) {
        $envxMaxOrdered["$v"] = [int]$voiceEnvxMax[$v]
        $envxCountOrdered["$v"] = [int]$voiceEnvxSeen[$v]
    }
    $pitchOrdered = [ordered]@{}
    foreach ($v in $pitchVoiceIds) { $pitchOrdered["$v"] = [int]$pitchWrites[$v] }

    $result.trace_records = [ordered]@{
        write_records     = $writes
        voice_snapshots   = $snapshots
        voice_range_seen  = if ($pitchVoiceIds.Count) { "$([int]$pitchVoiceIds[0])..$([int]$pitchVoiceIds[-1])" }
                            elseif ($envxVoices.Count) { "$([int]$envxVoices[0])..$([int]$envxVoices[-1])" }
                            else { 'none' }
        max_simultaneous_active_voices = $maxSimul
        voices_with_nonzero_envx = $envxVoices
        envx_max_per_voice = $envxMaxOrdered
        envx_nonzero_snapshot_counts = $envxCountOrdered
        voices_with_pitch_writes = $pitchVoiceIds
        pitch_writes_per_voice = $pitchOrdered
        keyon_writes_nonzero = $keyOnWrites
        keyoff_writes = $keyOffWrites
        register_census = $regCensus
    }

    if ($open) {
        $result.akao_detected = [bool]$open.akaoDetected
        Say ("SUMMARY open: provider={0} akaoDetected={1} driverType={2} tempo={3} ticksPerBeat={4} beatsPerMeasure={5}" -f `
                $open.provider, $open.akaoDetected, $open.akaoDriverType, $open.tempo, $open.ticksPerBeat, $open.beatsPerMeasure)
    }
    if ($close) {
        $result.writes = $close.writes
        $result.snapshots = $close.voiceSnapshots
        Say ("SUMMARY close: renderedFrames={0} renderedSeconds={1} writes={2} voiceSnapshots={3} renderFailed={4} sawPitchWrite={5}" -f `
                $close.renderedFrames, $close.renderedSeconds, $close.writes, $close.voiceSnapshots, $close.renderFailed, $close.sawPitchWrite)
        if ($close.renderFailed -ne 0) { Fail 3 "render failed mid-song (renderFailed=$($close.renderFailed))" }
    }
    else { Fail 3 "trace is missing its close summary record" }

    Say ("VOICES: max simultaneous active = {0}; voices with nonzero ENVX = [{1}]; voices with PITCH writes = [{2}]; KEYON key-ons = {3}; KEYOFF = {4}" -f `
            $maxSimul, ($envxVoices -join ','), ($pitchVoiceIds -join ','), $keyOnWrites, $keyOffWrites)
    Say ("TRACE: {0} bytes, {1:N2}s wall -> {2}" -f (Get-Item -LiteralPath $outPath).Length, $sw.Elapsed.TotalSeconds, $outPath)

    if ($RequireAkao -and -not ($open -and $open.akaoDetected -eq 1)) {
        Fail 6 "$songName : -RequireAkao was given but the trace reports akaoDetected=$($open.akaoDetected). The AKAO driver was not recognised in this file."
    }
}

# --------------------------------------------------------------- MCP summary
if ($McpJson) {
    $client = Join-Path $Here 'psf_mcp_client.py'
    if (-not (Test-Path -LiteralPath $client)) { Fail 5 "missing client: $client" }
    $jsonPath = [System.IO.Path]::GetFullPath($McpJson)
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $jsonPath) | Out-Null
    if (Test-Path -LiteralPath $jsonPath) { Remove-Item -LiteralPath $jsonPath -Force }

    $stdoutFile = Join-Path $CacheDir 'mcp.stdout.txt'
    $stderrFile = Join-Path $CacheDir 'mcp.stderr.txt'
    $secs = $Seconds.ToString([System.Globalization.CultureInfo]::InvariantCulture)
    $mcpExit = $null
    try {
        $mcpExit = Invoke-Bounded -Exe 'python' `
                        -Argv @($client, '--song', $songPath, '--seconds', $secs, '--summary',
                                '--out', $jsonPath, '--mcp-server', $McpServer) `
                        -Timeout $TimeoutSeconds -OutFile $stdoutFile -ErrFile $stderrFile `
                        -What 'psf_mcp_client'
    } catch {
        Fail 5 "$_"
    }
    $mcpErr = if (Test-Path $stderrFile) { (Get-Content -LiteralPath $stderrFile -Raw) } else { '' }
    if ($mcpExit -ne 0) { Fail 5 "MCP summary failed (client exit $mcpExit): $($mcpErr.Trim())" }
    if (-not (Test-Path -LiteralPath $jsonPath)) { Fail 5 "MCP client exited 0 but wrote no JSON to $jsonPath" }

    $result.mcp_json = $jsonPath
    $sum = Get-Content -LiteralPath $jsonPath -Raw | ConvertFrom-Json
    $lv = $sum.list_voices
    $voiceCount = if ($lv -and $lv.voices) { @($lv.voices).Count } else { 0 }
    $sliding = if ($sum.top_sliding_voice) { $sum.top_sliding_voice.voice } else { 'none' }
    Say ("MCP: voices={0}; busiest sliding voice={1}" -f $voiceCount, $sliding)
    Say "MCP summary -> $jsonPath"
}

Say ("OK " + ($result | ConvertTo-Json -Compress -Depth 6))
exit 0
