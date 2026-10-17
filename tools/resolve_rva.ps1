# Resolve a fault offset from the Windows event log to a function and a SOURCE LINE.
#
# Why this exists. When akseq faults, the Application event log records:
#
#     Faulting module name: akseq.exe  ...  Fault offset: 0x000000000001c6d9
#
# That offset is an RVA into akseq.exe, and with the PDB beside it DbgHelp turns it into a
# main.cpp:LINE - a call stack substitute on a machine with no cdb/windbg.
#
# It needs a binary whose .text is byte-identical to the one that crashed, or the RVAs mean nothing.
# That is what a symbol build is for: the real Release flags plus /Zi, with /OPT:REF /OPT:ICF restated
# because /DEBUG silently flips the linker's /OPT default to NOREF and doubles .text.
#
# WHICH BINARY. This was written against the Win32 shell (app/akseq.exe). That shell is retired as of
# docs/archive/17-qt-migration-plan.md phase Q7, so point -Exe at the Qt shell. Nothing here is Win32-specific: it
# resolves an RVA from a PE image and its PDB, which the Qt shell has too.
#
# ⚠ THE PDB IS THE POINT, AND `build-ui` HAS NONE. The migration's single-binary rule now leaves exactly one
# build tree — `build-ui\ui\akseq-qt.exe` — which is a Release build, so it ships no symbols and this tool
# will report the RVA with no function name. Resolving a crash offset needs a tree configured WITH symbols
# (e.g. `-DCMAKE_BUILD_TYPE=RelWithDebInfo` into a separate directory); this used to name `build-sym`, which
# has been deleted. Name whatever binary and PDB the crash report actually points at.
#
# DbgHelp is stateful and a fresh SYMBOL_INFO size is easy to get wrong, so everything happens in ONE
# session and the line lookup is reported even when the name lookup fails.
#
#   pwsh -File tools/resolve_rva.ps1 -Exe <build>\ui\akseq-qt.exe -Rva 0x1c6d9,0x1c0d9,0x12060,0x1e2f0
param(
  [Parameter(Mandatory=$true)][string]$Exe,
  [Parameter(Mandatory=$true)][string[]]$Rva
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$exeFull = if ([System.IO.Path]::IsPathRooted($Exe)) { $Exe } else { Join-Path $root $Exe }
if (-not (Test-Path $exeFull)) { Write-Output "resolve: no binary at $exeFull"; exit 2 }

Add-Type @"
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class Sym2 {
  [StructLayout(LayoutKind.Sequential)]
  public struct SYMBOL_INFO {
    public uint SizeOfStruct; public uint TypeIndex; public ulong Reserved2;
    public uint Index; public uint Size; public ulong ModBase; public uint Flags;
    public ulong Value; public ulong Address; public uint Register; public uint Scope;
    public uint Tag; public uint NameLen; public uint MaxNameLen;
    [MarshalAs(UnmanagedType.ByValArray, SizeConst=2001)] public byte[] Name;
  }
  [StructLayout(LayoutKind.Sequential)]
  public struct IMAGEHLP_LINE64 { public uint SizeOfStruct; public IntPtr Key; public uint LineNumber; public IntPtr FileName; public ulong Address; }

  [DllImport("dbghelp.dll", SetLastError=true, CharSet=CharSet.Ansi)]
  public static extern bool SymInitialize(IntPtr h, string path, bool invade);
  [DllImport("dbghelp.dll", SetLastError=true, CharSet=CharSet.Ansi)]
  public static extern ulong SymLoadModuleEx(IntPtr h, IntPtr file, string image, string module, ulong baseAddr, uint size, IntPtr data, uint flags);
  [DllImport("dbghelp.dll", SetLastError=true, CharSet=CharSet.Ansi)]
  public static extern bool SymFromAddr(IntPtr h, ulong addr, out ulong disp, ref SYMBOL_INFO info);
  [DllImport("dbghelp.dll", SetLastError=true)]
  public static extern bool SymGetLineFromAddr64(IntPtr h, ulong addr, out uint disp, ref IMAGEHLP_LINE64 line);
  [DllImport("dbghelp.dll")]
  public static extern uint SymSetOptions(uint options);

  public static string[] ResolveAll(string exe, ulong[] rvas) {
    SymSetOptions(0x00000002 | 0x00000010 | 0x00000004);
    IntPtr h = new IntPtr(0x5A5A);
    if (!SymInitialize(h, null, false)) return new string[] { "SymInitialize failed " + Marshal.GetLastWin32Error() };
    ulong baseAddr = SymLoadModuleEx(h, IntPtr.Zero, exe, null, 0, 0, IntPtr.Zero, 0);
    if (baseAddr == 0) return new string[] { "SymLoadModuleEx failed " + Marshal.GetLastWin32Error() };
    string[] outp = new string[rvas.Length];
    for (int i = 0; i < rvas.Length; i++) {
      ulong addr = baseAddr + rvas[i];
      var si = new SYMBOL_INFO();
      si.Name = new byte[2001];
      // The published SYMBOL_INFO is 88 bytes with a one-byte name; anything else and SymFromAddr
      // answers ERROR_INVALID_PARAMETER (87) while SymGetLineFromAddr64 quietly keeps working.
      si.SizeOfStruct = 88;
      si.MaxNameLen = 2000;
      ulong disp;
      string name;
      if (SymFromAddr(h, addr, out disp, ref si)) {
        int len = 0; while (len < 2000 && si.Name[len] != 0) len++;
        name = Encoding.ASCII.GetString(si.Name, 0, len) + "+0x" + disp.ToString("x");
      } else { name = "no symbol (err " + Marshal.GetLastWin32Error() + ")"; }
      var li = new IMAGEHLP_LINE64();
      li.SizeOfStruct = (uint)Marshal.SizeOf(typeof(IMAGEHLP_LINE64));
      uint ldisp;
      string where = "no line info";
      if (SymGetLineFromAddr64(h, addr, out ldisp, ref li) && li.FileName != IntPtr.Zero)
        where = Marshal.PtrToStringAnsi(li.FileName) + ":" + li.LineNumber;
      outp[i] = name + "   @ " + where;
    }
    return outp;
  }
}
"@

# `pwsh -File script.ps1 -Rva a,b` passes "a,b" as ONE argument, so split here.
$Rva = $Rva | ForEach-Object { $_ -split ',' } | Where-Object { $_.Trim().Length -gt 0 }
$vals = @()
foreach ($r in $Rva) {
  $t = $r.Trim() -replace '^0[xX]', ''
  $vals += [Convert]::ToUInt64($t, 16)
}

Write-Output ("resolve: {0}" -f $exeFull)
Write-Output ("resolve: PDB present = {0}" -f (Test-Path ([System.IO.Path]::ChangeExtension($exeFull,'.pdb'))))

# The MAP file, when the linker was asked for one: authoritative function names, no DbgHelp quirks.
$mapPath = [System.IO.Path]::ChangeExtension($exeFull, '.map')
$mapSyms = @()
if (Test-Path $mapPath) {
  foreach ($line in Get-Content $mapPath) {
    if ($line -match '^\s+0001:([0-9a-fA-F]{16})\s+(\S+)\s+([0-9a-fA-F]{16})\s+(\S+)') {
      $mapSyms += [pscustomobject]@{ Rva=[Convert]::ToUInt64($matches[1],16); Name=$matches[4] }
    }
  }
  $mapSyms = $mapSyms | Sort-Object Rva
  Write-Output ("resolve: {0} symbols read from {1}" -f $mapSyms.Count, (Split-Path $mapPath -Leaf))
}

$res = [Sym2]::ResolveAll($exeFull, [ulong[]]$vals)
for ($i = 0; $i -lt $vals.Count; $i++) {
  $fn = ''
  if ($mapSyms.Count -gt 0) {
    $enc = $mapSyms | Where-Object { $_.Rva -le $vals[$i] } | Select-Object -Last 1
    if ($enc) { $fn = "  [map: {0}+0x{1:x}]" -f $enc.Name, ($vals[$i] - $enc.Rva) }
  }
  Write-Output ("  RVA 0x{0:x}  ->  {1}{2}" -f $vals[$i], $res[$i], $fn)
}
