# Folder-selection integration regression (x64 / x86)

`folder-selection.c` creates real FileOpenDialog/FileSaveDialog COM objects in
an STA, calls Show, obtains its own HWND through IOleWindow, and verifies the
complete UTF-16 result from IShellItem::GetDisplayName(SIGDN_FILESYSPATH).
It does not compile or mock the production file dialog implementation.

Each action checks that the target HWND belongs to the test process. It selects
real list items before NM_DBLCLK, uses BM_CLICK for buttons and TVM_SELECTITEM
for the tree. Control IDs follow Mime's dialog: Back=1001, Up=1002, Tree=1005,
List=1006, Name=1008. No global SendInput, hooks, host input or user-app windows
are used. A missing control/selection is a failure rather than a silent skip.

## Cases

R is a uniquely created `folder-fixture-PID-tick` beside the test executable.
The fixture contains English/leaf, 中文目录, repeat/repeat, manual and draft.txt.
The program refuses to take ownership of a preexisting fixture directory and
normally removes only the files/empty directories it created.

| Case | Action | Exact result |
| --- | --- | --- |
| double-English | Select and double-click English | R/English |
| double-Chinese | Select and double-click 中文目录 | R/中文目录 |
| same-name-child | Open repeat, which contains another repeat | R/repeat |
| back | Open English, select leaf, click Back | R |
| up | Start in English, select leaf, click Up | R |
| tree-parent | Open English, select leaf, choose its parent through the tree | R |
| clear-selection | Select English and clear the list selection | R |
| typed-relative-same-text | Select repeat, type the same text, then open it | R/repeat/repeat |
| typed-absolute | Select English, type the absolute R/manual path, then open English | R/manual |
| initial-SetFileName | SetFileName("manual") before Show | R/manual |
| save-initial-across-folder | Ordinary Save: SetFileName("keep.txt"), open English | R/English/keep.txt |
| save-selected-across-folder | Ordinary Save: select draft.txt, open English | R/English/draft.txt |

All 12 results are checked per ABI (24 across both), including preconditions,
GetFolder, the name edit and HRESULTs. A wrong name edit still proceeds to accept
so the actual returned path is captured. An existing directory or matching
basename is insufficient: repeat/repeat catches a silent extra descent.

## Build

```sh
python3 -I tests/compat/run-folder-selection.py \
  --build /absolute/path/to/build \
  --output /absolute/path/to/folder-tests
```

This is build-only: it neither starts a guest nor changes a drive or settings.
`--arch x64` or `--arch x86` selects one ABI; both are built by default. Omit
--output to use BUILD/folder-selection-tests. The CMake source must match this
checkout, and generated artifacts must stay outside it. The builder reuses the
kernel32/user32/ole32/shell32 import libraries, compiles with -Wall -Wextra -Werror,
checks PE Machine (0x8664 / 0x14c), and records commands, hashes and
`runtime_executed: false` in folder-selection-build.json.

## Run and interpret

Inspect the active VM executable/build before using Mime's ordinary `run`
command. Never invoke a different build against a user's running VM. Keep old
and new results in separate logs. A runtime pass requires exit 0, all 12 CASE
results and `REGRESSION PASS folder-selection 12/12`.

Each case has a 5-second soft deadline: a worker posts WM_CLOSE only to the
process's own windows, including nested alerts. After another 1.5 seconds it
may terminate only itself with status 124. A 75-second process deadline and a
console handler also bound the test. There are no child processes or VM-control
commands. A host timeout alone does not prove guest termination if the VM has
stopped scheduling; record that limitation rather than stopping a user's VM.

FOS_DONTADDTORECENT/FOS_NOCHANGEDIR are used. No client GUID, registry policy or
user file is changed; Save checks its returned path without saving content.
Hard termination/disconnection can leave the small exclusive fixture behind.

This checks Mime's COM/control integration, not native Windows dialog layout,
physical mouse/focus behavior, host rendering or the Quark application itself.
Multiselect, reuse after cancellation, UNC/long paths and network drives remain
outside this fixture. A successful compile is not a runtime pass.
