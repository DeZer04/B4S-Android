# In-app updater

Added 2026-12-08 on top of 0.1.3-dev44 (versionCode 70): the launcher can update itself from this repository's GitHub
releases. Only builds that carry it can update this way; older ones need the new APK installed by hand once.
Code: `Updater.java` (network, rules, download, install), `UpdateFlow.java` (sheets), `UpdateReceiver.java` (the
installer's answer).

- **Where players see it.**
  - Tentang › **Cek Update**, with a line under it saying what the last check found.
  - Pengaturan › Lanjutan › Update aplikasi: **Cek update otomatis** (on by default) and Cek Update Sekarang.
  - A row on Beranda when a newer release is known.
- **The quiet check.** It runs when the launcher opens, at most once per 12 hours. It never runs while the game is
  running or when the launcher was started with `autostart` (the bench scripts). It only adds the Beranda row and never
  opens a sheet by itself.
- **The flow.** The release text opens as "Yang baru di v…", then **Unduh & Pasang**. Android asks once for "Instal
  aplikasi tak dikenal". The APK downloads to the app's cache with a progress sheet. The app then checks it (SHA-256,
  package name, versionCode, signing key) and hands it to `PackageInstaller`. The system shows its confirmation, and the
  app closes when the update is installed.
- **Allowed sources.** The list comes only from `api.github.com`. The APK and its `.sha256` come only from a
  `/<owner>/<repo>/releases/download/` URL on `github.com`, plus the hosts GitHub redirects those to:
  `objects.githubusercontent.com` and `release-assets.githubusercontent.com` (the host GitHub has used for release
  downloads since 2025). Everything is HTTPS, and each redirect is checked.

## While the repository is private

Without a login GitHub answers 404, and the app shows "Belum ada update". These answers are all handled the same way:
- 404 or 401 (the private repository);
- 403;
- the rate limit (60 requests per hour per IP without a login);
- no network;
- an unreadable answer.

For each, a manual check shows "Belum ada update" with a dim reason, and the quiet check stays silent. Logcat gets one
line per distinct result (tag `B4S/update`). The URL is built in
(`api.github.com/repos/PotatoRecomp/B4S-Android/releases?per_page=20`, pre-releases included), so the same APK starts
finding releases as soon as the repository is public, with no rebuild.

## Version names (from 1.1.0, the Utage scheme)

Decided 2026-12-09 (owner): version names follow Sengoku Basara 3 Utage's scheme. The app still compares only the
versionCode (below), so a name never decides an update; the names are for players and testers.

| What | Form | Example |
|---|---|---|
| Release | `MAJOR.MINOR.PATCH` | `1.1.0`, then `1.1.1`, `1.1.2`; `1.2.0` for a large step |
| Hotfix of a release | a fourth number | `1.1.1.1` |
| Test build for testers | `<next release>-devN` | `1.1.1-dev1` |
| Basara 4 Sumeragi Lite | the same name plus `-lite` (gradle `versionNameSuffix`) | `1.1.0-lite` |
| GitHub tag | `v<name>` | `v1.1.0` |
| Release assets | `b4s-<name>-android-arm64.apk`, `b4slite-<name>-android-arm64.apk`, each with `.sha256` | `b4s-1.1.0-android-arm64.apk` |
| ARMv8.0 build (2026-12-10) | the same name and versionCode; asset `b4s-<name>-android-armv8.0.apk` (Lite: `b4slite-<name>-android-armv8.0.apk`) with `.sha256` | `b4s-1.2.0-android-armv8.0.apk` |
| Title | `Basara 4 Sumeragi <name> (build <code>)` | `Basara 4 Sumeragi 1.2.0 (build 131)` |

The changelog headings in `app/src/main/assets/teks/yang-baru.txt` use the same names (`# 1.1.0`). Builds before 1.1.0
used two-number names (`1.0`, `1.0.3`, `1.1`).

## Publishing a release the app offers

1. **Build with a new versionCode**, higher than every build players may have (dev44 = 70, so the next one is 71 or more):
   ```
   powershell -NoProfile -ExecutionPolicy Bypass -File tools\app\build_apk.ps1 -Mode apk -Version 0.1.3-dev45 -Code 71
   ```
   Sign with the same key as the builds out there (see [the signing key](#the-signing-key-owner-decision)).
2. **Upload exactly one APK named `b4s-*.apk`.** Either `b4s-0.1.3-dev45.apk` (the CHECKLIST name) or the build's
   `b4s-0.1.3-dev45-android-arm64.apk` works. If a release has several `b4s-*.apk`, the app takes the one ending in
   `-android-arm64.apk`. With none of those, or with two, it skips the release. The version shown in the app comes from
   this file name.
   - **The ARMv8.0 build** (2026-12-10, docs/research/armv80-2026-12-10.md; `build_apk.ps1 -Mode apk -Cpu v80`) goes in
     the same release as `b4s-<name>-android-armv8.0.apk`, built from the same sources with the same versionCode and key.
     It takes only that asset, and the normal build never does, so each install stays on its own build. A release
     without it has no update for ARMv8.0 installs. Builds older than this rule take any single `b4s-*.apk`: never
     publish a release whose only `b4s-*.apk` is the ARMv8.0 one.
   - **A normal build whose module is built with `+rcpc`** (LDAPR, docs/research/rcpc-2026-12-10.md; `device.txt`
     says `librecomp.so … needs lrcpc`) must come with the ARMv8.0 asset in the same release: phones with LSE but
     without LRCPC (Exynos 9820/9825/990, the Galaxy S10/Note10/S20) update to it through the normal asset, and its
     launcher then sends them to the ARMv8.0 APK.
3. **Add the SHA-256.** Upload `<apk name>.sha256`, made with `sha256sum b4s-0.1.3-dev45.apk >
   b4s-0.1.3-dev45.apk.sha256`, and/or write a line `SHA-256: <hex>` in the release text.
   - GitHub's own asset digest is used too.
   - The download must match every value given. If the values differ, nothing is installed.
   - A release with no SHA-256 at all still works, but the app warns and asks first.
4. **Declare the versionCode** in the release text: `<!-- b4s-version-code: 71 -->`. GitHub does not show HTML
   comments.
5. **Tag and title.** Any tag works (`v0.1.4`, `dev-0.1.3-dev45`). Title example: `Basara 4 Sumeragi 0.1.3-dev45 (build 71)`.
6. **Pre-release or full release.** Both are offered to everyone who has the auto check on. Drafts are never offered. To
   publish a build that the app must not offer, leave out the versionCode marker.
7. **Write the release text for players.** The app shows the text as is:
   - headings and `-` items become cards;
   - tables become plain lines;
   - links, bold and HTML comments are dropped.

   The Indonesian part A of the release notes reads well there.

```sh
sha256sum b4s-0.1.3-dev45.apk > b4s-0.1.3-dev45.apk.sha256
gh release create dev-0.1.3-dev45 -R PotatoRecomp/B4S-Android --prerelease --title "Basara 4 Sumeragi 0.1.3-dev45 (build 71)" \
    --notes-file notes.md b4s-0.1.3-dev45.apk b4s-0.1.3-dev45.apk.sha256 recompa.json
# notes.md contains the line:  <!-- b4s-version-code: 71 -->
# recompa.json (repository root): the Recompa catalog entry, read from the latest release (docs/release/CHECKLIST.md §8)
```

### The versionCode rule

- **Which code a release declares.** The app checks these in order and takes the first it finds:
  1. `b4s-version-code: N` anywhere in the release text (canonical);
  2. `(code N)` or `(build N)` in the release title;
  3. `(code N)` in the release text.

  A release without a code is ignored. This covers today's `dev-0.1.3-dev18` and `recomp-all6c`.
- **Which release is newer.** A release is newer when its code is higher than the installed `BuildConfig.VERSION_CODE`.
  Version names are never compared. Among the newer ones, the highest code wins. The sheet shows the notes of up to the
  three newest.
- **Checks after the download.** The app refuses the APK when any of these fails, with a sentence saying why:
  - the APK's own versionCode is higher than the installed one;
  - the package is `io.github.dezer04.b4s`;
  - the signing certificate matches the installed app's.

  If the declared code and the APK's code differ, the app only logs it.
- **Codes are never reused.** Every published build needs a fresh, higher code.

## The signing key (owner decision)

Android installs an update over the installed app only if the update is signed with the same key. Otherwise the app
says the key differs and offers the release page, and the player must uninstall first.

Today `build_apk.ps1` without `-Signing` signs with the owner PC's debug keystore (`app/build.gradle`,
`signingConfigs.debug`):
- the file: `%USERPROFILE%\.android\debug.keystore`;
- the certificate: `CN=Android Debug`, SHA-256 `c0bebd106e80c41940cafcb46240fae96d25cf3b5048dc5eb02d647f22e63525`.

Every tester build so far carries it (docs/release/CHECKLIST.md §0.3). A build signed on another PC has a different
debug key and does not install over them.

**Decided 2026-12-08 (owner): B, from 1.0.** `F:/keys/b4s/b4s-release.jks` (PKCS12, alias `b4s`, RSA 4096) with
`F:/keys/b4s/signing.properties`, both outside the repository (`.gitignore`: `*.jks`, `*.keystore`,
`signing*.properties`). Certificate `CN=DeZer04, OU=B4S-Android, O=PotatoRecomp`, SHA-256
`5cdf4c03e79c7d59aa4ee19753d71f21834bb73de49c47e20d58755249a25209`. Build: `build_apk.ps1 -Mode apk -Version 1.0
-Code 100 -Signing F:/keys/b4s/signing.properties`. Players on a debug-key build uninstall once. Back up `F:/keys/b4s`.

The options as they were weighed:

- **A. Keep the debug key for all public builds.**
  - Nothing changes for players: every existing tester build updates in place.
  - Back up `debug.keystore` now. It is the only copy: if it is lost, every player must reinstall.
  - Always build releases on this PC, or copy the keystore to the build PC, never into git.
  - The downside: it is a debug key with the well-known password `android`. Anyone who gets the file can sign
    "updates" that the installed app accepts.
- **B. Move to a release key, once.**
  - Make a keystore and build with `-Signing <properties>` (`b4s.keystore`, `b4s.keystorePassword`, `b4s.keyAlias`;
    the key password must equal the store password).
  - Every player then uninstalls once. Settings, the shader cache and the `.pkg` index inside the app are lost;
    `/sdcard/B4S`, saves included, stays.
  - The updater tells them so when it finds the release.
  - Keep the keystore and the properties file out of git: `.gitignore` has no pattern for them yet.
  - Do it before or with the first release the updater offers, not later.
- **C. Rotate the key without a reinstall.** APK Signature Scheme v3 (Android 9+; this app needs 11+) can sign the new
  build with a lineage that goes from the debug key to a new release key:
  ```
  apksigner rotate --out lineage --old-signer --ks debug.keystore --new-signer --ks release.jks
  apksigner sign --ks debug.keystore --next-signer --ks release.jks --lineage lineage b4s-<version>.apk
  ```
  - Installed builds then accept the update.
  - Gradle does not do this: the APK must be re-signed with `apksigner` after the build.
  - The debug key is needed one last time.
  - Untested here: try it on a phone before relying on it.

## Testing before the repository is public

The app reads a test URL instead of GitHub's from either of:
- the system property `debug.b4s.update_url`;
- a line `B4S_UPDATE_URL=<url>` in `/sdcard/B4S/env.txt`.

With a test URL set:
- its own origin is allowed for the list, the APK and the `.sha256`;
- plain HTTP works only for `127.0.0.1` and `localhost` (`res/xml/network_security_config.xml`), so use `adb reverse`;
- the quiet check runs at every launcher open;
- Tentang shows "Sumber update uji: …" in amber.

The installer still takes only an APK with this app's key and a higher versionCode.

1. **Build a test APK.** Use a higher code and its own version name, so the build does not overwrite another APK:
   ```
   powershell -NoProfile -ExecutionPolicy Bypass -File tools\app\build_apk.ps1 -Mode apk -Version 0.1.3-dev44u -Code 71
   mkdir build\update-test
   copy build\apk\b4s-0.1.3-dev44u-android-arm64.apk build\update-test\
   ```
2. **Make the checksum.** In Git Bash, in `build/update-test`:
   `sha256sum b4s-0.1.3-dev44u-android-arm64.apk > b4s-0.1.3-dev44u-android-arm64.apk.sha256`.
3. **Write `build/update-test/releases.json`.** The API's list format; a single release object also works. Use the exact
   byte count for `size`, or leave it out:
   ```json
   [{
     "tag_name": "dev-0.1.3-dev44u", "name": "B4S 0.1.3-dev44u (build 71)", "prerelease": true, "draft": false,
     "published_at": "2026-12-08T12:00:00Z", "html_url": "http://127.0.0.1:8765/",
     "body": "<!-- b4s-version-code: 71 -->\n### Yang baru\n- Uji updater dari server lokal.\n",
     "assets": [
       {"name": "b4s-0.1.3-dev44u-android-arm64.apk", "state": "uploaded",
        "browser_download_url": "http://127.0.0.1:8765/b4s-0.1.3-dev44u-android-arm64.apk"},
       {"name": "b4s-0.1.3-dev44u-android-arm64.apk.sha256", "state": "uploaded",
        "browser_download_url": "http://127.0.0.1:8765/b4s-0.1.3-dev44u-android-arm64.apk.sha256"}
     ]
   }]
   ```
4. **Serve it and point the phone at it.**
   ```
   python -m http.server 8765 --directory build/update-test
   adb reverse tcp:8765 tcp:8765
   adb shell setprop debug.b4s.update_url http://127.0.0.1:8765/releases.json
   ```
   The property is gone after a reboot. Remove it sooner with `adb shell setprop debug.b4s.update_url ""`.
5. **Check on the phone.**
   - Open the launcher: the Beranda row appears.
   - Tentang › Cek Update → "Yang baru di v0.1.3-dev44u" → Unduh & Pasang. The first time, allow "Instal aplikasi tak
     dikenal".
   - Then the system confirmation; the app closes. Reopen it: Tentang shows build 71.
   - On the Poco X6 (HyperOS, Android 16; dev44-updater to dev45, 2026-12-08) the system asked three more things:
     1. When the permission is granted, HyperOS shows a "Danger" sheet: tick "I'm aware of the possible risks", then
        OK after a 9-second countdown.
     2. After "Update", Google Play Protect asks "App scan recommended". "Scan app" sends the APK to Google, so we
        chose "Install without scanning".
     3. Android then wants the owner's PIN or fingerprint ("Install app without scanning?"). Only the owner can do
        this step, and the screen is secure, so screenshots come out black.

     Players see the same, so the release notes should tell them what to pick.

**Other cases to try:**
- No `.sha256` asset and no hash in the body: the app warns and asks first.
- A wrong hash in the `.sha256`: "tidak cocok", nothing is installed.
- A `b4s-version-code` at or below the installed build: "Belum ada update".
- The real GitHub URL (no property set): HTTP 404 while the repository is private → "Belum ada update (repositori belum
  publik)".

Logcat: `adb logcat -s B4S/update`.
