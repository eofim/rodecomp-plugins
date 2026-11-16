# ServerList startup crash — 2026-11-16

Observed in the development client's `plugins/RoDiagnostics.log`, latest
record at 09:19:10 America/Sao_Paulo: `ACCESS_VIOLATION` at
`ServerList.dll+0x13CF`, writing `0x00DE71D8`. The stack identifies
`Ragexe.plugins.exe`; this is separate from older Ragnarok.exe crash dumps.

Offline PE inspection and Capstone decoding of the installed plugin show the
faulting instruction is `mov dword ptr [0xDE71D8], 2`, corresponding to
`g_loginStartMode = 2` in `Plugins/ServerList/ServerList.cpp`. These are local
shell/tool observations, not REA provider evidence or a newly observed run.

The installed exe's SHA-256 is
`5d3da3ddad4fb8a1180aca524c9b5e16528a223d72c6dea58d15620c6e91f465`.
At that address it has `.rdata` (read-only, flags `0x40000040`) containing
string bytes. The build's exe has SHA-256
`3de9bd7d8ec8dd15ddfe703c6f0b0bb14930368796d0c7becce5558a4e184f86`;
its map identifies the address as `g_loginStartMode` and the PE places it in
writable `.data` (`0xC0000040`), initialized to 3. The plugin and installed
executable are therefore from incompatible builds.

## Installer defect

`scripts/build.py --no-exe` correctly reuses the upstream compiled exe, copies
it to staging, applies the loader patch, generates its symbols, and links
plugins against that staging image. Its `--install` block incorrectly also
used `if not args.no_exe` to skip copying the exe into the client. It could
therefore install newly linked plugins while silently keeping an old exe.
This is a demonstrated way to produce the observed incompatible set; the
historical command used for this installation has not been recovered.

The installation now always copies the staging exe and matching optional PDB,
including when upstream compilation was skipped. A missing exe is an error.
An executable basename is required. The existing plugin algorithms, client
memory permissions, network protocol, Shield DLL and backend are unchanged.

## Validation and remaining work

- Three filesystem regression tests passed: replacement of old exe + matching
  symbols while preserving the separate Ragnarok.exe, missing staged exe,
  and rejection of path/extension misuse.
- Rebuilt the exe loader, host and all 13 plugins together in the isolated
  `build/crashfix-coherent-20261116` output, reusing the compiled upstream exe.
- The writable globals used by ServerList must be checked against that staged
  image before deployment. This build is the native 4-card/5-option layout;
  it must not replace an installation requiring the extended 6/9 layout.
- Installation and real GUI startup remain pending confirmation of which
  executable the user is opening. No client files have been replaced here.
- Older Ragnarok.exe fast-fail dumps do not establish the cause of this
  ServerList crash and remain a separate investigation if that is the target.

For a development test, close the client, back up exe + host + plugin binaries
and symbols as a set, then deploy the matching set. Preserve INI files,
`plugins/disabled.txt`, game data and the separate Ragnarok.exe/Shield files.
Validate startup, service selection, login, return to service selection and
normal exit. Compilation alone does not establish that gameplay works.

Rollback: with the client closed, restore the entire backed-up set. Do not mix
the old exe with the new plugins. No antivirus settings or exclusions are part
of this correction.
