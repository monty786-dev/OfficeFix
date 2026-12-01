# Office 2010 Winlator Helper (v2)

A small window application (`OfficeHelper-x64.exe`, pure Win32, no .NET) that you run **inside a
Winlator / Wine container**. It prepares the container, runs Office 2010 Setup, collects the logs,
and — when Setup fails — **replays the failing package with full Windows Installer logging** to find
out *why*.

> **Read this first**
>
> * It does **not guarantee** a working install. The one real failure analysed so far
>   (`Office64WW.msi`, error 1603) has **no cause recorded anywhere in Setup's log**; the helper's
>   job is to produce that missing evidence, then act on it.
> * Written and unit-tested off-device. The Windows/GUI part has been **syntax-checked but not run
>   on a phone** by its author. Send `report.txt` from the first run.
> * It contains **no Microsoft files, product keys or activation tools.** Bring your own licensed
>   media and key.

## What the Setup log really shows

Analysed from a Winlator 11.2 run (container reported Windows 8.1, `VersionNT 603`):

| Observation | Meaning |
|---|---|
| 19 earlier packages installed OK — **including `Office64MUI`, a 64-bit package** | Wine's MSI engine works, and it *can* install 64-bit MSIs here |
| `Office64WW` (64-bit components, the 20th package) fails with `1603` | The core 32-bit `ProPlusWW` is never started; the 18 `Failed to configure` lines are just the rollback |
| All 203 MSI actions logged for `Office64WW`: 199 succeeded, 4 skipped, **0 failed** | No logged action is the culprit |
| `InstallFinalize` never appears; `1603` lands in the same second as the last `ProcessComponents` | The failure happens after the last action the log shows |
| `Office64WW` runs 64-bit custom actions: `PrepareCAInstallSppPlugin.x64`, `InstallOSppMof.x64`, `MsoXmlEdReg.x64`, `SchedSecureObjects_x64` | **Leads, not proof.** Only a verbose log can say which, if any, is involved |
| `Indirect dependencies…`, `Unable to set a system restore point`, `CheckWDSVersion … ErrorCode: 2`, `Error attaching to OSE` | Harmless noise |
| Rollback deletes the `C:\MSOCache` copy of every package | The replay must read the `.msi` from your media, not from MSOCache |

No missing DLL or registry key is visible, so the helper applies only low-risk tweaks and goes after
the real cause with the **Diagnose** button.

## The window

| Control | What it does |
|---|---|
| **setup.exe** field, *Browse*, *Auto-find* | Your Office 2010 media. Auto-find scans D:–Y: (3 levels, 20 s max) for `setup.exe` + `ProPlus.WW` |
| **Setup log to diagnose** | Optional. Empty = newest `SetupExe*.log` from the helper's `logs` folder or TEMP. Browse to use a saved log |
| **Extra arguments** | Passed to `setup.exe` |
| ☐ *Pass customization file…* | Appears if a `*.MSP` sits next to `setup.exe`; passes it with `/adminfile` |
| **1. Check container** | Writes an environment report (Wine/Windows version, key DLLs builtin-vs-native, DLL overrides, leftovers from earlier attempts, free space) |
| **2. Apply fixes** | The registry tweaks and folders listed below. Reversible |
| **3. Install Office** | Applies the fixes, runs `setup.exe`, copies every log Setup wrote (keys redacted) and explains the result |
| **Diagnose failing package** | Reads the Setup log, takes the failed package's exact command line, and re-runs just that package with `msiexec /l*vx`. Redacts and analyses the verbose log; shows the failing action and the last lines |
| **4. First-run tweaks** | After a successful install |
| **Undo fixes** | Restores every value the helper changed |

The big pane at the bottom is a live log; the same text is saved to `OfficeHelper-logs\report.txt`.

### Recommended flow

1. **1 → 2 → 3.** If Office installs: press **4**, add `Office14\WINWORD.EXE` etc. as Winlator shortcuts.
2. If Setup fails: press **Diagnose failing package**.
   * **msiexec succeeds** → the 64-bit components installed when run directly. Press **3** again;
     Setup should find them already installed and continue with the main product. *(Expected, not
     guaranteed.)*
   * **msiexec fails** → read the "FAILING ACTION / CUSTOM ACTION / last lines" block and send
     `report.txt` plus `logs\msi_verbose_*.log` (already redacted).

## Build it on GitHub (works from a phone browser)

1. GitHub → **New repository** (e.g. `office2010-winlator-helper`).
2. Add each file listed under *Layout* with **Add file → Create new file**; typing `src/main.c` in the
   name box creates the folder. Paste, **Commit**. (Use *Desktop site* in the browser if buttons are
   missing. With a PC/Termux you can `git clone`, copy the files in, `git add . && git commit && git push`.)
3. **Actions** tab → the `build` workflow runs automatically (or *Run workflow*). Green = tests passed
   and both `.exe` files compiled.
4. Download: open the run → *Artifacts* → `OfficeHelper` (zip with `OfficeHelper-x64.exe` and
   `OfficeHelper-x86.exe`), **or** *Releases → Draft a new release →* new tag `v2.0.0` → *Publish*;
   the workflow attaches the `.exe` files to that release.
5. If the build is **red**, open the failed step and send me the last 30 lines.

Local build: `sudo apt install gcc-mingw-w64-x86-64 gcc-mingw-w64-i686 make && make test && make all`.

## Using it in Winlator

1. Copy `OfficeHelper-x64.exe` to a folder on the drive that maps to Android storage (e.g. `D:`).
   **Run it from there** — `OfficeHelper-logs\` is created beside the exe so you can read it without root.
2. Start the container and run the exe like any Windows program (Start → Run, a Winlator shortcut, or
   the Wine command prompt). If x64 does not start, try the x86 build — but **prefer x64**: the x86
   build sees `system32` redirected to `syswow64`, which makes the report and the msiexec replay less
   accurate.

Headless options (no window, output to `report.txt`): `--report-only --tweaks-only --install --diagnose
--post-install --undo`, plus `--setup "PATH" --log "PATH" --args "TEXT" --nomsp`.

## Exactly what it changes

All in `HKEY_CURRENT_USER`; originals saved to `C:\OfficeHelper\undo.ini` before the first change.

| Phase | Change | Why |
|---|---|---|
| Fixes | `Software\Wine\AppDefaults\<exe>` → `Version=win7` for `setup.exe`, `msiexec.exe`, `ose.exe`, `winword/excel/powerpnt/outlook/msaccess/mspub/onenote/infopath.exe` | Office 2010 targets Windows 7; applies **only** to those executables |
| Fixes | `Software\Wine\DllOverrides` → `winemenubuilder.exe=""` | Stops Wine building Linux menu entries while Office registers hundreds of file types |
| Fixes | Creates empty folders Setup uses (`C:\MSOCache\All Users`, `C:\windows\Installer`, Start-menu `Programs`, `Program Files[ (x86)]\Microsoft Office`, `…\Common Files\Microsoft Shared`) | Harmless |
| After install | `Office\14.0\Registration\AcceptAllEulas=1`, `…\Common\General\ShownFirstRunOptin=1`, `…\Common\Graphics\DisableHardwareAcceleration=1` | Pre-answers first-run prompts; best-effort graphics setting |

These are not claimed fixes for the 1603; the log gives no evidence that any of them is needed. They are
low-risk and reversible. The helper deliberately installs **no DLLs**: Office brings its own VC++ runtimes
(the log shows the MSI installing `Microsoft_VC90_*` assemblies itself).

## Privacy — please read

* **Setup logs contain your product key** (`PIDKEY`) **and an encoded copy of it** (`SLD_DPID`, a ~2.5 KB
  blob on every package command line). Never post a raw `SetupExe*.log` publicly.
* Every log the helper copies goes through a redactor that blanks `PIDKEY`, any `AAAAA-BBBBB-…` key,
  and the values of `SLD_DPID` / `SLD_PID` / `SLD_PKU`. UTF-16/binary logs can't be redacted and are
  flagged `NOT redacted` in the report.
* The replay passes Setup's own properties (including those licensing values) to `msiexec`, but the
  command line is **never printed or saved**, and the verbose log it writes is redacted in place.
* Nothing is uploaded; all output stays in `OfficeHelper-logs\` and `C:\OfficeHelper\`.
* v1 of this tool did not redact `SLD_DPID`. If you used v1 and shared its collected logs, treat them as
  containing key material.

## If the verbose replay shows nothing useful

* Your Wine build may ignore `/l*vx`; the helper tells you if no log appeared. Then enable Wine MSI debug
  output in the container settings: environment variable `WINEDEBUG=err+all,warn+msi` (and your Winlator
  build's debug-log option, whose name varies). Search the log for `err:msi` and send ~200 lines before the
  failure.
* Unverified experiments, not known fixes: try the most conservative Box64 preset (often *Stability* /
  *Compatibility*); try another Wine/Box64 version; keep >6 GB free on C:.
* If your Winlator build can create a 32-bit-only container, `Office64WW` is not chained there at all —
  but that is untested for Office 2010.

## Layout

```
.github/workflows/build.yml     CI: unit tests + cross-compile + release upload
src/main.c                      Window app: panel, tweaks, launcher, diagnose-by-replay
src/log_analyzer.c / .h         Pure-C Setup-log + verbose-MSI-log analyzer, redactor, cmdline helpers
tests/test_analyzer.c           Native unit tests (run in CI)
tests/sample_setup_failure.log  Sanitised sample derived from the real failure
Makefile  LICENSE  .gitignore  README.md
```

## Licensing

MIT for this repository. Microsoft Office is not part of it. A volume-license key activates only against a
KMS host or with a MAK; activation is out of scope and nothing here helps with it.
