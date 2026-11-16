# Host C-drive aliases and KDE MIME database isolation

## Regression

Run `python3 -I tests/compat/run-path-alias.py` from the complete source tree. This
host-only fixture compiles the production `host/paths.c` with ASan and UBSan, stubs
only allocation and host-mount discovery, and creates its own temporary directory.
It does not start/stop Mime or access the daily Windows drive.

Both an ordinary C root and a symlinked C root are checked: lexical and canonical
root/children, a not-yet-created child, sibling-prefix rejection, C-drive priority
over host mounts, other mount mapping, Z fallback, and a nonexistent root. Before
the fix, a launcher that calls `realpath()` maps the symlink target to Z: (or to a
matching host mount), although it is the same C drive. The mapper must recognize
both prefixes without matching similarly named sibling directories.

`--source /path/to/old/paths.c` supports a before/after comparison. The old mapper
fails four symlink assertions; the fixed mapper passes 24 total assertions.

## Local desktop stall identified on 2026-11-16

`$XDG_DATA_HOME/mime` is the freedesktop shared MIME-info database directory. It is
not a private namespace for the Windows runtime. Placing a large, actively changing
`drive_c` beneath it makes KDE KSycoca timestamp checking and rebuilding traverse
Windows application directories on KWin's main thread. The observed stack was:

`GlobalShortcutsRegistry::refreshServices -> KService::serviceByStorageId ->
KSycoca::ensureCacheValid -> checkDatabase -> needsRebuild / KBuildSycoca::recreate`.

Five bounded stack captures, independent Wayland round trips, and a same-binary
before/after relocation isolated this source of desktop-wide pauses. The installed
KF6Service directory visitor explicitly skips symlink directories.

For the affected installation, the user authorized shutting down the VM normally,
renaming the existing drive on the same filesystem to
`~/.local/share/mime-vm/drive_c`, and retaining
`~/.local/share/mime/drive_c -> ../mime-vm/drive_c`. The directory inode and all
79,864 inventory entries were unchanged across the rename. The standard MIME
files, machine.ini and drives.ini stayed in place. No C-drive copy, reset or
application reinstall was performed.

This is an explicit deployment operation, not an automatic migration in path
initialization: clients must not move a live VM's drive. Do not replace the legacy
symlink with a real directory, or move all of `~/.local/share/mime`, which also
contains genuine desktop MIME data. The default data-root layout is not changed
by this patch; new installations still need a separately designed migration/default
policy. A backend swap or reduced vCPU count is not a fix for this cache collision.

## Validation boundary

The path mapper change is separate from the directory relocation. Application
startup, independent compositor latency, API regressions and manual mouse feedback
must be recorded separately. Short tests do not certify all drawing, video-editing,
black-screen, crash or long-term stability scenarios.
