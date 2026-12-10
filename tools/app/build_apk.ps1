# B4S-Android app (Phase 5): the native library (libmain.so) and the APK.
#   powershell -File tools\app\build_apk.ps1 -Mode all [-Jobs 2] [-Version 0.1.0] [-Code 1]
# Modes: configure | build | stage | apk | all (configure if needed, build, stage, apk).
#
# The native build has its own tree (build\app-android, -DB4S_APP=ON); build\runtime-android (the adb
# test binaries b4s_gpu/b4s_headless that tools\phone\*.sh push) is not touched.
# stage: the stripped libmain.so and libadrenotools' hook libraries go to build\app-native\jniLibs
# (they must sit in the app's nativeLibraryDir: app/build.gradle keeps useLegacyPackaging), and the
# bundled Turnip (third_party\drivers\vauzi-710-v4.6, Mesa, MIT) to build\app-native\assets\gpu_driver.
# The librecomp.so of -Recomp (default build\librecomp\librecomp.so, from tools\deps\fetch_deps.sh recomp) is
# staged too when it exists; without it the APK runs all of the game's code under FEX. So is
# build\bloodframe\libbloodframe.so (tools\framegen\build_bloodframe.sh), the optional frame generation.
# apk: gradle (offline, AGP 8.13.1 / Gradle 9.1 as the sibling ports), signed with the debug key unless
# -Signing names a properties file (b4s.keystore, b4s.keystorePassword, b4s.keyAlias). -Online lets
# Gradle download what it lacks (the first build on a new PC).
# Output: build\apk\b4s-<version>-android-arm64.apk
# -Edition normal|lite|both (default normal): B4S, 2026-12-09, the app's flavors (app/build.gradle). lite is B4S Lite
# (io.github.dezer04.b4s.lite, /sdcard/B4S-Lite), built from the same sources and native libraries and signed with the
# same key: build\apk\b4slite-<version>-android-arm64.apk (docs/research/lite-edition-2026-12-09.md, part B).
# -Cpu arm64|v80 (default arm64): B4S, 2026-12-10, v80 is the ARMv8.0 build for phones whose cores lack LSE (Snapdragon
# 460/662/665/680/685; docs/research/armv80-2026-12-10.md), with -Mode apk only: its libmain.so and librecomp.so come from
# -Armv80 (default build\armv80; build_native_linux.sh CPU=v80 and build_module.sh MARCH=armv8-a on Linux) and go over a
# copy of the staged libraries in build\app-native-armv80 (hooks too when -Armv80 has them). Same package and key as the
# normal build: build\apk\b4s-<version>-android-armv8.0.apk (b4slite- with -Edition lite).
# -Pgo <folder> (B4S, 2026-12-10, docs/research/pgo-thinlto-2026-12-10.md): the PGO profiling build for testers, with
# -Mode apk only: <folder>'s libmain.so (build_native_linux.sh PGO=generate: $WS/out-pgogen/jniLibs/arm64-v8a, or with
# -Cpu v80 out-armv80-pgogen) over a copy of the staged libraries (those of build\app-native-armv80 with -Cpu v80) in
# build\app-native-pgo; gradle -Pb4sPgo=true (versionName + "-pgo", the launcher's note, Kirim Log takes the counters).
# Same package and key: give it the versionCode installed now, so the normal APK goes back over it.
# Output: build\apk\b4s-<version>-pgo-android-<abi>.apk (b4slite- with -Edition lite).
#
# Tools: the defaults are the owner's paths; elsewhere pass -Ndk, -Cmake, -Ninja, -JavaHome, -Gradle, or put
# cmake, ninja and gradle on PATH (JAVA_HOME from the environment). The sources outside the repository
# (krixsan's PC port, SDL 3.4.4, libadrenotools) come from third_party\ext when it exists
# (tools\deps\fetch_deps.sh; -Ext another folder), else from the CMake defaults (the owner's sibling trees).
# This PC is short on RAM: keep -Jobs at 2 (each renderer object takes up to ~1 GB to compile).
param(
    [ValidateSet('configure', 'build', 'stage', 'apk', 'all')][string]$Mode = 'all',
    [int]$Jobs = 2,
    [string]$Version = '0.1.0',
    [int]$Code = 1,
    [string]$Signing = '',
    [ValidateSet('normal', 'lite', 'both')][string]$Edition = 'normal',
    [ValidateSet('arm64', 'v80')][string]$Cpu = 'arm64',
    [string]$Armv80 = '',
    [string]$Pgo = '',
    [string]$Ndk = 'E:\Installers\andr_1\ndk\28.2.13676358',
    [string]$Driver = '',
    [string]$Recomp = '',
    [string]$Ext = '',
    [string]$Cmake = '',
    [string]$Ninja = '',
    [string]$JavaHome = '',
    [string]$Gradle = '',
    [switch]$Online
)
$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
$u3 = 'F:\basara_work\U3Wii-Android\third_party'
# A tool: the given path, else the owner's, else the one on PATH (looked up before PATH is narrowed below).
function Tool([string]$given, [string]$owner, [string]$name) {
    if ($given) { return $given }
    if (Test-Path $owner) { return $owner }
    $c = Get-Command $name -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($c) { return $c.Source }
    return ''
}
$cmake = Tool $Cmake (Join-Path $u3 'cmake\bin\cmake.exe') 'cmake'
$ninja = Tool $Ninja (Join-Path $u3 'ninja\ninja.exe') 'ninja'
$gradle = Tool $Gradle (Join-Path $env:USERPROFILE '.gradle\wrapper\dists\gradle-9.1.0-all\7wzd0jkjit61aq2p43wpjgij9\gradle-9.1.0\bin\gradle.bat') 'gradle'
$extDir = if ($Ext) { $Ext } elseif (Test-Path (Join-Path $root 'third_party\ext')) { Join-Path $root 'third_party\ext' } else { '' }
$bd = Join-Path $root 'build\app-android'
$native = Join-Path $root 'build\app-native'
$logs = Join-Path $root 'build\app-logs'
function P([string]$p) { [IO.Path]::GetFullPath($p).Replace('\', '/') }
New-Item -ItemType Directory -Force $logs | Out-Null
$toolDirs = @($cmake, $ninja) | Where-Object { $_ } | ForEach-Object { Split-Path $_ }
$env:PATH = (@($toolDirs) + "$env:SystemRoot\System32", $env:SystemRoot) -join ';'

function Configure {
    if (-not (Test-Path (Join-Path $Ndk 'build\cmake\android.toolchain.cmake'))) { throw "NDK not found: $Ndk (-Ndk)" }
    if (-not $cmake -or -not $ninja) { throw 'cmake or ninja not found (-Cmake, -Ninja, or put them on PATH)' }
    $a = @('-S', (P (Join-Path $root 'runtime')), '-B', (P $bd), '-G', 'Ninja', "-DCMAKE_MAKE_PROGRAM=$(P $ninja)",
        "-DCMAKE_TOOLCHAIN_FILE=$(P (Join-Path $Ndk 'build\cmake\android.toolchain.cmake'))",
        '-DANDROID_ABI=arm64-v8a', '-DANDROID_PLATFORM=android-30', '-DANDROID_STL=c++_static',
        '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_POSITION_INDEPENDENT_CODE=ON', '-DB4S_APP=ON')
    if ($extDir) {
        $a += "-DPCPORT_REPO=$(P (Join-Path $extDir 'Basara-4-Sumeragi-Native-PC'))",
            "-DSDL3_INCLUDE=$(P (Join-Path $extDir 'SDL\include'))", "-DSDL3_SOURCE=$(P (Join-Path $extDir 'SDL'))",
            "-DADRENOTOOLS_SOURCE=$(P (Join-Path $extDir 'libadrenotools'))"
        "sources outside the repository from $extDir"
    }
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
    if (-not $cmake) { throw 'cmake not found (-Cmake, or put it on PATH)' }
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
    # The recompiled game code (release recomp-all6c; already stripped).
    $rc = if ($Recomp) { $Recomp } else { Join-Path $root 'build\librecomp\librecomp.so' }
    if (Test-Path $rc) {
        Copy-Item $rc (Join-Path $libDir 'librecomp.so')
        "bundled librecomp.so ($([int]((Get-Item $rc).Length / 1MB)) MB)"
    } else { "no librecomp.so ($rc missing): the game's code runs under FEX only" }
    # B4S FRAMEGEN: the optional frame generation library (Bloodframe, MIT; tools/framegen/build_bloodframe.sh),
    # loaded only when the player turns it on with their own Lossless.dll. Without it the setting stays off.
    $bf = Join-Path $root 'build\bloodframe\libbloodframe.so'
    if (Test-Path $bf) {
        Copy-Item $bf (Join-Path $libDir 'libbloodframe.so')
        "bundled libbloodframe.so ($([int]((Get-Item $bf).Length / 1KB)) KB)"
    } else { "no libbloodframe.so ($bf missing): frame generation unavailable in this APK" }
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

# -Cpu v80: build\app-native-armv80 = the staged libraries (build\app-native) with -Armv80's .so files over them.
function StageArmv80 {
    $from = Join-Path $native 'jniLibs\arm64-v8a'
    $v80 = if ($Armv80) { $Armv80 } else { Join-Path $root 'build\armv80' }
    foreach ($so in 'libmain.so', 'librecomp.so') {
        if (-not (Test-Path (Join-Path $v80 $so))) { throw "-Cpu v80: no $so in $v80 (-Armv80)" }
    }
    if (-not (Test-Path (Join-Path $from 'libmain.so'))) { throw "-Cpu v80: nothing staged in $from (-Mode stage first)" }
    $libDir = Join-Path $root 'build\app-native-armv80\jniLibs\arm64-v8a'
    if (Test-Path (Split-Path $libDir)) { Remove-Item (Split-Path $libDir) -Recurse -Force }
    New-Item -ItemType Directory -Force $libDir | Out-Null
    Copy-Item (Join-Path $from '*.so') $libDir
    Get-ChildItem $v80 -Filter *.so | ForEach-Object {
        Copy-Item $_.FullName (Join-Path $libDir $_.Name) -Force
        "ARMv8.0 $($_.Name) sha256 $((Get-FileHash $_.FullName -Algorithm SHA256).Hash)"
    }
}

# -Pgo: build\app-native-pgo = the staged libraries (those of -Cpu's build) with -Pgo's instrumented libmain.so.
function StagePgo {
    $from = if ($Cpu -eq 'v80') { Join-Path $root 'build\app-native-armv80\jniLibs\arm64-v8a' } else { Join-Path $native 'jniLibs\arm64-v8a' }
    $lib = Join-Path $Pgo 'libmain.so'
    if (-not (Test-Path $lib)) { throw "-Pgo: no libmain.so in $Pgo" }
    if (-not (Test-Path (Join-Path $from 'libmain.so'))) { throw "-Pgo: nothing staged in $from" }
    $libDir = Join-Path $root 'build\app-native-pgo\jniLibs\arm64-v8a'
    if (Test-Path (Split-Path $libDir)) { Remove-Item (Split-Path $libDir) -Recurse -Force }
    New-Item -ItemType Directory -Force $libDir | Out-Null
    Copy-Item (Join-Path $from '*.so') $libDir
    Copy-Item $lib (Join-Path $libDir 'libmain.so') -Force
    "PGO libmain.so sha256 $((Get-FileHash $lib -Algorithm SHA256).Hash)"
}

function Apk {
    if ($JavaHome) { $env:JAVA_HOME = $JavaHome }
    elseif (Test-Path 'E:\Installers\andr\jbr') { $env:JAVA_HOME = 'E:\Installers\andr\jbr' }
    elseif (-not $env:JAVA_HOME) { throw 'no JDK: pass -JavaHome (JDK 17 or newer) or set JAVA_HOME' }
    if (-not $gradle) { throw 'Gradle 9.1 not found (-Gradle <gradle.bat>, or gradle on PATH)' }
    $t = Get-Date
    # Each edition: its gradle flavor's task and output folder, and its APK's name.
    $editions = @{ normal = @('assembleNormalRelease', 'normal', 'b4s'); lite = @('assembleLiteRelease', 'lite', 'b4slite') }
    $picked = if ($Edition -eq 'both') { @('normal', 'lite') } else { @($Edition) }
    $gargs = @($picked | ForEach-Object { $editions[$_][0] }) + @("-Pb4sVersionCode=$Code", "-Pb4sVersionName=$Version")
    if (-not $Online) { $gargs = @('--offline') + $gargs }
    if ($Signing) { $gargs += "-Pb4sSigning=$(P $Signing)" }
    if ($Cpu -eq 'v80') { StageArmv80; $gargs += '-Pb4sCpu=armv8.0' }
    if ($Pgo) { StagePgo; $gargs += '-Pb4sPgo=true' }
    $abi = if ($Cpu -eq 'v80') { 'armv8.0' } else { 'arm64' }
    $kind = if ($Pgo) { '-pgo' } else { '' }
    Push-Location (Join-Path $root 'app')
    $ErrorActionPreference = 'Continue'
    & $gradle @gargs 2>&1 | ForEach-Object { "$_" } | Out-File (Join-Path $logs 'gradle.log') -Encoding utf8
    $rc = $LASTEXITCODE
    $ErrorActionPreference = 'Stop'
    Pop-Location
    Select-String -Path (Join-Path $logs 'gradle.log') -Pattern 'BUILD|error:|FAIL|went wrong' | Select-Object -First 8 | ForEach-Object { $_.Line }
    if ($rc -ne 0) { "gradle exit $rc (log build\app-logs\gradle.log)"; exit $rc }
    $outDir = Join-Path $root 'build\apk'
    New-Item -ItemType Directory -Force $outDir | Out-Null
    foreach ($e in $picked) {
        $flavor = $editions[$e][1]
        $apk = Get-ChildItem (Join-Path $root "app\build\outputs\apk\$flavor\release") -Filter *.apk -ErrorAction SilentlyContinue |
            Sort-Object LastWriteTime -Descending | Select-Object -First 1
        if (-not $apk -or $apk.LastWriteTime -lt $t) { "gradle produced no new $e APK"; exit 1 }
        $out = Join-Path $outDir "$($editions[$e][2])-$Version$kind-android-$abi.apk"
        Copy-Item $apk.FullName $out -Force
        "built $out ($('{0:N1}' -f ((Get-Item $out).Length / 1MB)) MB) sha256 $((Get-FileHash $out -Algorithm SHA256).Hash)"
    }
}

if ($Pgo -and $Mode -ne 'apk') { throw '-Pgo packs the instrumented libmain.so built on Linux: use it with -Mode apk' }
if ($Cpu -eq 'v80' -and $Mode -ne 'apk') { throw '-Cpu v80 packs the ARMv8.0 libraries built on Linux: use it with -Mode apk' }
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
