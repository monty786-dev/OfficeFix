# Office 2010 Winlator Helper

A tiny, dependency-free Windows program (`OfficeHelper-x64.exe`) that you run **inside a
Winlator / Wine container** to prepare it for a Microsoft Office 2010 install, run Office
Setup for you, and — if Setup fails — turn the failure into a readable report.

> **Read this first — what it can and cannot do**
>
> * It applies a small set of documented, reversible Wine settings, finds your Office media,
>   launches `setup.exe`, collects every log Setup writes, and explains the result.
> * It does **not** guarantee a working install. Whether Office 2010 installs under a given
>   Winlator / Wine / Box64 combination depends on things this program cannot change.
>   It was written and unit-tested off-device; **the Windows part has not been run on a phone
>   by its author.** Treat the first run as an experiment and send back `report.txt`.
> * It contains **no Microsoft files, no product keys, no activation tools**. You supply your
>   own legitimately licensed Office 2010 media and key.

## What a real failure looked like (why the helper exists)

A Setup log from Winlator 11.2 (the container reported Windows 8.1: `VersionNT 603`, build 9600) showed:

| Observation | Meaning |
|---|---|
| 19 earlier packages (language/MUI/proofing) installed fine | Wine's MSI engine, the MSXML6 check, OSE and the MSOCache copy evidently work |
| `Office64WW.msi` failed, `ErrorCode: 1603` | The **64-bit components** package failed — the core 32-bit `ProPlusWW` was never even started |
| Everything after that is `Rolling back chain` | The 18 `Failed to configure` lines are *consequences*, not causes |
| `Indirect dependencies are not supported`, `Unable to set a system restore point`, `CheckWDSVersion ... ErrorCode: 2` | Harmless noise — they also appear in healthy logs |
| No `Return value 3` action anywhere | **The log does not say why 1603 happened.** It is a client-side log without server-side MSI detail |

So: no missing DLL or registry key is visible in that log. The helper therefore (a) applies only
low-risk, well-known tweaks, and (b) makes the *next* run capture the evidence needed to find the
real cause, instead of guessing.

## Repository layout

```
.github/workflows/build.yml   CI: unit tests + cross-compile + release upload
src/main.c                    Win32 helper (report, tweaks, launcher, log collector)
src/log_analyzer.c / .h       Pure-C Setup-log analyzer + product-key redactor
tests/test_analyzer.c         Native unit tests
tests/sample_setup_failure.log  Sanitised sample of the failure above
Makefile  LICENSE  .gitignore  README.md
```

## Build it on GitHub (works from a phone browser)

1. Create a GitHub account → **New repository** → name it e.g. `office2010-winlator-helper`
   → Public or Private → **Create repository**.
2. Add each file listed above. In the web UI use **Add file → Create new file**, type the full
   path in the name box (typing `src/main.c` creates the folder automatically), paste the file
   content, **Commit changes**. On a phone, switch the browser to *Desktop site* if the buttons
   are missing. (With a PC or Termux you can instead `git clone`, copy the files in, `git add .`,
   `git commit`, `git push`.)
3. Open the **Actions** tab. The `build` workflow starts automatically after the first commit
   to `main` (or press **Run workflow**). A green check means: tests passed and both `.exe`
   files compiled.
4. Get the program, either way:
   * **Artifact:** open the finished run → *Artifacts* → `OfficeHelper` (a zip containing
     `OfficeHelper-x64.exe` and `OfficeHelper-x86.exe`).
   * **Release (direct download):** *Releases → Draft a new release → Choose a tag →* type
     `v1.0.0` → *Create new tag* → **Publish**. The workflow re-runs and attaches both `.exe`
     files to that release.
5. If the build is **red**, open the failed step and send me the last 30 lines — it is most
   likely a one-line compile fix.

Prefer building locally? On Debian/Ubuntu/Termux-proot:
`sudo apt install gcc-mingw-w64-x86-64 gcc-mingw-w64-i686 make && make test && make all`
→ `dist/OfficeHelper-x64.exe`.

## Using it in Winlator

1. Copy `OfficeHelper-x64.exe` to a folder on the drive that maps to your Android storage
   (the same `D:` where your Office folder lives). **Run it from there** — the report and logs
   are written next to the exe, so you can open them without root.
2. Start your container and run the exe like any other Windows program (Start menu → Run, a
   Winlator shortcut, or the Wine command prompt: `D:\OfficeHelper-x64.exe`).
   If x64 does not start, try `OfficeHelper-x86.exe`.
3. Answer the prompts:
   1. apply the Wine tweaks (recommended)
   2. it searches D:–Y: for `setup.exe` + `ProPlus.WW` (20 s max), else shows a file picker
   3. if a customization file (`*.MSP`) sits beside `setup.exe` it asks whether to pass it with
      `/adminfile`
   4. start Setup (10–30 min under emulation — keep Winlator in the foreground)
4. When Setup ends you get a summary dialog. Everything is also in
   `OfficeHelper-logs\report.txt`, and every log Setup wrote is in `OfficeHelper-logs\logs\`.
5. On success, answer *Yes* to apply the first-run tweaks, then add
   `C:\Program Files (x86)\Microsoft Office\Office14\WINWORD.EXE` (and EXCEL, POWERPNT …)
   as Winlator shortcuts.

### Command-line options

| Option | Effect |
|---|---|
| *(none)* | Guided mode, asks before each step |
| `--yes` | Never ask, answer yes (no dialogs) |
| `--setup "D:\path\setup.exe"` | Skip the search |
| `--args "/adminfile my.MSP"` | Extra arguments passed to `setup.exe` |
| `--report-only` | Only write the environment report |
| `--tweaks-only` | Apply tweaks, do not run Setup |
| `--post-install` | Apply first-run tweaks |
| `--undo` | Restore every registry value this tool changed |

## Exactly what it changes

Everything is in `HKEY_CURRENT_USER`. Original values are saved to `C:\OfficeHelper\undo.ini`
before the first change, and `--undo` restores them.

| Phase | Key / value | Why |
|---|---|---|
| Before Setup | `Software\Wine\AppDefaults\<exe>` → `Version = win7` for `setup.exe`, `msiexec.exe`, `ose.exe`, `winword/excel/powerpnt/outlook/msaccess/mspub/onenote/infopath.exe` | Office 2010 targets Windows 7. Applies **only to those executables**; the rest of the container keeps its Windows version |
| Before Setup | `Software\Wine\DllOverrides` → `winemenubuilder.exe = ""` | Stops Wine creating Linux menu entries/associations while Office registers hundreds of file types |
| Before Setup | Creates empty folders: `C:\MSOCache\All Users`, `C:\windows\Installer`, Start-menu `Programs`, `Program Files[ (x86)]\Microsoft Office`, `...\Common Files\Microsoft Shared` | Harmless; makes sure Setup's targets exist |
| After install | `Office\14.0\Registration\AcceptAllEulas = 1`, `Office\14.0\Common\General\ShownFirstRunOptin = 1`, `Office\14.0\Common\Graphics\DisableHardwareAcceleration = 1` | Pre-answers first-run dialogs; turns off hardware graphics (best-effort — harmless if ignored) |

It deliberately does **not** install DLLs. Office 2010 brings its own VC++ runtimes (your log shows
the `Microsoft_VC90_*` side-by-side assemblies being installed by the MSI itself), and the report
lists which key DLLs are Wine built-ins vs native files so a genuinely missing one is visible.

## Getting the real error (when it still fails)

`1603` is a generic code; the cause is in the *server-side* MSI log, which Office Setup's normal
log does not include. In rough order of effort:

1. **Send `OfficeHelper-logs\report.txt`.** It records the environment, what was applied, the
   exit code, and which package failed. Product keys in collected logs are blanked automatically
   (binary/UTF-16 logs are flagged as *not* redacted — check them before sharing).
2. **Turn on Wine MSI diagnostics** in your Winlator container settings: add the environment
   variable `WINEDEBUG` = `err+all,warn+msi`, and enable your Winlator build's debug-log option
   (its name/location varies between builds). Re-run, then search the saved log for `err:msi`
   and send the ~200 lines before the Office64WW failure. Use `+msi` (very verbose) only if asked.
3. **Cheap experiments** (unverified — they are common first moves for emulated installers, not
   known fixes for this error): switch the container to the most conservative Box64 preset
   (often named *Stability* or *Compatibility*); try a different Wine/Box64 version in the
   container; make sure there is plenty of free space (the report warns below ~6 GB).
4. If your Winlator build can create a **32-bit-only** container, that avoids the 64-bit
   components package entirely — but I have not verified that this works for Office 2010.

## Licensing and privacy

* This repository is MIT-licensed; Microsoft Office is not part of it.
* Use your own licensed installation media and product key. A volume-license key only activates
  against a KMS host or with a MAK — activation is out of scope and nothing here helps with it.
* The helper sends nothing anywhere. All output stays in the folders named above.
