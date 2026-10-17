# Build a SECOND executable from the same objects while the user's akseq-qt.exe is running.
#
# WHY THIS EXISTS. `AGENTS.md` forbids killing a running `akseq-qt` (a kill from another process is
# indistinguishable from a crash), and Windows refuses to overwrite a running image, so a normal
# `ninja -C build-ui akseq-qt` fails with LNK1104. Verification still has to be done against the code that
# was just built, so this script extracts the link command ninja would use, renames the output, and runs it.
# The result, `build-ui/ui/akseq-verify.exe`, is byte-for-byte the same code in everything but its name.
#
# It is NOT a packaging path: `tools/package_dist.ps1 -BuildDir build-ui` must still succeed on the
# canonical name before a change reaches the user.
#
# USAGE (from the repo root, after sourcing tools/devshell.ps1):
#   pwsh -NoProfile -File tools/build_verify_exe.ps1
$ErrorActionPreference = "Stop"
Set-Location (Split-Path -Parent $PSScriptRoot)
$commands = & ninja -C build-ui -t commands akseq-qt 2>$null
$line = $commands | Select-Object -Last 1
$marker = '--manifests  -- '
$i = $line.IndexOf($marker)
if ($i -lt 0) { throw "could not find the manifest/link split in ninja's command" }
$tail = $line.Substring($i + $marker.Length).Trim()
$deployAt = $tail.IndexOf(' && C:\WINDOWS\system32\cmd.exe')
if ($deployAt -lt 0) { throw "could not find the deployment tail in ninja's command" }
$tail = $tail.Substring(0, $deployAt).Trim()
$tail = $tail.Replace('akseq-qt.exe', 'akseq-verify.exe')
$tail = $tail.Replace('akseq-qt.lib', 'akseq-verify.lib')
$tail = $tail.Replace('akseq-qt.pdb', 'akseq-verify.pdb')
Write-Host "linking akseq-verify.exe"
& cmd /c "cd /D $((Get-Location).Path)\build-ui && $tail"
if ($LASTEXITCODE -ne 0) { throw "link failed: $LASTEXITCODE" }
Write-Host "linked:" (Get-Item build-ui\ui\akseq-verify.exe).Length "bytes"
