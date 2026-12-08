# APK install security plan

Status: **planned, not started.** This is part of milestone M9 (Android apps through Waydroid, decision D8 in [PLAN.md](PLAN.md)). It covers what TantraOS checks when someone opens an `.apk` file to install it directly, outside an app store, and how the user decides whether to go ahead.

## Goals

- Nothing installs without the user seeing what the app can access and confirming.
- Explain the findings in plain language and say how serious each one is, not just list raw Android permission names.
- Catch the common signs of malware and stalkerware before install, offline, without sending the user's files anywhere unless they agree.
- Never let the checker itself be a way into the phone: APK files are untrusted input.
- Fit a 2 GB phone: the scan runs only during an install and uses little memory.

Two things are out of scope:

- Malware can still get past static checks. The scan lowers the risk; it does not prove an app is safe.
- Apps installed from Google Play (when the user has chosen Google apps) are handled by Play's own checks. The installer described here is for APK files opened directly.

## Install flow

```
open .apk (Files, browser download, USB)
  -> "Install unknown apps" allowed for this source?    no -> explain, link to Settings
  -> copy to /data/android/staging (read-only, hashed)
  -> sandboxed scan (tantraos-apkscan)                  fails/times out -> refuse
  -> review screen: app, signer, permissions, warnings, risk level
  -> user confirms (high risk: second confirmation)     cancel -> delete staged copy
  -> install into Waydroid (Android also verifies the signature)
  -> record in install log; staged copy deleted
```

### 1. Source permission

- Like Android, installing APK files is off by default, and the setting is per source: the Files app, the browser, and so on. Settings → Apps → Install unknown apps.
- The first time, the user turns it on for that source, with an explanation of the risk.
- The source is recorded: which app handed over the file and, for browser downloads, the download URL. It is shown on the review screen.

### 2. Staging

- The file is copied to `/data/android/staging/<sha256>.apk`, read-only, before scanning. The scan and the install then use the same bytes, so the file cannot be swapped after the check.
- A size limit (configurable; default 1 GB) and a free-space check (M8) come first.

### 3. Sandboxed scan (`tantraos-apkscan`)

The scanner parses untrusted ZIP, binary XML and DEX data, so it runs isolated:

- bubblewrap (M3.4): no network, read-only access to the staged file only, a private `/tmp`, an unprivileged user, Landlock and seccomp filters.
- cgroup limits: memory at most 256 MB and a CPU time limit; the whole scan is killed after 60 s.
- Output is a JSON report; the installer UI never parses the APK itself.
- Implementation choice: Androguard (Python; it parses manifests and DEX and checks v1–v3 signatures) inside the sandbox, which is quick to build. Switch to a smaller native tool later if memory or start-up time is too high. Decide by measuring in M9.

## Checks

### A. File integrity and structure

| Check | Why | Result if it fails |
|---|---|---|
| Valid ZIP; no duplicate entry names; no `../` or absolute paths | Malformed archives are used to hide content or attack parsers (for example "Janus"-style tricks, path traversal) | Refuse |
| Compression ratio and total unpacked size within limits | Zip bombs | Refuse |
| `AndroidManifest.xml` and `classes.dex` present and parsable | A broken or disguised file | Refuse |
| Embedded APK, DEX or JAR files inside `assets/` or `res/` | Hidden second payload loaded at run time | Warning (high) |
| Native libraries: ABIs present (arm64-v8a needed on the phone) | Will not run, or runs under emulation | Info, or refuse if no usable ABI |

### B. Signature and identity

| Check | Why | Result |
|---|---|---|
| APK signature valid (v2/v3 schemes; v1-only accepted with a warning) | Tampered files fail verification | Refuse if invalid |
| Signed with the Android debug certificate | Test builds, or repackaged apps | Warning (medium) |
| Update of an installed app: the signing certificate matches the installed one (v3 key rotation honoured) | Stops a fake "update" replacing a real app | Refuse if it does not match (Android also refuses) |
| Version code lower than the installed one | Downgrades can bring back fixed security holes | Refuse unless the user turns on a developer option |
| Package name imitates a well-known app (for example `com.whatsapp` with an unknown signer) | Impersonation | Warning (high) |
| Certificate SHA-256 shown on the review screen | Lets experienced users compare with the developer's published fingerprint | Info |

TantraOS keeps a small, updatable list of known signing certificates for popular apps, so the scanner can flag "this says it is App X but is not signed by App X's developer".

### C. Permissions and capabilities

The scanner reads every `uses-permission` and component in the manifest and turns them into plain-language groups:

| Group shown to the user | Example Android permissions | Default level |
|---|---|---|
| Camera, microphone | `CAMERA`, `RECORD_AUDIO` | Medium |
| Location (precise, background) | `ACCESS_FINE_LOCATION`, `ACCESS_BACKGROUND_LOCATION` | Medium; background: high |
| Contacts, calendar, call log | `READ_CONTACTS`, `READ_CALL_LOG`, `READ_CALENDAR` | Medium |
| SMS and calls | `READ_SMS`, `RECEIVE_SMS`, `SEND_SMS`, `CALL_PHONE`, `PROCESS_OUTGOING_CALLS` | High (often abused for fraud and stealing one-time codes) |
| Files and media | `READ_MEDIA_*`, `READ_EXTERNAL_STORAGE`, `MANAGE_EXTERNAL_STORAGE` | Medium; all files: high |
| Draw over other apps | `SYSTEM_ALERT_WINDOW` | High (fake login screens, overlay attacks) |
| Accessibility service | a service with `BIND_ACCESSIBILITY_SERVICE` | High (can read and control the screen) |
| Read notifications | `BIND_NOTIFICATION_LISTENER_SERVICE` | High (reads messages and codes) |
| Device administrator | `BIND_DEVICE_ADMIN` receiver | High (can lock or wipe, is hard to remove) |
| Install other apps | `REQUEST_INSTALL_PACKAGES` | High (dropper behaviour) |
| See all installed apps | `QUERY_ALL_PACKAGES` | Medium |
| Starts at boot, keeps running | `RECEIVE_BOOT_COMPLETED`, foreground services, `REQUEST_IGNORE_BATTERY_OPTIMIZATIONS` | Low; also matters for memory (M8) |
| Network | `INTERNET` | Low; shown so users know an app can send data out |
| VPN, usage stats, set default SMS app, custom permissions | `BIND_VPN_SERVICE`, `PACKAGE_USAGE_STATS`, ... | Medium to high |

Unknown or custom permissions are listed under "Other" with their raw names.

**Combinations raise the level.** These mixes are typical of stalkerware and banking trojans, so they are flagged high:

- accessibility plus overlay
- SMS plus internet plus starting at boot
- notification access plus internet
- device admin plus install-other-apps

### D. App configuration

| Check | Why | Level |
|---|---|---|
| `targetSdkVersion` below what the bundled Android version requires (and below 23 always) | Old target SDKs skip runtime permission prompts and newer restrictions | High below 23, medium otherwise |
| `android:debuggable="true"` | Can be inspected and controlled by debuggers | Medium |
| `usesCleartextTraffic="true"`, or a network security config trusting user certificates | Unencrypted traffic, interception | Low to medium |
| `allowBackup` | Data can be copied off with backup tools | Info |
| `sharedUserId` | Shares identity with other apps by the same signer (deprecated) | Medium |
| Exported components without permission protection | Other apps can drive them | Info (developer quality) |
| Hides its launcher icon (no launcher activity) | Common in stalkerware | High when combined with the permissions above |

### E. Code-level signals (static, from the DEX)

These are hints, not proof; each is shown with its reason.

- Dynamic code loading (`DexClassLoader`, `InMemoryDexClassLoader`) together with network access: downloads code after install. High.
- Known packers and protectors (signatures of common packer libraries and stubs): hides what the code does. Medium.
- Runtime command execution (`Runtime.exec` with `su` or `sh`), root detection or rooting exploits: high for `su`.
- Reflection-heavy or encrypted strings around SMS, accessibility or device-admin APIs: medium.
- Trackers and advertising SDKs, detected by class-name signatures (an open tracker database such as Exodus Privacy's). Listed by name; info level, shown because users care.

### F. Known-bad lists (offline first)

- A local blocklist of SHA-256 hashes and signing certificates of known malware, shipped and updated with OS updates (M6) or a small signed data update.
- YARA rules for common Android malware families, run in the sandbox. Full antivirus engines with large signature databases (for example ClamAV, which needs hundreds of MB of RAM) are too heavy to run by default on 2 GB. They may be an optional download later.
- **Online lookup is opt-in only.** If the user agrees, only the file's hash is sent (never the file) to a reputation service, and the user sees which service. Off by default for privacy.

## Review screen

Shown by a TantraOS system dialog (`tantraos-installer`) above the app that opened the file. The app that handed over the file cannot draw over it or press its buttons.

- App name, icon, package name, version, size, where it came from.
- Signer: "Verified signature", the certificate fingerprint (expandable), and the "new app" or "update from the same developer" status.
- Overall risk: **Low**, **Medium** or **High**, with the top reasons in one sentence each.
- Permissions grouped as in section C, most sensitive first; each explains in plain words what the app could do.
- Warnings from sections A, B, D, E and F.
- Trackers found.
- Buttons:
  - **Cancel** is the default.
  - **Install** becomes active after a 2 s delay, so a stray tap does not install.
  - High risk needs a second, explicit confirmation ("I understand the risks").
  - Refusal results (invalid signature, malformed file, blocklisted) have no install button at all.

After installing, Android's own runtime permission prompts still apply inside Waydroid for apps targeting SDK 23 and later. The review screen tells the user that camera, location and the like will still be asked for when the app first uses them.

## After install

- Install log in `/data/system/install-log`: time, file hash, package, version, signer, source, risk level and the user's decision. Shown in Settings → Apps → app → "Installed from".
- Settings → Apps lists sideloaded apps with their risk level and permissions, and links to Android's permission settings to revoke them.
- Re-scan on update, with the same checks. A new high-risk permission in an update is highlighted ("This update adds: read SMS").
- Waydroid container isolation (M9) and the host sandbox (M3) still apply: Android apps cannot see TantraOS user files except the shared folders the user enabled.

## Tests (part of M9.10)

- A set of test APKs built in CI:
  - a clean app
  - a debug-signed app
  - a tampered app (signature breaks)
  - a zip bomb
  - path traversal entries
  - an over-privileged app (accessibility + overlay + SMS)
  - target SDK 22
  - a fake "update" signed with a different key
  - a hash on the test blocklist
- Each test checks the scanner's report, the risk level and that refusals cannot be installed.
- Fuzz the scanner with malformed ZIP, AXML and DEX inputs inside the sandbox; it must time out or reject, never crash outside the sandbox or install.
- Memory: the scan of a 100 MB APK stays under the 256 MB cgroup limit.

## Order of work

1. Staging, source permission and the sandboxed scanner with sections A–C.
2. Review screen and install log.
3. Sections D–F and the combination rules.
4. Update re-scans, blocklist updates, and opt-in online lookup.
