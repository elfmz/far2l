# SmartRename — a file renaming plugin for far2l

*Русская версия: [README.md](README.md)*

**Version:** 2.2.0

Rename files using a template with macros: the old name, the old extension,
a sequential number with a configurable start value, and a regex substitution
on the name.

## Features

- Invoked from the plugins menu: **F11 → "Rename files..."**
- Processes the **selected files** of the active panel; if nothing is selected,
  the file under the cursor
- New-name template with macros:

  | Macro | Meaning |
  |---|---|
  | `[N]` | old file name **without extension** |
  | `[E]` | old file extension **without the dot** |
  | `[C]` | sequential number: start value + file position in the list (from 0); padded with leading zeros to the "Number width" |
  | `[RN's/…/…/']` | regex substitution on the name **without extension** (see below) |

  Macros can also be written in lowercase (`[n]`, `[e]`, `[c]`, `[rn'…']`),
  combined with any text and used several times.
- The start number is set in a separate dialog field (digits only)
- **"Number width"** — the minimum digit count for `[C]`: the number is padded
  with leading zeros (width 3: `5` → `005`, `42` → `042`); default 1 — no padding
- The template, the start number, the number width and the interface flag are
  remembered between runs (`~/.config/far2l/plugins/smartrename/config.ini`);
  the template field has a history
- Existing files are **not overwritten**: if the target name is taken,
  the file is skipped and counted as an error. The existence check is
  separate — see the "Internals" section for the exceptions
- Directories are renamed as well (for them `[E]` is the part after the last dot,
  if any); `..` and `.` are skipped
- After the run the panel is refreshed and a summary is shown:
  how many were renamed, how many names were unchanged, how many errors
- The **"Preview"** button (the default, Enter) shows an "old name → new name"
  list for all files **before renaming**. In the preview **"Execute"** performs
  the rename, **"Cancel"** (the default, Enter) returns to the template — a
  stray Enter renames nothing
- The **"Safe interface logic"** flag (on by default) sets these default
  buttons. With it off, the default button is **"Execute"** ("Rename") in both
  the main dialog and the preview. Toggled in the plugin configuration:
  **Options (F9) → "Plugins configuration" → "Rename files"**

### How the name is split

- `photo.jpg` → `[N]` = `photo`, `[E]` = `jpg`
- `archive.tar.gz` → `[N]` = `archive.tar`, `[E]` = `gz`
- `Makefile` → `[N]` = `Makefile`, `[E]` = empty
- `.bashrc` → `[N]` = `.bashrc`, `[E]` = empty (a leading dot is not an extension)
- With no extension, `[E]` expands to nothing and a dot immediately before
  `[E]` is dropped: `Makefile` with the template `[N].[E]` stays `Makefile`,
  with no trailing dot

### The `[RN]` regex macro

`[RN's/pattern/replacement/flags']` applies a regular expression to the file name
**without extension** (`[N]`) and inserts the substitution result. The extension
is appended separately via `[E]`, e.g. `[RN's/…/…/'].[E]`.

- **pattern** — a regular expression (ECMAScript syntax, `std::wregex`);
- **replacement** — the replacement string; `$1`, `$2` — capture groups, `$&` — the whole match;
- **flags** — `i` (case-insensitive), `g` (all matches; without `g` — first only).

The delimiter is the character after `s` (usually `/`); inside the pattern and
replacement it is escaped as `\<delimiter>` (`\/` when the delimiter is `/`).
A pair of backslashes `\\` does not escape the delimiter (unless the delimiter
itself is `\`, in which case `\\` is an escaped delimiter):
in the pattern it denotes a literal backslash (passed to the regex
as `\\`), in the replacement it collapses to a single backslash. A lone `\` before
other characters is preserved (e.g. `\d`). If there is no match, the name is unchanged.
An invalid regular expression produces an error message and no renaming is performed.

## Template examples

| Template | Start number | Before | After |
|---|---|---|---|
| `photo_[C].[E]` | 1 | `img001.jpg`, `img002.jpg` | `photo_1.jpg`, `photo_2.jpg` |
| `[N]_copy.[E]` | — | `report.pdf` | `report_copy.pdf` |
| `[C].[E]` | 100 | `a.txt`, `b.txt` | `100.txt`, `101.txt` |
| `[C].[E]` | 7, width 3 | `a.txt`, `b.txt` | `007.txt`, `008.txt` |
| `[N] ([C]).[E]` | 5 | `song.mp3` | `song (5).mp3` |
| `prefix_[N].[E]` | — | `doc.odt` | `prefix_doc.odt` |
| `[N].[E]` | — | `Makefile` | `Makefile` (no trailing dot) |
| `[RN's/IMG_(\d+)/photo_$1/'].[E]` | — | `IMG_001.jpg` | `photo_001.jpg` |
| `[RN's/\s+/_/g'].[E]` | — | `my file.txt` | `my_file.txt` |
| `[RN's/^/prefix_/'].[E]` | — | `doc.txt` | `prefix_doc.txt` |
| `[RN's/abc/xyz/i'].[E]` | — | `ABC.txt` | `xyz.txt` |
| `[RN's/\\/X/'].[E]` | — | `a\b.txt` | `aXb.txt` |

If the template does not contain `[C]`, the number does no harm: it is simply unused.
The template `[N].[E]` leaves names unchanged (such files are counted as "unchanged").

## Localization

The plugin interface is translated into English and Russian. The translation files
live in `configs/plug/` and are copied next to the plugin module at build time
(`Plugins/SmartRename/plug/`):

| File | Language |
|---|---|
| `SmartRenameEng.lng` | English (fallback if the far2l language is not supported) |
| `SmartRenameRus.lng` | Russian |

The language is chosen automatically from the current far2l interface language
(Options → Main settings → Language). The `.lng` strings follow the order of the
`M*` enumeration in `src/SmartRename.cpp` — when adding new strings the order must
match in both files and in the enumeration.

**Help (F1):** press **F1** in the plugin dialog to open the built-in far2l help
with the macro description and usage. Help files:
`configs/plug/SmartRenameEng.hlf` and `configs/plug/SmartRenameRus.hlf`
(topic `Contents`, language chosen by the far2l help language).

## Building

From the root of the far2l repository:

```bash
cmake -B _build -DCMAKE_BUILD_TYPE=Release
cmake --build _build --target SmartRename
```

If the build directory is already configured (like `_build` in this repository),
the second command is enough.

Build output:

```
_build/install/Plugins/SmartRename/plug/SmartRename.far-plug-wide
```

Disable the plugin at build time: `-DSMARTRENAME=no`.

## Installation and running

far2l looks for plugins **relative to its own location**: it recursively scans the
`Plugins` directory next to far2l (files `*.far-plug-*`).

### Option 1: run the built far2l (easiest)

The build already puts the plugin where it belongs:

```bash
cd /path/to/far2l/_build/install
./far2l
```

Then **F11 → "Rename files..."**.

### Option 2: install into an existing far2l

```bash
# system-wide install (requires root)
sudo cp -r _build/install/Plugins/SmartRename /usr/lib/far2l/Plugins/

# or a portable build
cp -r _build/install/Plugins/SmartRename /path/to/far2l/Plugins/
```

Restart far2l — plugins are loaded at startup.

### Option 3: personal plugins directory (no root)

In far2l: **F9 → Options → External module manager settings →
"Personal plugins path"** — set a directory, e.g.
`~/.config/far2l/Plugins`, and copy `SmartRename` there:

```bash
mkdir -p ~/.config/far2l/Plugins
cp -r _build/install/Plugins/SmartRename ~/.config/far2l/Plugins/
```

The same without the dialog, via a startup switch:

```bash
far2l -set:System.PersonalPluginsPath=$HOME/.config/far2l/Plugins
```

## Usage

1. Open a directory with files in far2l.
2. Select the files to rename (Insert / Ctrl+T, etc.).
   Without a selection only the file under the cursor is processed.
3. **F11 → "Rename files..."**
4. In the dialog:
   - **New name template** — e.g. `photo_[C].[E]`
     (Up/Down arrows — template history);
   - **Start number** — the number to start counting from (default 1);
   - **Number width** — the minimum digit count for `[C]`, padded with leading
     zeros (default 1 — no padding);
   - the **"Preview"** button (the default, Enter) — an "old name → new name"
     list without renaming; in it **"Execute"** — rename, **"Cancel"** (the
     default, Enter) — return to the template;
   - the **"Rename"** button — perform immediately, **"Cancel"** (Esc) — exit.

The "Safe interface logic" flag is toggled separately from renaming:
**Options (F9) → "Plugins configuration" → "Rename files"** — a checkbox with
OK/Cancel.
5. A summary message appears and the panel is refreshed.

The numbering order is the order of files in the panel (respecting the current sort).
File number = start number + its position in the list, starting from 0.

### Limitations

- The plugin works only with a file panel (not a plugin panel and not the tree).
- The new name must not contain `/`; an empty name, `.` and `..` are rejected.
- Taken names are not overwritten — such files are skipped with an error
  (the check is separate; exceptions are described in "Internals").
- Files are renamed within the same directory; moving to another directory is not supported.

## Internals

A single file `src/SmartRename.cpp`, four far2l API exports:

| Export | Purpose |
|---|---|
| `SetStartupInfoW` | stores `PluginStartupInfo`/`FSF`, reads settings from the ini |
| `GetPluginInfoW` | the F11 menu item "Rename files..." |
| `OpenPluginW` | template dialog, renaming, panel refresh |
| `GetMinFarVersionW` | minimum far2l version |

Renaming is done with `MoveFileEx` (WinPort) without the
`MOVEFILE_REPLACE_EXISTING` flag: the function refuses if the target name
already exists, so taken names are skipped. The existence check happens
inside the `MoveFileEx` implementation as a separate call before the rename,
so a race with a concurrently created destination file is theoretically
possible; a destination symlink whose target cannot be resolved (dangling
link, symlink loop) is not detected by the check and gets replaced.
The file list is obtained via
`FCTL_GETSELECTEDPANELITEM` (or `FCTL_GETCURRENTPANELITEM` without a selection),
the directory via `FCTL_GETPANELDIR`, and the panel is refreshed with
`FCTL_UPDATEPANEL` + `FCTL_REDRAWPANEL`.
