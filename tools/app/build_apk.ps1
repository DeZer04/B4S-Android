# B4S-Android app (Phase 5): the native library (libmain.so) and the APK.
#   powershell -File tools\app\build_apk.ps1 -Mode all [-Jobs 2] [-Version 0.1.0] [-Code 1]
# Modes: configure | build | stage | apk | all (configure if needed, build, stage, apk).
#
# The native build has its own tree (build\app-android, -DB4S_APP=ON); build\runtime-android (the adb
# test binaries b4s_gpu/b4s_headless that tools\phone\*.sh push) is not touched.
# stage: the stripped libmain.so and libadrenotools' hook libraries go to build\app-native\jniLibs
# (they must sit in the app's nativeLibraryDir: app/build.gradle keeps useLegacyPackaging), and the
# bundled Turnip (third_party\drivers\vauzi-710-v4.6, Mesa, MIT) to build\app-native\assets\gpu_driver.
# apk: gradle (offline, AGP 8.13.1 / Gradle 9.1 as the sibling ports), signed with the debug key unless
# -Signing names a properties file (b4s.keystore, b4s.keystorePassword, b4s.keyAlias).
# Output: build\apk\b4s-<version>-android-arm64.apk
#
# This PC is short on RAM: keep -Jobs at 2 (each renderer object takes up to ~1 GB to compile).
param(
    [ValidateSet('configure', 'build', 'stage', 'apk', 'all')][string]$Mode = 'all',
    [int]$Jobs = 2,
    [string]$Version = '0.1.0',
    [int]$Code = 1,
    [string]$Signing = '',
    [string]$Ndk = 'E:\Installers\andr_1\ndk\28.2.13676358',
    [string]$Driver = ''
)
$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
$u3 = 'F:\basara_work\U3Wii-Android\third_party'
$cmake = Join-Path $u3 'cmake\bin\cmake.exe'
$ninja = Join-Path $u3 'ninja\ninja.exe'
$bd = Join-Path $root 'build\app-android'
$native = Join-Path $root 'build\app-native'
$logs = Join-Path $root 'build\app-logs'
function P([string]$p) { [IO.Path]::GetFullPath($p).Replace('\', '/') }
New-Item -ItemType Directory -Force $logs | Out-Null
$env:PATH = "$(Split-Path $cmake);$(Split-Path $ninja);$env:SystemRoot\System32;$env:SystemRoot"

function Configure {
    if (-not (Test-Path (Join-Path $Ndk 'build\cmake\android.toolchain.cmake'))) { throw "NDK not found: $Ndk" }
    $a = @('-S', (P (Join-Path $root 'runtime')), '-B', (P $bd), '-G', 'Ninja', "-DCMAKE_MAKE_PROGRAM=$(P $ninja)",
        "-DCMAKE_TOOLCHAIN_FILE=$(P (Join-Path $Ndk 'build\cmake\android.toolchain.cmake'))",
        '-DANDROID_ABI=arm64-v8a', '-DANDROID_PLATFORM=android-30', '-DANDROID_STL=c++_static',
        '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_POSITION_INDEPENDENT_CODE=ON', '-DB4S_APP=ON')
    $ErrorActionPreference = 'Continue'
    & $cmake @a 2>&1 | ForEach-Object { "$_" } | Out-File (Join-Path $logs 'configure.log') -Encoding utf8
    $rc = $LASTEXITCODE
    $ErrorActionPreference = 'Stop'
    "configure exit $rc (log build\app-logs\configure.log)"
    if ($rc -ne 0) { exit $rc }
}

function Build {
    $os = Get-CimInstance Win32_OperatingSystem
    $freeMb = [int]($os.FreePhysicalMemory / 1KB)
    "free memory: $freeMb MB, jobs $Jobs"
    if ($freeMb -lt 1200 -and $Jobs -gt 1) { "low memory: building with 1 job"; $script:Jobs = 1 }
    $ErrorActionPreference = 'Continue'
    & $cmake --build $bd --target b4s_main main_hook file_redirect_hook gsl_alloc_hook hook_impl --parallel $Jobs 2>&1 |
        ForEach-Object { "$_" } | Out-File (Join-Path $logs 'build.log') -Encoding utf8
    $rc = $LASTEXITCODE
    $ErrorActionPreference = 'Stop'
    "build exit $rc (log build\app-logs\build.log)"
    if ($rc -ne 0) { exit $rc }
}

function Stage {
    $strip = Join-Path $Ndk 'toolchains\llvm\prebuilt\windows-x86_64\bin\llvm-strip.exe'
    $libDir = Join-Path $native 'jniLibs\arm64-v8a'
    if (Test-Path $native) { Remove-Item $native -Recurse -Force }
    New-Item -ItemType Directory -Force $libDir | Out-Null
    & $strip --strip-unneeded -o (Join-Path $libDir 'libmain.so') (Join-Path $bd 'libmain.so')
    if ($LASTEXITCODE -ne 0) { throw 'strip libmain.so failed' }
    foreach ($h in 'libhook_impl.so', 'libmain_hook.so', 'libfile_redirect_hook.so', 'libgsl_alloc_hook.so') {
        $src = Get-ChildItem (Join-Path $bd 'adrenotools') -Recurse -Filter $h | Select-Object -First 1
        if (-not $src) { throw "missing hook $h" }
        & $strip --strip-unneeded -o (Join-Path $libDir $h) $src.FullName
        "hook $h"
    }
    # The Turnip build the Poco X6 runs (Adreno 710, docs/devices/poco-x6-turnip-test.md); the app copies it
    # to its private files (adrenotools can only dlopen from there). -Driver picks another .so.
    $drv = if ($Driver) { $Driver } else { Join-Path $root 'third_party\drivers\vauzi-710-v4.6\libvulkan_freedreno.so' }
    if (Test-Path $drv) {
        $assets = Join-Path $native 'assets\gpu_driver'
        New-Item -ItemType Directory -Force $assets | Out-Null
        Copy-Item $drv (Join-Path $assets (Split-Path $drv -Leaf))
        "bundled driver $(Split-Path $drv -Leaf) ($([int]((Get-Item $drv).Length / 1KB)) KB)"
    } else { "no driver bundled ($drv missing): the app then needs /sdcard/B4S/driver/<driver>.so" }
    Get-Item (Join-Path $libDir 'libmain.so') | ForEach-Object { '{0:N1} MB {1}' -f ($_.Length / 1MB), $_.FullName }
}

function Apk {
    $env:JAVA_HOME = 'E:\Installers\andr\jbr'
    $gradle = Join-Path $env:USERPROFILE '.gradle\wrapper\dists\gradle-9.1.0-all\7wzd0jkjit61aq2p43wpjgij9\gradle-9.1.0\bin\gradle.bat'
    if (-not (Test-Path $gradle)) { throw "Gradle 9.1 not found: $gradle" }
    $t = Get-Date
    $gargs = @('--offline', 'assembleRelease', "-Pb4sVersionCode=$Code", "-Pb4sVersionName=$Version")
    if ($Signing) { $gargs += "-Pb4sSigning=$(P $Signing)" }
    Push-Location (Join-Path $root 'app')
    $ErrorActionPreference = 'Continue'
    & $gradle @gargs 2>&1 | ForEach-Object { "$_" } | Out-File (Join-Path $logs 'gradle.log') -Encoding utf8
    $rc = $LASTEXITCODE
    $ErrorActionPreference = 'Stop'
    Pop-Location
    Select-String -Path (Join-Path $logs 'gradle.log') -Pattern 'BUILD|error:|FAIL|went wrong' | Select-Object -First 8 | ForEach-Object { $_.Line }
    if ($rc -ne 0) { "gradle exit $rc (log build\app-logs\gradle.log)"; exit $rc }
    $apk = Get-ChildItem (Join-Path $root 'app\build\outputs\apk\release') -Filter *.apk | Sort-Object LastWriteTime -Descending | Select-Object -First 1
    if (-not $apk -or $apk.LastWriteTime -lt $t) { 'gradle produced no new APK'; exit 1 }
    $outDir = Join-Path $root 'build\apk'
    New-Item -ItemType Directory -Force $outDir | Out-Null
    $out = Join-Path $outDir "b4s-$Version-android-arm64.apk"
    Copy-Item $apk.FullName $out -Force
    "built $out ($('{0:N1}' -f ((Get-Item $out).Length / 1MB)) MB) sha256 $((Get-FileHash $out -Algorithm SHA256).Hash)"
}

switch ($Mode) {
    'configure' { Configure }
    'build' { Build }
    'stage' { Stage }
    'apk' { Apk }
    'all' {
        if (-not (Test-Path (Join-Path $bd 'build.ninja'))) { Configure }
        Build
        Stage
        Apk
    }
}
