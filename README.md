# SteamVR Desktop Enhance

[简体中文](README.zh-CN.md) · **English**

A Windows utility that improves the SteamVR desktop view. It provides three independent components:

| Component | Purpose |
|---|---|
| **HDR colour correction** | Fixes the washed-out, overexposed desktop view seen when Windows HDR is enabled |
| **Elevated-window input** | Lets the desktop view click and type into windows running as administrator |
| **UAC guard** | Temporarily suppresses elevation prompts while SteamVR is running, and restores the exact previous setting on exit |

The project is derived from [wliked69/SteamVR-Desktop-HDR-Fix](https://github.com/wliked69/SteamVR-Desktop-HDR-Fix)
and is distributed under the MIT licence.

---

## Requirements

- Windows 10 version 1809 (build 17763) or later, x64
- SteamVR installed through Steam
- An HDR-capable display for the HDR component (the other two work on any display)
- No Visual C++ redistributable: every binary links the CRT statically

---

## Installation

Run `SteamVR-Desktop-Enhance-Setup-<version>.exe` and select the components you need.
The installer locates SteamVR automatically (including libraries on other drives) and registers
itself under **Apps & features**.

| Component | Default | What gets installed |
|---|---|---|
| HDR colour correction | selected | `dxgi.dll` proxy and `steamvr_desktop_enhance.ini` inside `SteamVR\bin\win64` |
| Elevated-window input | selected | `sde_input_helper.exe`, a scheduled task running as the current user at `Highest` |
| UAC guard | not selected | `sde_service.exe` registered as the `SteamVRDesktopEnhance` service |

If SteamVR is running during installation, the installer asks whether to close it, because
`dxgi.dll` cannot be replaced while `vrserver.exe` or any other SteamVR process has it mapped.

### Uninstallation

Use **Apps & features**, or run `unins000.exe` from the installation directory. The uninstaller
removes the service, the scheduled task and the installed files, then restores a third-party
`dxgi.dll` from `.orig.bak` if one existed before installation.

---

## Component 1 — HDR colour correction

### Problem

With Windows HDR enabled, the SteamVR desktop view captures the desktop through the legacy 8-bit
`IDXGIOutput1::DuplicateOutput` path. The HDR frame from DWM is read as if it were SDR, so the
image appears overexposed and desaturated.

### Approach

A transparent proxy named `dxgi.dll` is placed next to the SteamVR binaries. Windows resolves DLL
imports from the application directory first, so `vrdashboard.exe` loads the proxy instead of the
system DXGI. The proxy activates **only** inside `vrdashboard.exe` (and optionally
`DesktopPlus.exe`); every other process, including all VR games, is forwarded to
`C:\Windows\System32\dxgi.dll` without touching a single function pointer.

For the desktop view the proxy:

1. Detects that the output is in HDR mode and upgrades the capture to
   `IDXGIOutput5::DuplicateOutput1` with `FP16` scRGB;
2. Reads the current SDR white level from Windows
   (`DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL`);
3. Runs a D3D11 full-screen pass that performs brightness-preserving gamut compression
   (Rec.2020/P3 → sRGB), optional `MHC2` ICC calibration, ITU-R BT.2390 EETF tone mapping with
   highlight desaturation, and 8-bit triangular dithering;
4. Returns a standard `BGRA8_UNORM` frame to SteamVR.

On an SDR display the capture path is passed through unchanged.

### Configuration

`SteamVR\bin\win64\steamvr_desktop_enhance.ini` (UTF-16 LE, hot-reloaded about two seconds after
saving):

```ini
[HDR]
tone_map_mode=0
contrast=1.0
saturation=1.0
highlight_desat=0.35
enable_icc=0
icc_strength=0.6
icc_path=

[Input]
enable_admin_input=1
```

| Key | Values | Description |
|---|---|---|
| `tone_map_mode` | `0` / `1` / `2` | `0` balanced BT.2390 (default), `1` film/video BT.2390, `2` classic desktop |
| `contrast` | `0.8`–`1.3` | Contrast adjustment |
| `saturation` | `0.5`–`1.5` | Saturation adjustment |
| `highlight_desat` | `0.0`–`1.0` | Natural desaturation of extreme highlights |
| `enable_icc` | `0` / `1` | Apply a Windows HDR Calibration `.icc` profile |
| `icc_strength` | `0.0`–`2.0` | Strength of the ICC colour matrix |
| `icc_path` | path | Profile location; relative paths resolve against the ini |
| `enable_admin_input` | `0` / `1` | Enables the elevated-window input component |

---

## Component 2 — Elevated-window input

### Problem

Windows enforces User Interface Privilege Isolation: a medium-integrity process cannot inject input
into a high-integrity window. `vrdashboard.exe` runs at medium integrity and emits input through
`USER32!SendInput`, so Task Manager, an elevated console, Regedit and similar windows can be seen
in the desktop view but not clicked or typed into. `SendInput` fails silently, which is why the
only symptom is a single `SendInput failed` line in the SteamVR log.

### Approach

The installer registers a scheduled task that starts `sde_input_helper.exe` as the current
interactive user at `Highest` run level. Because the task is created by an administrator and
triggered at logon, starting SteamVR never raises a prompt.

Inside `vrdashboard.exe` the proxy enumerates every loaded module that imports `USER32!SendInput`
(`vrdesktop.dll` and `vrdesktop_graphics_capture.dll` are both covered) and replaces the import
table slot, so no instruction bytes are patched:

- target window is a normal window → the original `SendInput` is called directly, with unchanged
  behaviour and latency;
- target window is elevated → the batch is queued and sent over a named pipe to the helper, which
  performs the injection at high integrity.

The decision uses the integrity level of the foreground window and of the window under the cursor.
Once a press begins, the whole press/release cycle stays on the helper; otherwise the matching
`UP` event could be dropped by UIPI when a drag crosses into a normal window, leaving a stuck
button. The helper also releases every tracked key and button when the client disconnects.

### Window switcher fallback

The desktop view decides whether it can interact with the foreground window by probing the process
that owns it. It calls `OpenProcess(PROCESS_QUERY_INFORMATION)`, which Windows denies with
`ERROR_ACCESS_DENIED` as soon as the target runs at a higher integrity level. SteamVR then logs

```
Will not cache name for PID: <pid>, reason: 5
Unable to interact with foreground window. Displaying window switcher.
```

and replaces the desktop view with its own window list (similar in appearance to Task View, but it
is SteamVR's own UI and no `Win+Tab` is involved), which makes an elevated window impossible to work
with even though the input bridge can already deliver clicks and keys to it.

While this component is enabled the proxy therefore also hooks `OpenProcess` inside the desktop view
process. A request that is denied, asks only for query access, and comes from the desktop view is
retried with `PROCESS_QUERY_LIMITED_INFORMATION`, which *is* granted for elevated targets and is
sufficient for everything the desktop view does with the handle — `QueryFullProcessImageName`,
`GetModuleFileNameEx`, and `OpenProcessToken` + `GetTokenInformation` all succeed (verified against
an elevated process from a medium-integrity one). Requests that carry write-like access
(`PROCESS_VM_WRITE`, `PROCESS_DUP_HANDLE`, `PROCESS_TERMINATE`, …) are never downgraded and keep
failing. When the bridge is not available the hook does nothing, so SteamVR's fallback stays intact.

### Security model

The helper is an input bridge between medium and high integrity, so it is locked down:

- only connections from the same user SID and the same session are accepted;
- the client image path must match `HKLM\SOFTWARE\SteamVRDesktopEnhance\AllowedClientPath` and must
  carry a valid Valve Authenticode signature, so a writable Steam library cannot be used to gain
  elevation;
- the pipe ACL grants only the current user, remote clients are rejected, and a single instance is
  allowed;
- injection is refused unless the active desktop is `Default`, which excludes the lock screen and
  the UAC consent desktop;
- the client verifies that the pipe server is the helper under `%ProgramFiles%`, so a forged pipe
  server cannot harvest keystrokes.

---

## Component 3 — UAC guard

The `SteamVRDesktopEnhance` service (LocalSystem, delayed automatic start) watches for SteamVR:

| State | Action |
|---|---|
| `vrserver.exe` starts | sets `ConsentPromptBehaviorAdmin` to `0`, so elevation no longer prompts |
| SteamVR exits | restores the exact previous value, including the case where the value did not exist |
| Service restart or crash | reads the persisted original value and restores it before resuming |

Only that single value is changed. `EnableLUA` is never touched, no reboot is required, and
credential prompts and the secure desktop still behave normally. The original value is persisted in
`HKLM\SOFTWARE\SteamVRDesktopEnhance`, which only administrators can write.

The component is optional and not selected by default, because it lowers the strength of the
elevation prompt while SteamVR is running. If the machine already runs with
`ConsentPromptBehaviorAdmin=0`, enabling it is a no-op and the restore writes back `0`.

To disable it, run the installer again and clear the checkbox, or stop the service and set
`UacGuardMode` to `0`.

---

## Diagnostics

`sde_diag.exe` in the installation directory performs a read-only inspection and prints one verdict:

```powershell
& "$env:ProgramFiles\SteamVR Desktop Enhance\sde_diag.exe" --verbose
```

| Verdict | Meaning | Suggested action |
|---|---|---|
| `READY` | All checks pass and the logs prove that injection reached an elevated window | None |
| `NOT_INSTALLED` | SteamVR not found, or `dxgi.dll` is missing or foreign | Run the installer |
| `DISABLED_BY_CONFIG` | Proxy healthy, but `enable_admin_input=0` | Set it to `1`, or reinstall with the component selected |
| `TASK_MISSING_OR_DISABLED` | The scheduled task is absent or disabled | Reinstall with the input component selected |
| `TASK_NOT_HIGHEST` | The task is not at `HighestAvailable` | Reinstall to repair the task |
| `HELPER_MISCONFIGURED` | Helper binary missing, or the whitelist does not match the current SteamVR path | Run the installer |
| `HELPER_NOT_RUNNING` | Enabled, but no helper in the current session | Sign out and back in, or reinstall |
| `CLIENT_REJECTED` | The helper refused `vrdashboard.exe` (path or signature mismatch) | Check the helper log |
| `NEVER_INJECTED` | Deployment healthy, no injection recorded yet | Open the desktop view and click an elevated window |

Exit codes: `0` ready, `1` a check failed, `2` warnings only. `--steamvr "<path>"` overrides
SteamVR detection.

### Logs

| File | Contents |
|---|---|
| `%TEMP%\steamvr_desktop_enhance.log` | Proxy: capture format, tone mapping, module hooks, pipe state (rotated at 1 MB) |
| `%TEMP%\steamvr_desktop_enhance_helper.log` | Helper: client verification, injected batches, release events |
| `C:\ProgramData\SteamVR Desktop Enhance\service.log` | Service: UAC guard transitions |

---

## Known limitations

- The UAC consent desktop cannot be operated by mouse. This is enforced by Windows and no
  user-mode program can bypass it; enabling the UAC guard avoids most prompts, and credential
  prompts still require a physical keyboard.
- Windows belonging to a different user account can only be operated if the integrity levels allow it.
- The scheduled task is created by an administrator, so a standard user cannot start it manually.
  If `sde_input_helper.exe` is killed, sign out and back in, or run the installer again.
- A SteamVR update that replaces `dxgi.dll` removes the proxy; run the installer again.

---

## Building from source

Requirements: Visual Studio 2022 or later with the C++ desktop workload (or standalone Build Tools),
plus Inno Setup 6 or 7.

```powershell
# Binaries only
src\build.cmd

# Binaries, installer and source archive in dist\
powershell -ExecutionPolicy Bypass -File scripts\build_release.ps1
```

Outputs:

- `files\dxgi.dll` — transparent proxy (HDR pipeline and input forwarding client)
- `files\sde_input_helper.exe` — high-integrity input helper
- `files\sde_service.exe` — UAC guard service and task registration
- `files\sde_diag.exe` — read-only diagnostic tool

The build locates the MSVC toolchain through `vswhere.exe`, enables `/guard:cf`, links the CRT
statically and passes `/Brepro`, so the same source produces byte-identical binaries and the
published SHA-256 can be verified.

---

## Repository layout

```text
SteamVR-Desktop-Enhance/
├── files/                  Prebuilt binaries and the configuration template
├── installer/              Inno Setup script and task registration helpers
├── scripts/                build_release.ps1
├── src/                    C++ and MASM sources, build.cmd
├── legacy/                 Archived 1.x scripts, superseded by the installer
├── CHANGELOG.md
└── LICENSE
```

---

## Licence and credits

MIT. The HDR capture and tone-mapping pipeline originates from
[wliked69/SteamVR-Desktop-HDR-Fix](https://github.com/wliked69/SteamVR-Desktop-HDR-Fix); this
repository extends it with the installer, the elevated-window input component, the UAC guard and
the diagnostic tool. SteamVR is a trademark of Valve Corporation. This project is not affiliated
with or endorsed by Valve.
