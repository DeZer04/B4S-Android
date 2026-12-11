/*
 * Basara 4 Sumeragi download page: reads the browser (GPU name, client hints, User-Agent), asks site/detect.js which
 * APK fits, loads the latest release from the GitHub API and draws the page in Indonesian or English.
 *
 * Testing the phone path on a PC: add URL parameters, e.g. ?gpu=Mali-G57%20MC2&model=SM-A155F&android=14 (any of
 * them; the page then marks the result "simulated"). ?lang=en / ?lang=id picks the language.
 */
(function () {
  'use strict';

  // --- settings ---------------------------------------------------------------------------------------------------
  const CONFIG = {
    /** The GitHub owners tried in order for releases/latest (the first that answers with APKs wins). */
    OWNERS: ['PotatoRecomp', 'DeZer04'],
    REPO: 'B4S-Android',
    PAGE_URL: 'https://potatorecomp.github.io/B4S-Android/',
    /** sessionStorage: the release JSON (only the fields used) for this long. */
    CACHE_KEY: 'b4s-release-v1',
    CACHE_MS: 30 * 60 * 1000,
    FETCH_MS: 9000,
    LANG_KEY: 'b4s-lang',
  };

  const D = window.B4SDetect;
  const state = { lang: 'id', decision: null, sim: false, release: null, releaseError: '' };

  // --- texts ------------------------------------------------------------------------------------------------------
  // Plain strings go in with textContent; the data-th keys and the functions return markup made here, with every
  // value from outside (GPU and model names, file names, release names) passed through esc().
  const esc = (s) => String(s == null ? '' : s).replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' })[c]);
  const PRESETS = {
    id: { 0: 'Kualitas', 1: 'Seimbang', 2: 'Ringan', 4: 'Tinggi', 5: 'Super Ringan', 6: 'Ultra Ringan', 9: 'Kentang' },
    en: { 0: 'Quality', 1: 'Balanced', 2: 'Light', 4: 'High', 5: 'Super Light', 6: 'Ultra Light', 9: 'Potato' },
  };
  const STATUS = {
    id: { tested: 'teruji di HP tester', try: 'bisa dicoba', fallback: 'cadangan', 'not-advised': 'tidak disarankan', cannot: 'tidak bisa' },
    en: { tested: 'tested on testers’ phones', try: 'worth trying', fallback: 'fallback', 'not-advised': 'not advised', cannot: 'won’t work' },
  };

  const T = {
    id: {
      docTitle: 'Basara 4 Sumeragi · Unduh APK',
      tagline: 'Port fan tidak resmi Sengoku Basara 4 Sumeragi (PS4) untuk HP Android arm64. Halaman ini memilihkan APK yang cocok untuk HP-mu.',
      recTitle: 'APK untuk HP ini',
      checking: 'Memeriksa HP ini…',
      sup: { ok: 'Didukung', slow: 'Jalan, tapi sangat berat', untested: 'Belum diuji tester', unknown: 'GPU tidak terbaca', unsupported: 'Tidak didukung' },
      notAndroidTitle: 'Buka halaman ini di HP Android-mu',
      notAndroidText: 'Halaman ini memilih APK dengan memeriksa GPU dan CPU HP yang membukanya. Buka alamat ini di HP yang akan dipakai main:',
      iosText: 'Basara 4 Sumeragi hanya untuk HP Android (arm64). Tidak ada versi iPhone atau iPad.',
      manualLink: 'Atau pilih sendiri dari <a href="#semua">daftar semua APK</a>.',
      edition: { normal: 'Basara 4 Sumeragi', lite: 'Basara 4 Sumeragi Lite' },
      tagNormal: 'Biasa',
      download: 'Unduh APK',
      downloadOther: (ed) => ed === 'lite' ? 'Unduh edisi Lite' : 'Unduh edisi biasa',
      otherNote: (ed) => ed === 'lite'
        ? 'Mau lebih ringan? Lite adalah aplikasi terpisah; bisa dipasang bersama edisi biasa.'
        : 'Lebih suka edisi biasa? Semua preset tersedia di sana; bisa dipasang bersama Lite.',
      loadingBtn: 'Memuat rilis…',
      releasesPage: 'Halaman rilis',
      openReleases: 'Buka halaman rilis',
      lookFor: (pattern) => `Cari file <code>${esc(pattern)}</code> di halaman rilis.`,
      copy: 'Salin', copied: 'Tersalin ✓', copyFail: 'Tahan untuk salin',
      shaFile: 'file .sha256',
      missingHere: 'Tidak ada di rilis ini.',
      missingLite80: 'Lite ARMv8.0 ada mulai versi 1.2.0.',
      useInstead: (what) => `Rilis ini belum punya APK itu. Gantinya: ${esc(what)}.`,
      no80: (tag) => `Rilis ${esc(tag)} belum punya APK ARMv8.0, dan APK biasa langsung tertutup di HP ini. Tunggu rilis berikutnya (APK ARMv8.0 ada mulai 1.2.0).`,
      cpu: {
        adreno610: 'Adreno 610 berarti Snapdragon 460/662/665/680/685: CPU ARMv8.0. APK biasa tidak jalan di sana, jadi pakai <b>APK ARMv8.0</b>.',
        'mali-a73': (gpu) => `${esc(gpu)} dipakai chip dengan CPU ARMv8.0 (Cortex-A73/A53 atau Exynos 9810, misalnya Exynos 9611, Helio P60, Kirin 710). Pakai <b>APK ARMv8.0</b>.`,
        exynos9820: 'Exynos 9820/9825 (Galaxy S10, Note10) tidak punya instruksi LRCPC yang dipakai APK biasa. Pakai <b>APK ARMv8.0</b>.',
        exynos990: 'Exynos 990 (Galaxy S20, Note20, S20 FE) tidak punya instruksi LRCPC yang dipakai APK biasa. Pakai <b>APK ARMv8.0</b>.',
        exynos9810: 'Exynos 9810 (Galaxy S9, Note9, Note10 Lite) adalah CPU ARMv8.0. Pakai <b>APK ARMv8.0</b>.',
        'exynos-a73': 'Exynos 9610/9611/7884/7904 (Cortex-A73/A53) adalah CPU ARMv8.0. Pakai <b>APK ARMv8.0</b>.',
        generic80: 'CPU HP ini butuh <b>APK ARMv8.0</b>.',
        sure: 'APK <b>arm64</b> biasa: versi tercepat.',
        unsure: 'APK <b>arm64</b> biasa. Jenis CPU HP ini tidak bisa dipastikan dari browser.',
      },
      cpuLabel: 'CPU:',
      editionLabel: 'Edisi:',
      ed: {
        potato: (gpu) => `<b>Lite</b>, karena untuk ${esc(gpu)} aplikasi menyarankan preset Kentang. Lite adalah aplikasi terpisah (folder <code>/sdcard/B4S-Lite</code>) dengan HUD minimal dan setelan bawaan lebih ringan; data game-nya sama.`,
        powervr: (gpu) => `<b>Lite</b>, karena game sangat berat di ${esc(gpu)}: Lite memakai setelan paling ringan dan HUD minimal. Lite adalah aplikasi terpisah (folder <code>/sdcard/B4S-Lite</code>); data game-nya sama.`,
        normal: (gpu, preset) => preset ? `<b>Biasa</b>: untuk ${esc(gpu)} aplikasi menyarankan preset ${esc(preset)}.` : '<b>Biasa</b>.',
      },
      hint80: (link) => `Kalau saat dibuka aplikasi bilang <b>“CPU HP ini butuh APK ARMv8.0”</b>, unduh yang ini: ${link}`,
      hint80NoFile: 'Kalau saat dibuka aplikasi bilang <b>“CPU HP ini butuh APK ARMv8.0”</b>, ambil APK yang namanya berakhiran <code>-android-armv8.0.apk</code> dari halaman rilis (ada mulai 1.2.0).',
      warn: {
        'bifrost-slow': 'GPU ini terlalu lemah untuk battle: 3-8 fps di HP tester, juga di preset paling ringan.',
        'powervr-slow': 'Game sangat berat di GPU ini: 8-22 fps di HP tester, GPU tersendat, bisa “tidak merespons”. Belum ada driver lain untuk PowerVR.',
        'hot-8gen1': 'Snapdragon 8 Gen 1 cepat panas dan turun ke sekitar 1 GHz: kalau fps turun, dinginkan HP sebentar.',
        'hot-642l': 'Adreno 642L (Snapdragon 778G): GPU berhenti hanya saat HP panas. Kalau HP mulai panas, istirahatkan sebentar atau pakai preset lebih ringan.',
        'xclipse-untested': 'Belum ada log Basara 4 Sumeragi dengan radv-xclipse di GPU ini: kirim log setelah main.',
        'gpu-untested': 'GPU ini belum diuji tester. Setelah main, kirim log supaya bisa direkomendasikan.',
        'gpu-unknown': 'Browser ini tidak menunjukkan nama GPU. Setelah dipasang, aplikasi memeriksa GPU-nya sendiri dan menyarankan driver serta setelan.',
        'android-unknown': 'Versi Android tidak terbaca. Aplikasi butuh Android 11 atau lebih baru.',
      },
      warnLead: 'Perhatian',
      problemLead: 'HP ini tidak bisa menjalankannya',
      problem: {
        'android-old': (v) => `HP ini Android ${esc(v)}. Aplikasi butuh Android 11 atau lebih baru.`,
        '32bit': 'Android di HP ini 32-bit. Aplikasi hanya untuk Android 64-bit (arm64).',
        'gpu-adreno-old': (gpu) => `${esc(gpu)} terlalu lama: game butuh Adreno 600 ke atas (Vulkan 1.3 lewat driver Turnip).`,
        'gpu-mali-old': (gpu) => `${esc(gpu)} (Mali generasi lama) tidak punya driver Vulkan 1.3 untuk game ini.`,
        'gpu-powervr-old': (gpu) => `${esc(gpu)} (PowerVR generasi lama) tidak punya driver Vulkan 1.3 untuk game ini.`,
      },
      tryAnyway: 'Tetap mau mencoba? Semua APK ada di <a href="#semua">daftar di bawah</a>.',
      next: (gpu) => `<b>Setelah dipasang:</b> di Beranda, ketuk <b>Terapkan</b> di kartu <b>Rekomendasi untuk ${esc(gpu)}</b>: driver dan setelan yang teruji untuk GPU ini langsung dipasang.`,
      nextNoGpu: '<b>Setelah dipasang:</b> di Beranda, ketuk <b>Terapkan</b> di kartu <b>Rekomendasi</b>: driver dan setelan yang teruji untuk GPU HP-mu langsung dipasang.',
      preview: (driver, status, preset) => `Pratinjau: driver <b>${esc(driver)}</b> (${esc(status)})${preset ? `; preset <b>${esc(preset)}</b>` : ''}.`,
      previewPreset: (preset) => `Pratinjau: preset <b>${esc(preset)}</b>.`,
      driverAuto: 'Turnip bawaan (Otomatis)',
      driverSystem: 'bawaan HP',
      importNote: 'file .zip yang diimpor sendiri',
      driverNote: {
        'malisx2-dimensity': 'Di HP Dimensity 8000/8100/9000, malisx2 gagal dijalankan (kernel Mali-nya terlalu lama): pakai PanVK faux123 v1.1.9. Aplikasi membaca SoC HP-nya sendiri dan menyarankan yang cocok.',
        'malisx2-old-kernel': 'HP ini memakai Dimensity 8000/8100/9000: malisx2 gagal dijalankan di sini (kernel Mali-nya terlalu lama), jadi aplikasi menyarankan PanVK faux123 v1.1.9.',
      },
      detected: 'Terdeteksi:',
      simulated: 'Simulasi dari parameter URL:',
      gpuUnknown: 'GPU tidak terbaca',
      android: (v) => `Android ${v}`,
      notThis: 'Bukan HP ini? <a href="#semua">Pilih manual</a>',
      releaseLoading: 'Memuat rilis terbaru dari GitHub…',
      releaseLine: (name, date) => `Rilis terbaru: ${name}${date ? ' · ' + esc(date) : ''}`,
      releaseErr: {
        limit: 'GitHub sedang membatasi permintaan dari jaringan ini, jadi daftar file tidak bisa dimuat. Unduh langsung dari halaman rilis; nama file-nya seperti di bawah.',
        fail: 'Daftar rilis tidak bisa dimuat dari GitHub (tidak ada koneksi atau GitHub bermasalah). Unduh langsung dari halaman rilis; nama file-nya seperti di bawah.',
      },
      allTitle: 'Semua APK',
      allIntro: 'Pilih sendiri kalau deteksi di atas salah atau kamu mengunduh di PC. Dua pertanyaan:',
      guideCpu: '<b>CPU:</b> APK <b>arm64</b> untuk hampir semua HP. APK <b>ARMv8.0</b> hanya untuk CPU lama tanpa instruksi baru: Snapdragon 460/662/665/680/685 (GPU Adreno 610) dan Samsung Exynos 9820/9825/990 (Galaxy S10, Note10, S20). Aplikasi memberi tahu kalau HP-mu butuh APK ARMv8.0.',
      guideEdition: '<b>Edisi:</b> <b>Biasa</b> untuk kebanyakan HP. <b>Lite</b> untuk GPU lemah (Mali-G52, Mali-G76, Mali-G57 MC2, Adreno 610-620, PowerVR): aplikasi terpisah dengan folder sendiri, HUD minimal dan setelan lebih ringan. Data game sama; keduanya bisa dipasang bersamaan.',
      whoNormal64: 'Untuk kebanyakan HP: Snapdragon, Dimensity, Helio, Exynos baru. Pilih ini kalau ragu.',
      whoLite64: 'Untuk GPU lemah: Mali-G52, Mali-G76, Mali-G57 MC2, Adreno 612-620, PowerVR BXM. Aplikasi terpisah (folder <code>/sdcard/B4S-Lite</code>), HUD minimal, setelan lebih ringan.',
      whoNormal80: 'Untuk CPU ARMv8.0: Snapdragon 460/662/665/680/685 (Adreno 610), Exynos 9820/9825/990 (Galaxy S10, Note10, S20), Exynos 9610/9611 (Galaxy A50, A51). Terpasang di atas edisi biasa; save dan setelan tetap.',
      whoLite80: 'Lite untuk CPU ARMv8.0, misalnya Snapdragon 680 (Adreno 610) atau Galaxy S10 (Mali-G76). Ada mulai versi 1.2.0.',
      recBadge: 'Disarankan untuk HP ini',
      requirements: '<b>Syarat:</b> Android 11 atau lebih baru, HP arm64 (64-bit), GPU dengan driver Vulkan 1.3 (untuk kebanyakan GPU aplikasi bisa mengunduhnya), dan game milikmu sendiri: Sengoku Basara 4 Sumeragi PS4 Jepang (CUSA01159) dengan update 01.02.',
      installTitle: 'Cara pasang',
      step1: 'Unduh APK-nya, buka file-nya dan pasang. Kalau diminta, izinkan pemasangan dari browser atau file manager.',
      step2: 'Buka aplikasinya dan ikuti panduan awal: izinkan <b>akses semua file</b>.',
      step3: 'Pilih file <code>.pkg</code> game dasar dan update 01.02 dari game milikmu sendiri, atau folder <code>CUSA01159</code> hasil ekstrak.',
      step4: 'Di <b>Beranda › Rekomendasi</b>, ketuk <b>Terapkan</b>: driver GPU dan setelan yang teruji untuk GPU-mu. Lalu <b>Main</b>.',
      updateNote: '<b>Update:</b> pasang APK baru di atas yang lama; save dan setelan tetap. Aplikasi juga mengecek sendiri (Tentang › Cek Update). APK ARMv8.0 dan APK biasa dari edisi yang sama saling menimpa; Lite adalah aplikasi terpisah.',
      readmeNote: 'Panduan lengkap, HP yang sudah dicoba tester dan FAQ: <a href="https://github.com/PotatoRecomp/B4S-Android/blob/static-recomp/README.id.md">README di GitHub</a>.',
      linkSource: 'Kode sumber (GPL-2.0-or-later)',
      linkReleases: 'Semua rilis',
      linkIssues: 'Lapor masalah',
      footNote: 'Font: Shippori Mincho B1 (<a href="fonts/OFL-ShipporiMinchoB1.txt">SIL OFL 1.1</a>) dan M PLUS 2 (<a href="fonts/OFL-MPLUS2.txt">SIL OFL 1.1</a>). Halaman ini tanpa pelacak; yang diambil dari luar hanya data rilis terbaru dari api.github.com.',
    },
    en: {
      docTitle: 'Basara 4 Sumeragi · Download the APK',
      tagline: 'An unofficial fan port of Sengoku Basara 4 Sumeragi (PS4) to arm64 Android phones. This page picks the APK that fits your phone.',
      recTitle: 'The APK for this phone',
      checking: 'Checking this phone…',
      sup: { ok: 'Supported', slow: 'Runs, but very slowly', untested: 'Not tested yet', unknown: 'GPU not detected', unsupported: 'Not supported' },
      notAndroidTitle: 'Open this page on your Android phone',
      notAndroidText: 'This page picks the APK by looking at the GPU and CPU of the phone that opens it. Open this address on the phone you will play on:',
      iosText: 'Basara 4 Sumeragi is for Android phones (arm64) only. There is no iPhone or iPad version.',
      manualLink: 'Or pick one yourself from <a href="#semua">the list of all APKs</a>.',
      edition: { normal: 'Basara 4 Sumeragi', lite: 'Basara 4 Sumeragi Lite' },
      tagNormal: 'Normal',
      download: 'Download the APK',
      downloadOther: (ed) => ed === 'lite' ? 'Download the Lite edition' : 'Download the normal edition',
      otherNote: (ed) => ed === 'lite'
        ? 'Want it lighter? Lite is a separate app; it installs next to the normal edition.'
        : 'Prefer the normal edition? It has every preset; it installs next to Lite.',
      loadingBtn: 'Loading the release…',
      releasesPage: 'Releases page',
      openReleases: 'Open the releases page',
      lookFor: (pattern) => `Look for <code>${esc(pattern)}</code> on the releases page.`,
      copy: 'Copy', copied: 'Copied ✓', copyFail: 'Long-press to copy',
      shaFile: '.sha256 file',
      missingHere: 'Not in this release.',
      missingLite80: 'Lite ARMv8.0 exists from version 1.2.0.',
      useInstead: (what) => `This release does not have that APK yet. Instead: ${esc(what)}.`,
      no80: (tag) => `Release ${esc(tag)} has no ARMv8.0 APK yet, and the normal APK closes at once on this phone. Wait for the next release (ARMv8.0 APKs exist from 1.2.0).`,
      cpu: {
        adreno610: 'An Adreno 610 means a Snapdragon 460/662/665/680/685: an ARMv8.0 CPU. The normal APK does not run there, so take the <b>ARMv8.0 APK</b>.',
        'mali-a73': (gpu) => `The ${esc(gpu)} comes with ARMv8.0 CPUs (Cortex-A73/A53 or Exynos 9810, e.g. Exynos 9611, Helio P60, Kirin 710). Take the <b>ARMv8.0 APK</b>.`,
        exynos9820: 'The Exynos 9820/9825 (Galaxy S10, Note10) lacks the LRCPC instructions the normal APK uses. Take the <b>ARMv8.0 APK</b>.',
        exynos990: 'The Exynos 990 (Galaxy S20, Note20, S20 FE) lacks the LRCPC instructions the normal APK uses. Take the <b>ARMv8.0 APK</b>.',
        exynos9810: 'The Exynos 9810 (Galaxy S9, Note9, Note10 Lite) is an ARMv8.0 CPU. Take the <b>ARMv8.0 APK</b>.',
        'exynos-a73': 'The Exynos 9610/9611/7884/7904 (Cortex-A73/A53) is an ARMv8.0 CPU. Take the <b>ARMv8.0 APK</b>.',
        generic80: 'this phone’s CPU needs the <b>ARMv8.0 APK</b>.',
        sure: 'the normal <b>arm64</b> APK: the fastest build.',
        unsure: 'the normal <b>arm64</b> APK. A browser cannot tell this phone’s CPU for sure.',
      },
      cpuLabel: 'CPU:',
      editionLabel: 'Edition:',
      ed: {
        potato: (gpu) => `<b>Lite</b>, since the app suggests the Potato preset for the ${esc(gpu)}. Lite is a separate app (folder <code>/sdcard/B4S-Lite</code>) with the minimal HUD and lighter default settings; the game data is the same.`,
        powervr: (gpu) => `<b>Lite</b>, since the game is very heavy on the ${esc(gpu)}: Lite uses the lightest settings and the minimal HUD. Lite is a separate app (folder <code>/sdcard/B4S-Lite</code>); the game data is the same.`,
        normal: (gpu, preset) => preset ? `<b>Normal</b>: the app suggests the ${esc(preset)} preset for the ${esc(gpu)}.` : '<b>Normal</b>.',
      },
      hint80: (link) => `If the app says <b>“This phone’s CPU needs the ARMv8.0 APK”</b> when you open it, download this one instead: ${link}`,
      hint80NoFile: 'If the app says <b>“This phone’s CPU needs the ARMv8.0 APK”</b> when you open it, take the APK whose name ends in <code>-android-armv8.0.apk</code> from the releases page (from 1.2.0).',
      warn: {
        'bifrost-slow': 'This GPU is too weak for battles: 3-8 fps on testers’ phones, even on the lightest preset.',
        'powervr-slow': 'The game is very heavy on this GPU: 8-22 fps on a tester’s phone, GPU stalls, possible “not responding”. There is no other driver for PowerVR yet.',
        'hot-8gen1': 'The Snapdragon 8 Gen 1 heats up fast and drops to about 1 GHz: when fps falls, let the phone cool down.',
        'hot-642l': 'Adreno 642L (Snapdragon 778G): the GPU stopped only when the phone was hot. When it heats up, let it cool for a while or use a lighter preset.',
        'xclipse-untested': 'No Basara 4 Sumeragi log with radv-xclipse on this GPU yet: send a log after playing.',
        'gpu-untested': 'No tester has run this GPU yet. After playing, send a log so it can be recommended.',
        'gpu-unknown': 'This browser does not show the GPU’s name. Once installed, the app checks the GPU itself and suggests a driver and settings.',
        'android-unknown': 'The Android version could not be read. The app needs Android 11 or newer.',
      },
      warnLead: 'Note',
      problemLead: 'This phone cannot run it',
      problem: {
        'android-old': (v) => `This phone runs Android ${esc(v)}. The app needs Android 11 or newer.`,
        '32bit': 'This phone’s Android is 32-bit. The app is for 64-bit Android (arm64) only.',
        'gpu-adreno-old': (gpu) => `The ${esc(gpu)} is too old: the game needs an Adreno 600 or newer (Vulkan 1.3 through the Turnip driver).`,
        'gpu-mali-old': (gpu) => `The ${esc(gpu)} (an older Mali generation) has no Vulkan 1.3 driver for this game.`,
        'gpu-powervr-old': (gpu) => `The ${esc(gpu)} (an older PowerVR generation) has no Vulkan 1.3 driver for this game.`,
      },
      tryAnyway: 'Want to try anyway? Every APK is in <a href="#semua">the list below</a>.',
      next: (gpu) => `<b>After installing:</b> on Home, tap <b>Apply</b> on the <b>Recommended for ${esc(gpu)}</b> card: it sets up the driver and settings tested for this GPU.`,
      nextNoGpu: '<b>After installing:</b> on Home, tap <b>Apply</b> on the <b>Recommended</b> card: it sets up the driver and settings tested for your phone’s GPU.',
      preview: (driver, status, preset) => `Preview: driver <b>${esc(driver)}</b> (${esc(status)})${preset ? `; preset <b>${esc(preset)}</b>` : ''}.`,
      previewPreset: (preset) => `Preview: preset <b>${esc(preset)}</b>.`,
      driverAuto: 'Bundled Turnip (Automatic)',
      driverSystem: 'the phone’s own',
      importNote: 'a .zip you import yourself',
      driverNote: {
        'malisx2-dimensity': 'On Dimensity 8000/8100/9000 phones malisx2 fails to start (their Mali kernel driver is too old): use PanVK faux123 v1.1.9. The app reads the phone’s SoC itself and suggests the right one.',
        'malisx2-old-kernel': 'This phone has a Dimensity 8000/8100/9000: malisx2 fails to start there (its Mali kernel driver is too old), so the app suggests PanVK faux123 v1.1.9.',
      },
      detected: 'Detected:',
      simulated: 'Simulated from URL parameters:',
      gpuUnknown: 'GPU not detected',
      android: (v) => `Android ${v}`,
      notThis: 'Not this phone? <a href="#semua">Choose manually</a>',
      releaseLoading: 'Loading the latest release from GitHub…',
      releaseLine: (name, date) => `Latest release: ${name}${date ? ' · ' + esc(date) : ''}`,
      releaseErr: {
        limit: 'GitHub is limiting requests from this network, so the file list could not be loaded. Download straight from the releases page; the file names are as below.',
        fail: 'The release list could not be loaded from GitHub (no connection, or GitHub has a problem). Download straight from the releases page; the file names are as below.',
      },
      allTitle: 'All APKs',
      allIntro: 'Pick one yourself if the detection above is wrong or you are downloading on a PC. Two questions:',
      guideCpu: '<b>CPU:</b> the <b>arm64</b> APK for almost every phone. The <b>ARMv8.0</b> APK only for older CPUs without the newer instructions: Snapdragon 460/662/665/680/685 (Adreno 610 GPU) and Samsung’s Exynos 9820/9825/990 (Galaxy S10, Note10, S20). The app tells you when your phone needs the ARMv8.0 APK.',
      guideEdition: '<b>Edition:</b> <b>Normal</b> for most phones. <b>Lite</b> for weak GPUs (Mali-G52, Mali-G76, Mali-G57 MC2, Adreno 610-620, PowerVR): a separate app with its own folder, the minimal HUD and lighter settings. Same game data; both can be installed side by side.',
      whoNormal64: 'For most phones: Snapdragon, Dimensity, Helio, newer Exynos. Pick this one if unsure.',
      whoLite64: 'For weak GPUs: Mali-G52, Mali-G76, Mali-G57 MC2, Adreno 612-620, PowerVR BXM. A separate app (folder <code>/sdcard/B4S-Lite</code>), minimal HUD, lighter settings.',
      whoNormal80: 'For ARMv8.0 CPUs: Snapdragon 460/662/665/680/685 (Adreno 610), Exynos 9820/9825/990 (Galaxy S10, Note10, S20), Exynos 9610/9611 (Galaxy A50, A51). Installs over the normal edition; saves and settings stay.',
      whoLite80: 'Lite for ARMv8.0 CPUs, e.g. a Snapdragon 680 (Adreno 610) or a Galaxy S10 (Mali-G76). From version 1.2.0.',
      recBadge: 'Recommended for this phone',
      requirements: '<b>Requirements:</b> Android 11 or newer, an arm64 (64-bit) phone, a GPU with a Vulkan 1.3 driver (the app can download one for most GPUs), and your own copy of the game: Sengoku Basara 4 Sumeragi, PS4, Japan (CUSA01159) with update 01.02.',
      installTitle: 'How to install',
      step1: 'Download the APK, open the file and install it. If asked, allow installing from your browser or file manager.',
      step2: 'Open the app and follow the first-run guide: allow <b>access to all files</b>.',
      step3: 'Pick the base game and update 01.02 <code>.pkg</code> files from your own copy, or an extracted <code>CUSA01159</code> folder.',
      step4: 'On <b>Home › Recommended</b>, tap <b>Apply</b>: the GPU driver and settings tested for your GPU. Then <b>Play</b>.',
      updateNote: '<b>Updates:</b> install the new APK over the old one; saves and settings stay. The app also checks by itself (About › Check for Updates). The ARMv8.0 and normal APKs of the same edition install over each other; Lite is a separate app.',
      readmeNote: 'Full guide, phones testers have tried and the FAQ: <a href="https://github.com/PotatoRecomp/B4S-Android/blob/static-recomp/README.md">README on GitHub</a>.',
      linkSource: 'Source code (GPL-2.0-or-later)',
      linkReleases: 'All releases',
      linkIssues: 'Report a problem',
      footNote: 'Fonts: Shippori Mincho B1 (<a href="fonts/OFL-ShipporiMinchoB1.txt">SIL OFL 1.1</a>) and M PLUS 2 (<a href="fonts/OFL-MPLUS2.txt">SIL OFL 1.1</a>). No trackers; the only outside request is the latest release’s data from api.github.com.',
    },
  };
  const t = (key) => T[state.lang][key];

  // --- small helpers ------------------------------------------------------------------------------------------------
  const $ = (sel) => document.querySelector(sel);
  function el(tag, props, ...kids) {
    const e = document.createElement(tag);
    if (props) {
      for (const k of Object.keys(props)) {
        const v = props[k];
        if (v == null || v === false) continue;
        if (k === 'class') e.className = v;
        else if (k === 'html') e.innerHTML = v; // markup built in this file only (see esc)
        else if (k === 'onclick') e.addEventListener('click', v);
        else e.setAttribute(k, v === true ? '' : String(v));
      }
    }
    for (const c of kids.flat(Infinity)) {
      if (c == null || c === false) continue;
      e.append(c.nodeType ? c : document.createTextNode(String(c)));
    }
    return e;
  }
  function storage(kind) {
    try { return window[kind]; } catch (e) { return null; }
  }
  function storeGet(kind, key) {
    try { const s = storage(kind); return s ? s.getItem(key) : null; } catch (e) { return null; }
  }
  function storeSet(kind, key, value) {
    try { const s = storage(kind); if (s) s.setItem(key, value); } catch (e) { /* private mode, quota: ignore */ }
  }
  function withTimeout(promise, ms) {
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => reject(new Error('timeout')), ms);
      Promise.resolve(promise).then((v) => { clearTimeout(timer); resolve(v); }, (e) => { clearTimeout(timer); reject(e); });
    });
  }
  const githubUrl = (u) => (typeof u === 'string' && /^https:\/\/github\.com\//.test(u) ? u : '');
  const owner = () => (state.release && state.release.owner) || CONFIG.OWNERS[0];
  const releasesUrl = () => (state.release && state.release.url) || `https://github.com/${owner()}/${CONFIG.REPO}/releases/latest`;
  const locale = () => (state.lang === 'id' ? 'id-ID' : 'en-GB');
  function fmtSize(bytes) {
    if (!bytes) return '';
    return (bytes / 1e6).toLocaleString(locale(), { maximumFractionDigits: 1, minimumFractionDigits: 1 }) + ' MB';
  }
  function fmtDate(iso) {
    const d = iso ? new Date(iso) : null;
    if (!d || isNaN(d.getTime())) return '';
    return d.toLocaleDateString(locale(), { day: 'numeric', month: 'long', year: 'numeric' });
  }
  const cpuLabel = (cpu) => (cpu === 'armv80' ? 'ARMv8.0' : 'arm64');
  const filePattern = (ed, cpu) => (ed === 'lite' ? 'b4slite-' : 'b4s-') + (state.lang === 'id' ? '<versi>' : '<version>')
    + '-android-' + (cpu === 'armv80' ? 'armv8.0' : 'arm64') + '.apk';

  // --- reading the browser ----------------------------------------------------------------------------------------
  function initialLang() {
    const q = new URLSearchParams(location.search).get('lang');
    if (q === 'id' || q === 'en') return q;
    const saved = storeGet('localStorage', CONFIG.LANG_KEY);
    if (saved === 'id' || saved === 'en') return saved;
    return /^(id|in)\b/i.test(navigator.language || '') ? 'id' : 'en';
  }

  function simParams() {
    const q = new URLSearchParams(location.search);
    const s = { gpu: q.get('gpu'), model: q.get('model'), android: q.get('android') };
    s.any = s.gpu != null || s.model != null || s.android != null;
    return s;
  }

  /** The GPU's name from WebGL: RENDERER when the browser gives the real one (Firefox), else the debug extension (Chrome). */
  function webglRenderer() {
    try {
      const canvas = document.createElement('canvas');
      const gl = canvas.getContext('webgl') || canvas.getContext('experimental-webgl');
      if (!gl) return '';
      let name = String(gl.getParameter(gl.RENDERER) || '').trim();
      if (!name || /^(webkit webgl|mozilla|generic renderer)$/i.test(name)) {
        const ext = gl.getExtension('WEBGL_debug_renderer_info');
        name = ext ? String(gl.getParameter(ext.UNMASKED_RENDERER_WEBGL) || '').trim() : '';
      }
      const lose = gl.getExtension('WEBGL_lose_context');
      if (lose) lose.loseContext();
      return name;
    } catch (e) {
      return '';
    }
  }

  /** WebGPU's adapter info, when WebGL gave nothing: the description, else a family name from vendor + architecture. */
  async function webgpuName() {
    try {
      if (!navigator.gpu || typeof navigator.gpu.requestAdapter !== 'function') return '';
      const adapter = await withTimeout(navigator.gpu.requestAdapter(), 1500);
      if (!adapter) return '';
      let info = adapter.info;
      if (!info && typeof adapter.requestAdapterInfo === 'function') info = await withTimeout(adapter.requestAdapterInfo(), 1000);
      if (!info) return '';
      const description = String(info.description || '').trim();
      if (description) return description;
      const vendor = String(info.vendor || '').toLowerCase();
      const arch = String(info.architecture || '').toLowerCase();
      if (vendor === 'qualcomm') return 'Adreno' + (arch ? ' (' + arch + ')' : '');
      if (vendor === 'arm') return 'Mali' + (arch ? ' (' + arch + ')' : '');
      if (vendor === 'img-tec' || vendor === 'imagination') return 'PowerVR' + (arch ? ' ' + arch : '');
      if (vendor === 'samsung') return 'Xclipse';
      return '';
    } catch (e) {
      return '';
    }
  }

  async function clientHints() {
    const d = navigator.userAgentData;
    if (!d) return null;
    const base = { platform: d.platform || '', mobile: !!d.mobile };
    if (typeof d.getHighEntropyValues !== 'function') return base;
    try {
      const v = await withTimeout(d.getHighEntropyValues(['model', 'platformVersion', 'architecture', 'bitness']), 1500);
      return Object.assign(base, v || {});
    } catch (e) {
      return base;
    }
  }

  async function detect() {
    const sim = simParams();
    const hints = await clientHints();
    const base = { ua: navigator.userAgent || '', platform: navigator.platform || '', maxTouchPoints: navigator.maxTouchPoints || 0 };
    const uaData = Object.assign({}, hints || {});
    if (sim.any) uaData.platform = 'Android';
    if (sim.model != null) uaData.model = sim.model;
    if (sim.android != null) uaData.platformVersion = sim.android;
    const pre = D.parseClient(Object.assign({}, base, { uaData }));
    let gpu = '';
    if (sim.gpu != null) gpu = sim.gpu;
    else if (pre.os === 'android') gpu = webglRenderer() || (await webgpuName());
    state.sim = sim.any;
    state.decision = D.decide(Object.assign({}, base, { uaData, gpu }));
  }

  // --- the release ------------------------------------------------------------------------------------------------
  function readCache() {
    const raw = storeGet('sessionStorage', CONFIG.CACHE_KEY);
    if (!raw) return null;
    try {
      const c = JSON.parse(raw);
      if (c && c.at && Date.now() - c.at < CONFIG.CACHE_MS && c.release && Array.isArray(c.release.assets)) return c.release;
    } catch (e) { /* a broken entry: fetch again */ }
    return null;
  }

  async function fetchJson(url) {
    const ctl = typeof AbortController === 'function' ? new AbortController() : null;
    const timer = ctl ? setTimeout(() => ctl.abort(), CONFIG.FETCH_MS) : 0;
    try {
      const res = await fetch(url, { headers: { Accept: 'application/vnd.github+json' }, signal: ctl ? ctl.signal : undefined });
      const body = res.ok ? await res.json() : null;
      return { status: res.status, body, limited: res.status === 429 || (res.status === 403 && res.headers.get('x-ratelimit-remaining') === '0') };
    } finally {
      if (timer) clearTimeout(timer);
    }
  }

  async function loadRelease() {
    const cached = readCache();
    if (cached) { state.release = cached; return; }
    let limited = false;
    for (const who of CONFIG.OWNERS) {
      try {
        const r = await fetchJson(`https://api.github.com/repos/${who}/${CONFIG.REPO}/releases/latest`);
        if (r.limited) { limited = true; break; } // the limit is per network: the next owner would fail the same way
        const j = r.body;
        if (!j || !Array.isArray(j.assets)) continue;
        const release = {
          owner: who, tag: String(j.tag_name || ''), name: String(j.name || j.tag_name || ''), date: String(j.published_at || ''),
          url: githubUrl(j.html_url),
          assets: j.assets.map((a) => ({ name: String(a.name || ''), size: +a.size || 0, browser_download_url: githubUrl(a.browser_download_url), digest: String(a.digest || '') })),
        };
        const p = D.pickAssets(release.assets);
        if (!(p.normal.arm64 || p.lite.arm64 || p.normal.armv80 || p.lite.armv80)) continue;
        state.release = release;
        storeSet('sessionStorage', CONFIG.CACHE_KEY, JSON.stringify({ at: Date.now(), release }));
        return;
      } catch (e) { /* offline, timeout, CORS: try the next owner */ }
    }
    state.releaseError = limited ? 'limit' : 'fail';
  }

  const assets = () => (state.release ? D.pickAssets(state.release.assets) : null);

  /**
   * What to offer for the decision: {ed, cpu, asset, note}. The CPU is a must (the normal APK closes at once on an
   * ARMv8.0 CPU), the edition a suggestion: when this release lacks the asked APK, the other edition with the same CPU,
   * else nothing (note says why). asset is null while the release loads or when it could not be loaded.
   */
  function choosePick(d, A) {
    const want = { ed: d.edition, cpu: d.cpu === 'armv8.0' ? 'armv80' : 'arm64', asset: null, note: '' };
    if (!A) return want;
    want.asset = A[want.ed][want.cpu];
    if (want.asset) return want;
    const other = want.ed === 'lite' ? 'normal' : 'lite';
    if (A[other][want.cpu]) {
      want.note = t('useInstead')(T[state.lang].edition[other] + ' (' + cpuLabel(want.cpu) + ')');
      want.ed = other;
      want.asset = A[other][want.cpu];
    } else if (want.cpu === 'armv80') {
      want.note = t('no80')(state.release.tag || state.release.name);
    }
    return want;
  }

  // --- drawing ------------------------------------------------------------------------------------------------------
  function copyButton(text) {
    const b = el('button', { type: 'button', class: 'copy' }, t('copy'));
    b.addEventListener('click', async () => {
      let ok = false;
      try {
        if (navigator.clipboard && window.isSecureContext) { await navigator.clipboard.writeText(text); ok = true; }
      } catch (e) { ok = false; }
      if (!ok) {
        try {
          const ta = el('textarea', { readonly: true, style: 'position:fixed;top:0;left:0;opacity:0' });
          ta.value = text;
          document.body.append(ta);
          ta.select();
          ok = document.execCommand('copy');
          ta.remove();
        } catch (e) { ok = false; }
      }
      b.textContent = ok ? t('copied') : t('copyFail');
      setTimeout(() => { b.textContent = t('copy'); }, 1800);
    });
    return b;
  }

  /** The file name, size and SHA-256 of an asset under its button. */
  function fileInfo(a) {
    const out = [el('div', { class: 'file' }, a.name)];
    if (a.sha256) {
      const short = a.sha256.slice(0, 8) + '…' + a.sha256.slice(-8);
      out.push(el('div', { class: 'sha' }, el('span', null, 'SHA-256'), el('code', { title: a.sha256 }, short), copyButton(a.sha256)));
    } else if (a.sha256Url) {
      out.push(el('div', { class: 'sha' }, el('span', null, 'SHA-256:'), el('a', { href: a.sha256Url }, t('shaFile'))));
    }
    return out;
  }

  /** A download plate for an asset; primary = the big red (Lite: gold) Main plate. */
  function downloadPlate(a, ed, cpu, primary, label) {
    const cls = 'plate' + (primary ? ' primary' + (ed === 'lite' ? ' lite' : '') : ' small');
    return el('a', { class: cls, href: a.url },
      el('span', { class: 'pl-main' }, label || t('download')),
      el('span', { class: 'pl-sub' }, [cpuLabel(cpu), fmtSize(a.size)].filter(Boolean).join(' · ')));
  }

  /** A plate to the releases page while the release loads or when it could not be loaded. */
  function releasesPlate(primary, waiting) {
    return el('a', { class: 'plate ' + (primary ? 'primary' : 'small') + (waiting ? ' wait' : ''), href: releasesUrl() },
      el('span', { class: 'pl-main' }, waiting ? t('loadingBtn') : primary ? t('openReleases') : t('releasesPage')));
  }

  function noteBox(kind, lead, lines) {
    return el('div', { class: 'note ' + kind }, lead ? el('p', { class: 'lead' }, lead) : null, lines.map((h) => el('p', { html: h })));
  }

  function gpuShown(d) {
    return d.gpu.name || d.gpu.raw;
  }

  function renderRec() {
    const box = $('#rec');
    box.textContent = '';
    const d = state.decision;
    if (!d) { box.append(el('p', { class: 'muted' }, t('checking'))); return; }

    if (d.support === 'not-android') {
      $('#rec-title').textContent = t('notAndroidTitle');
      if (d.os === 'ios') box.append(el('p', null, t('iosText')));
      else {
        box.append(el('p', null, t('notAndroidText')));
        const shown = CONFIG.PAGE_URL.replace(/^https:\/\//, '').replace(/\/$/, '').split('/');
        box.append(el('a', { class: 'bigurl', href: CONFIG.PAGE_URL }, shown.map((part, i) => (i ? [el('wbr'), '/' + part] : part))));
      }
      box.append(el('p', { class: 'secondary', html: t('manualLink') }));
      return;
    }
    $('#rec-title').textContent = t('recTitle');

    const head = el('div', { class: 'rec-head' }, el('span', { class: 'chip ' + d.support }, t('sup')[d.support] || d.support));
    box.append(head);
    const gpu = gpuShown(d);

    if (d.support === 'unsupported') {
      const lines = d.problems.map((p) => {
        const f = t('problem')[p];
        return typeof f === 'function' ? f(p === 'android-old' ? d.client.android : gpu) : f;
      });
      box.append(noteBox('bad', t('problemLead'), lines));
      box.append(el('p', { class: 'secondary', html: t('tryAnyway') }));
      box.append(detectedLine(d));
      return;
    }

    // The pick, with the fallbacks when this release lacks the asset (choosePick).
    const A = assets();
    const p = choosePick(d, A);
    const shownEd = p.ed;
    const pick = el('div', { class: 'pick' });
    pick.append(el('div', { class: 'pick-title' }, el('h3', null, T[state.lang].edition[p.ed]),
      el('div', { class: 'tags' }, el('span', { class: 'tag' + (p.ed === 'lite' ? ' lite' : '') }, p.ed === 'lite' ? 'Lite' : t('tagNormal')),
        el('span', { class: 'tag' + (p.cpu === 'armv80' ? ' v80' : '') }, cpuLabel(p.cpu)))));
    if (!A) {
      pick.append(releasesPlate(true, !state.releaseError));
      if (state.releaseError) pick.append(el('p', { class: 'small secondary', html: t('lookFor')(filePattern(p.ed, p.cpu)) }));
    } else {
      if (p.note) pick.append(noteBox('info', null, [p.note]));
      if (p.asset) {
        pick.append(downloadPlate(p.asset, p.ed, p.cpu, true));
        pick.append(...fileInfo(p.asset));
      } else if (p.cpu !== 'armv80') {
        pick.append(releasesPlate(true, false));
      }
    }
    box.append(pick);

    // Why: the CPU and the edition.
    const why = el('ul', { class: 'why' });
    const why80 = t('cpu')[d.cpuWhy];
    const cpuText = d.cpu === 'armv8.0' ? (typeof why80 === 'function' ? why80(gpu) : why80 || t('cpu').generic80)
      : d.cpuSure ? t('cpu').sure : t('cpu').unsure;
    why.append(el('li', { html: `<b>${t('cpuLabel')}</b> ${cpuText}` }));
    const presetIdx = shownEd === 'lite' ? d.preset.lite : d.preset.normal;
    const presetName = presetIdx >= 0 ? PRESETS[state.lang][presetIdx] : '';
    const edText = d.editionWhy === 'potato' ? t('ed').potato(gpu) : d.editionWhy === 'powervr' ? t('ed').powervr(gpu)
      : t('ed').normal(gpu, d.gpu.raw ? presetName : '');
    why.append(el('li', { html: `<b>${t('editionLabel')}</b> ${edText}` }));
    box.append(why);

    // The ARMv8.0 hint when the CPU is a guess.
    if (d.cpu === 'arm64' && !d.cpuSure) {
      const a80 = A && (A[shownEd].armv80 || A.normal.armv80);
      if (a80) {
        const link = `<a href="${esc(a80.url)}"><code>${esc(a80.name)}</code></a>`;
        box.append(noteBox('info', null, [t('hint80')(link)]));
      } else {
        box.append(noteBox('info', null, [t('hint80NoFile')]));
      }
    }

    // Warnings.
    const warns = d.warnings.map((w) => t('warn')[w]).filter(Boolean);
    if (warns.length) box.append(noteBox('warn', t('warnLead'), warns));

    // The other edition, same CPU.
    if (A) {
      const otherEd = shownEd === 'lite' ? 'normal' : 'lite';
      const o = A[otherEd][p.cpu];
      if (o) {
        box.append(el('div', { class: 'alt' }, el('p', null, t('otherNote')(otherEd)), downloadPlate(o, otherEd, p.cpu, false, t('downloadOther')(otherEd))));
      }
    }

    // After installing: the app's Rekomendasi card, with table 4's first driver as a preview.
    const next = el('div', { class: 'next' });
    // A GPU outside the table (forGpu's "other" / "unknown-name": the app's Otomatis) gets no name and no preview.
    const known = d.gpu.raw && d.family !== 'other' && d.family !== 'unknown-name';
    next.append(el('p', { class: 'secondary small', html: known ? t('next')(gpu) : t('nextNoGpu') }));
    if (known && d.driver && d.driver.status !== 'cannot') {
      const name = d.driver.kind === 'auto' ? t('driverAuto') : d.driver.kind === 'system' ? t('driverSystem') : d.driver.name;
      const status = (d.driver.kind === 'import' ? t('importNote') + '; ' : '') + (STATUS[state.lang][d.driver.status] || '');
      next.append(el('p', { class: 'secondary small', html: t('preview')(name, status, d.gpu.raw ? presetName : '') }));
    }
    // Table 4: malisx2 and the Dimensity 8000/8100/9000 (the page cannot read the SoC; detect.js oldKernelPhone).
    if (known && d.driverNote && t('driverNote')[d.driverNote]) {
      next.append(el('p', { class: 'secondary small', html: esc(t('driverNote')[d.driverNote]) }));
    }
    box.append(next);
    box.append(detectedLine(d));
  }

  function detectedLine(d) {
    const parts = [d.gpu.raw ? gpuShown(d) : t('gpuUnknown')];
    if (d.client.model) parts.push(d.client.model);
    if (d.client.android != null) parts.push(t('android')(d.client.android));
    return el('p', { class: 'detected' },
      el('span', null, (state.sim ? t('simulated') : t('detected')) + ' '),
      el('code', null, parts.join(' · ')), ' · ',
      el('span', { html: t('notThis') }));
  }

  function renderAll() {
    const A = assets();
    const rel = $('#release');
    rel.textContent = '';
    if (state.release) {
      const r = state.release;
      const link = r.url ? `<a href="${esc(r.url)}">${esc(r.name || r.tag)}</a>` : esc(r.name || r.tag);
      rel.innerHTML = t('releaseLine')(link, fmtDate(r.date));
    } else if (state.releaseError) {
      rel.append(el('span', null, t('releaseErr')[state.releaseError] + ' '), el('a', { href: releasesUrl() }, t('openReleases')));
    } else {
      rel.textContent = t('releaseLoading');
    }
    const d = state.decision;
    const rec = d && d.os === 'android' && d.support !== 'unsupported' ? choosePick(d, A) : null;
    for (const card of document.querySelectorAll('.apk')) {
      const ed = card.getAttribute('data-ed'), cpu = card.getAttribute('data-cpu');
      const isRec = !!rec && rec.ed === ed && rec.cpu === cpu && (!A || !!rec.asset);
      card.classList.toggle('is-rec', isRec);
      const old = card.querySelector('.rec-badge');
      if (old) old.remove();
      if (isRec) card.querySelector('.tags').append(el('span', { class: 'rec-badge' }, t('recBadge')));
      const slot = card.querySelector('.slot');
      slot.textContent = '';
      if (!A) {
        slot.append(releasesPlate(false, !state.releaseError));
        slot.append(el('div', { class: 'file' }, filePattern(ed, cpu)));
        continue;
      }
      const a = A[ed][cpu];
      if (a) {
        slot.append(downloadPlate(a, ed, cpu, false));
        slot.append(...fileInfo(a));
      } else {
        slot.append(el('p', { class: 'missing' }, t('missingHere') + (ed === 'lite' && cpu === 'armv80' ? ' ' + t('missingLite80') : '')));
      }
    }
  }

  function renderStatic() {
    document.documentElement.lang = state.lang;
    document.title = t('docTitle');
    for (const e of document.querySelectorAll('[data-t]')) {
      const v = t(e.getAttribute('data-t'));
      if (typeof v === 'string') e.textContent = v;
    }
    for (const e of document.querySelectorAll('[data-th]')) {
      const v = t(e.getAttribute('data-th'));
      if (typeof v === 'string') e.innerHTML = v;
    }
    for (const b of document.querySelectorAll('.lang button')) {
      b.setAttribute('aria-pressed', String(b.getAttribute('data-lang') === state.lang));
    }
    // The footer's two disclaimers: the page's language first.
    const foot = document.querySelector('footer');
    const first = foot.querySelector('.disc[lang="' + state.lang + '"]');
    if (first && foot.firstElementChild !== first) foot.insertBefore(first, foot.firstElementChild);
  }

  function render() {
    renderStatic();
    renderRec();
    renderAll();
  }

  // --- start ------------------------------------------------------------------------------------------------------
  state.lang = initialLang();
  for (const b of document.querySelectorAll('.lang button')) {
    b.addEventListener('click', () => {
      state.lang = b.getAttribute('data-lang') === 'en' ? 'en' : 'id';
      storeSet('localStorage', CONFIG.LANG_KEY, state.lang);
      render();
    });
  }
  render();
  detect().catch(() => {
    state.decision = D.decide({ ua: navigator.userAgent || '', platform: navigator.platform || '' });
  }).then(render);
  loadRelease().catch(() => { state.releaseError = 'fail'; }).then(render);
})();
