# Security policy

8Cetra opens files it did not create: PSF/MiniPSF sets, `.psflib` libraries, SNES/NES/N64 ROMs,
`.spc` snapshots, GameCube/Wii disc images and extracted trees, 2SF sets, MIDI and SoundFont files, and
project files. Those are binary formats from third parties, and a malformed one is the interesting case
for this policy. The app also writes files when it imports or exports.

## Supported versions

Only the latest release receives fixes. If you are reporting from an older build, say which version it
is; the first answer may be "check 0.8.x".

## Reporting a vulnerability

**Do not open a public issue for a security problem.**

Use GitHub's private vulnerability reporting: go to the
[Security tab](https://github.com/matvtssf/8Cetra/security) and choose **Report a vulnerability**. That
opens a private advisory visible only to the maintainer.

If the Security tab does not offer that button, open a normal issue that says only that you have a
security report and need a private channel. Do not put the details, a reproducer, or the affected file in
a public issue.

## What belongs here

- Memory-safety defects reachable from a file: out-of-bounds read or write, use-after-free, integer
  overflow in a size calculation, an unbounded allocation that a small file can trigger.
- A crash that looks steerable: a corrupted pointer, a write to an address derived from file bytes,
  control flow that follows input.
- Path traversal or arbitrary file write during import, extraction or export (for example a set member
  that escapes the chosen output folder).
- Weaknesses in the update path: a feed or asset that can be substituted, a redirect that is followed
  when it should not be, a hash that is not checked.
- Code execution through a project file, a sample bank, a SoundFont, or an Impulse Tracker module.

## What does not belong here

- Wrong notes, wrong instruments, wrong pitch or volume, a file that fails to open, a hang, or a plain
  crash that only needs a fix. Those are ordinary bugs: use the bug report form.
- Feature requests.
- Reports about a game's own files being copyrighted. That is not a software vulnerability.

## What to include

- The 8Cetra version (Help > About 8Cetra) and the platform.
- The file format and, if you can, a minimized file that still reproduces the problem. Do not send a
  commercial ROM or a full rip; reduce it, or describe the offset and bytes that matter.
- What happens: the crash text, the address, or the operation that misbehaves.
- If you built from source, an AddressSanitizer or debugger trace is the most useful attachment.

## What to expect

This is a one-person project, so replies are best effort. A confirmed report gets an advisory and a fix
in the next release; credit in the advisory if you want it. There is no bug bounty.
