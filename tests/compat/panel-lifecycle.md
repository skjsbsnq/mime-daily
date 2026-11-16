# Owned bare popup / Wayland panel lifecycle

`panel-lifecycle.c` is a visual integration regression, not part of the unattended `run-followup.py` suite. It creates only its own windows and does not access vendor programs, user drawings, or application configuration. Build for x64 or x86 using the same freestanding Clang/LLD flags as the other compat tests, linking kernel32, user32, and gdi32.

Run through the intended daily/frozen Mime only after verifying the active VM/build. Never run a different build to probe a live user VM. Capture the host desktop at each `PHASE` marker (the program pumps messages for 2.5 seconds per phase). A guest `IsWindowVisible` result or successful process exit is **not** a visual pass.

Expected images:

| Phase | Panel |
| --- | --- |
| show | magenta rectangle |
| move | yellow rectangle at its new position, no old magenta copy |
| hide | no colored panel, despite the parent not repainting |
| reshow_cached | yellow rectangle is visible again without an explicit new guest repaint |
| reshow | cyan rectangle |
| resize_reshow | cyan rectangle at the new position/size |
| rapid | cyan rectangle after repeated hide/show |
| owner_hide | parent and panel absent |
| owner_reshow | parent and cyan panel restored |
| final_hide | panel absent |
| destroy | panel absent |

Fail if any `FAIL` line is printed or any expected image differs. `LIFECYCLE API PASS` alone does not certify host pixels. A desktop image check can count unique test colors, but must also inspect placement/geometry; unrelated desktop colors must not be counted as panel pixels.

2026-11-14 local evidence: unchanged baseline guest API reported hidden while 12,600 yellow host pixels remained. A host-only fix explicitly detached the last Wayland buffer after dropping the panel renderer. x64/x86 extended runs showed zero test-color pixels at hide/final_hide/owner_hide/destroy and correctly restored cached/new content. The existing window-style activation/message regression remains separate and unchanged.
