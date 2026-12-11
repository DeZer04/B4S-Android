// Tests for site/detect.js (the download page's APK choice). Run: node site/detect.test.mjs
// No dependencies; exits 1 when a test fails.
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';

const require = createRequire(import.meta.url);
const D = require('./detect.js');

// Browser inputs as site/app.js passes them. CHROME_REDUCED is Chrome's reduced User-Agent (the same on every phone);
// the client hints carry the real model and Android version.
const CHROME_REDUCED = 'Mozilla/5.0 (Linux; Android 10; K) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Mobile Safari/537.36';
const phone = (gpu, model = '', android = '14', extra = {}) => ({
  gpu, ua: CHROME_REDUCED, platform: 'Linux armv81', maxTouchPoints: 5,
  uaData: { platform: 'Android', platformVersion: android === null ? '' : android + '.0.0', model, mobile: true, architecture: '', bitness: '' },
  ...extra,
});

let passed = 0, failed = 0;
function test(name, fn) {
  try {
    fn();
    passed++;
    console.log('ok   ' + name);
  } catch (e) {
    failed++;
    console.log('FAIL ' + name + '\n     ' + String(e && e.message || e).split('\n').join('\n     '));
  }
}
const pick = (r) => ({ support: r.support, cpu: r.cpu, cpuSure: r.cpuSure, edition: r.edition });

// --- the cases the page was built for --------------------------------------------------------------------------------

test('Adreno 610 + Android 14 -> ARMv8.0, Lite, supported, TurnipZ', () => {
  const r = D.decide(phone('Adreno (TM) 610', 'CPH2631', '14'));
  assert.deepEqual(pick(r), { support: 'ok', cpu: 'armv8.0', cpuSure: true, edition: 'lite' });
  assert.equal(r.cpuWhy, 'adreno610');
  assert.equal(r.driver.name, 'TurnipZ v0.5.0');
  assert.equal(r.driver.status, 'tested');
  assert.equal(r.preset.normal, D.PRESET.KENTANG);
  assert.equal(r.preset.lite, D.PRESET.KENTANG);
});

test('Adreno 710 -> arm64, normal, bundled Turnip tested, Ringan', () => {
  const r = D.decide(phone('Adreno (TM) 710', '23122PCD1G'));
  assert.deepEqual(pick(r), { support: 'ok', cpu: 'arm64', cpuSure: true, edition: 'normal' });
  assert.deepEqual(r.driver, { name: 'auto', kind: 'auto', status: 'tested' });
  assert.equal(r.preset.normal, D.PRESET.RINGAN);
  assert.equal(r.preset.lite, D.PRESET.SUPER_RINGAN);
});

test('Adreno 830 -> arm64, normal, Turnip Gen8 V37, Kualitas', () => {
  const r = D.decide(phone('Adreno (TM) 830', '24129PN74G'));
  assert.deepEqual(pick(r), { support: 'ok', cpu: 'arm64', cpuSure: true, edition: 'normal' });
  assert.equal(r.driver.name, 'Turnip Gen8 V37');
  assert.equal(r.preset.normal, D.PRESET.KUALITAS);
});

test('Mali-G57 MC2 -> arm64, Lite suggested, malisx2 tested', () => {
  const r = D.decide(phone('Mali-G57 MC2', 'Infinix X6853'));
  assert.deepEqual(pick(r), { support: 'ok', cpu: 'arm64', cpuSure: true, edition: 'lite' });
  assert.equal(r.editionWhy, 'potato');
  assert.equal(r.driver.name, 'malisx2 0.7.0');
  assert.equal(r.driver.status, 'tested');
});

test('Mali-G76 MP12 + SM-G975F -> ARMv8.0, Lite, slow, faux123', () => {
  const r = D.decide(phone('Mali-G76 MP12', 'SM-G975F'));
  assert.deepEqual(pick(r), { support: 'slow', cpu: 'armv8.0', cpuSure: true, edition: 'lite' });
  assert.ok(r.warnings.includes('bifrost-slow'));
  assert.equal(r.driver.name, 'PanVK faux123 v1.1.9');
  assert.equal(r.driver.kind, 'download'); // table 4: faux123's own release
});

test('Mali-G76 (Samsung name, no core count) + SM-G975F -> ARMv8.0 (Exynos 9820)', () => {
  const r = D.decide(phone('Mali-G76', 'SM-G975F'));
  assert.deepEqual(pick(r), { support: 'slow', cpu: 'armv8.0', cpuSure: true, edition: 'lite' });
  assert.equal(r.cpuWhy, 'exynos9820');
});

test('Mali-G76 without core count or model -> arm64 with the ARMv8.0 hint', () => {
  const r = D.decide(phone('Mali-G76', ''));
  assert.equal(r.cpu, 'arm64');
  assert.equal(r.cpuSure, false);
});

test('Mali-G76 (no core count) + SM-A516B (Exynos 980) -> arm64', () => {
  const r = D.decide(phone('Mali-G76', 'SM-A516B'));
  assert.equal(r.cpu, 'arm64');
  assert.equal(r.cpuSure, true);
});

test('Mali-G76 MC4 (Helio G90T) -> arm64, Lite, slow', () => {
  const r = D.decide(phone('Mali-G76 MC4', 'RMX2001'));
  assert.deepEqual(pick(r), { support: 'slow', cpu: 'arm64', cpuSure: true, edition: 'lite' });
});

test('Mali-G77 MP11 -> ARMv8.0 (Exynos 990)', () => {
  const r = D.decide(phone('Mali-G77 MP11', 'SM-G980F'));
  assert.equal(r.cpu, 'armv8.0');
  assert.equal(r.cpuSure, true);
  assert.equal(r.edition, 'normal');
  assert.equal(r.driver.name, 'malisx2 0.7.0');
  assert.equal(r.driver.status, 'try');
});

test('Mali-G77 MC9 (Dimensity 1200) -> arm64', () => {
  const r = D.decide(phone('Mali-G77 MC9', 'Infinix X6739'));
  assert.equal(r.cpu, 'arm64');
  assert.equal(r.cpuSure, true);
});

test('Mali-G720 MC7 -> arm64, normal, Seimbang', () => {
  const r = D.decide(phone('Mali-G720 MC7', '2412DPC0AG'));
  assert.deepEqual(pick(r), { support: 'ok', cpu: 'arm64', cpuSure: true, edition: 'normal' });
  assert.equal(r.driver.name, 'malisx2 0.7.0');
  assert.equal(r.preset.normal, D.PRESET.SEIMBANG);
});

test('Mali-G925 -> arm64, normal, PanVK G925', () => {
  const r = D.decide(phone('Mali-G925-Immortalis MC11', '2602BPC18G'));
  assert.deepEqual(pick(r), { support: 'ok', cpu: 'arm64', cpuSure: true, edition: 'normal' });
  assert.equal(r.driver.name, 'PanVK G925 v0.003');
  const bare = D.decide(phone('Mali-G925', ''));
  assert.deepEqual(pick(bare), { support: 'ok', cpu: 'arm64', cpuSure: true, edition: 'normal' });
});

test('PowerVR BXM-8-256 -> arm64, Lite, slow, phone driver', () => {
  const r = D.decide(phone('PowerVR B-Series BXM-8-256', '2409FPCC4G'));
  assert.deepEqual(pick(r), { support: 'slow', cpu: 'arm64', cpuSure: true, edition: 'lite' });
  assert.ok(r.warnings.includes('powervr-slow'));
  assert.equal(r.driver.kind, 'system');
});

test('PowerVR GE8320 -> unsupported', () => {
  const r = D.decide(phone('PowerVR Rogue GE8320', 'RMX3201'));
  assert.equal(r.support, 'unsupported');
  assert.ok(r.problems.includes('gpu-powervr-old'));
});

test('Adreno 506 -> unsupported', () => {
  const r = D.decide(phone('Adreno (TM) 506', 'SM-A207F'));
  assert.equal(r.support, 'unsupported');
  assert.ok(r.problems.includes('gpu-adreno-old'));
});

test('Android 10 -> unsupported (client hints and a full User-Agent)', () => {
  const r = D.decide(phone('Adreno (TM) 618', 'M2007J20CG', '10'));
  assert.equal(r.support, 'unsupported');
  assert.ok(r.problems.includes('android-old'));
  const full = D.decide({ gpu: 'Mali-G52 MC2', ua: 'Mozilla/5.0 (Linux; Android 10; SM-A217F) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/96.0 Mobile Safari/537.36', uaData: null });
  assert.equal(full.support, 'unsupported');
  assert.equal(full.client.model, 'SM-A217F');
});

test('Chrome reduced User-Agent without client hints: Android version unknown, not "10"', () => {
  const r = D.decide({ gpu: 'Adreno (TM) 710', ua: CHROME_REDUCED, uaData: null });
  assert.equal(r.client.android, null);
  assert.equal(r.client.model, '');
  assert.equal(r.support, 'ok');
  assert.ok(r.warnings.includes('android-unknown'));
});

test('desktop -> open on the phone', () => {
  const win = D.decide({ gpu: 'ANGLE (NVIDIA, NVIDIA GeForce RTX 3060 Direct3D11 vs_5_0 ps_5_0, D3D11)',
    ua: 'Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36',
    platform: 'Win32', uaData: { platform: 'Windows', mobile: false } });
  assert.equal(win.os, 'desktop');
  assert.equal(win.support, 'not-android');
  const ios = D.decide({ ua: 'Mozilla/5.0 (iPhone; CPU iPhone OS 18_1 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/18.1 Mobile/15E148 Safari/604.1' });
  assert.equal(ios.os, 'ios');
  assert.equal(ios.support, 'not-android');
  const ipad = D.decide({ ua: 'Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/18.1 Safari/605.1.15', platform: 'MacIntel', maxTouchPoints: 5 });
  assert.equal(ipad.os, 'ios');
});

test('unknown / empty GPU -> normal arm64 with the ARMv8.0 hint', () => {
  const r = D.decide(phone('', ''));
  assert.deepEqual(pick(r), { support: 'unknown', cpu: 'arm64', cpuSure: false, edition: 'normal' });
  assert.ok(r.warnings.includes('gpu-unknown'));
  const odd = D.decide(phone('Vivante GC7000UL', ''));
  assert.equal(odd.support, 'untested');
  assert.equal(odd.cpuSure, false);
});

// --- more of the table ----------------------------------------------------------------------------------------------

test('Samsung model codes decide the CPU when the GPU name is missing', () => {
  assert.equal(D.decide(phone('', 'SM-G973F')).cpu, 'armv8.0');    // S10, Exynos 9820
  assert.equal(D.decide(phone('', 'SM-N975F')).cpu, 'armv8.0');    // Note10+, Exynos 9825
  assert.equal(D.decide(phone('', 'SM-G988B')).cpu, 'armv8.0');    // S20 Ultra, Exynos 990
  assert.equal(D.decide(phone('', 'SM-G780F')).cpu, 'armv8.0');    // S20 FE 4G, Exynos 990
  assert.equal(D.decide(phone('', 'SM-N770F')).cpu, 'armv8.0');    // Note10 Lite, Exynos 9810
  assert.equal(D.decide(phone('', 'SM-A515F')).cpu, 'armv8.0');    // A51, Exynos 9611
  const sd = D.decide(phone('', 'SM-G973U'));                       // S10 US, Snapdragon 855
  assert.equal(sd.cpu, 'arm64');
  assert.equal(sd.cpuSure, true);
  assert.equal(D.decide(phone('', 'SM-G9730')).cpu, 'arm64');      // S10 China
  assert.equal(D.decide(phone('', 'SM-G781B')).cpu, 'arm64');      // S20 FE 5G, Snapdragon 865
  assert.equal(D.decide(phone('', 'SM-G986N')).cpu, 'arm64');      // S20+ Korea, Snapdragon 865
  assert.equal(D.decide(phone('', 'SM-G973N')).cpu, 'armv8.0');    // S10 Korea, Exynos 9820
});

test('older Bifrost Malis (G71/G72/G51) sit on ARMv8.0 cores', () => {
  for (const gpu of ['Mali-G72 MP3', 'Mali-G72', 'Mali-G71 MP2', 'Mali-G51 MP4']) {
    const r = D.decide(phone(gpu, ''));
    assert.equal(r.cpu, 'armv8.0', gpu);
    assert.equal(r.edition, 'lite', gpu);
    assert.equal(r.support, 'slow', gpu);
  }
});

test('Mali-G52 (Helio G85, no core count) -> arm64, Lite, slow', () => {
  const r = D.decide(phone('Mali-G52', 'M2003J15SC'));
  assert.deepEqual(pick(r), { support: 'slow', cpu: 'arm64', cpuSure: true, edition: 'lite' });
});

test('Mali Midgard and Utgard -> unsupported', () => {
  assert.equal(D.decide(phone('Mali-T830 MP2', '')).support, 'unsupported');
  assert.equal(D.decide(phone('Mali-400 MP', '')).support, 'unsupported');
});

test('Adreno rows of table 3', () => {
  const r642 = D.decide(phone('Adreno (TM) 642L', 'RMX3363'));
  assert.equal(r642.gpu.name, 'Adreno 642L');
  assert.equal(r642.driver.kind, 'auto');
  assert.equal(r642.driver.status, 'try');
  assert.ok(r642.warnings.includes('hot-642l'));
  assert.equal(D.decide(phone('Adreno (TM) 650', '')).driver.name, 'TurnipZ v0.5.0');
  const r618 = D.decide(phone('Adreno (TM) 618', 'M2007J20CG'));
  assert.equal(r618.driver.name, 'TurnipZ v0.5.0');
  assert.equal(r618.edition, 'lite');
  assert.equal(r618.cpu, 'arm64');
  const r730 = D.decide(phone('Adreno (TM) 730', '21121210G'));
  assert.deepEqual(r730.driver, { name: 'Mainline Turnip v32 sync', kind: 'download', status: 'tested' });
  assert.ok(r730.warnings.includes('hot-8gen1'));
  assert.equal(D.decide(phone('Adreno (TM) 735', '')).driver.status, 'try');
  assert.equal(D.decide(phone('Adreno (TM) 720', '')).driver.kind, 'auto');
});

test('Xclipse rows', () => {
  const r960 = D.decide(phone('ANGLE ((Samsung Xclipse 960) on Vulkan 1.4.304)', 'SM-S942B'));
  assert.equal(r960.gpu.name, 'Xclipse 960');
  assert.deepEqual(pick(r960), { support: 'ok', cpu: 'arm64', cpuSure: true, edition: 'normal' });
  assert.equal(r960.driver.name, 'radv-xclipse v1.9.0');
  const r540 = D.decide(phone('ANGLE ((Samsung Xclipse 540) on Vulkan 1.3.304)', 'SM-A566B'));
  assert.equal(r540.support, 'untested');
  assert.equal(r540.driver.status, 'try');
});

test('Mali v10-v12 rows: malisx2 first, tested only on the G57/G68/G610', () => {
  assert.equal(D.decide(phone('Mali-G610 MC6', '')).driver.status, 'tested');
  assert.equal(D.decide(phone('Mali-G68 MC4', '')).driver.status, 'tested');
  const g615 = D.decide(phone('Mali-G615 MC2', ''));
  assert.equal(g615.driver.name, 'malisx2 0.7.0');
  assert.equal(g615.driver.status, 'try');
  assert.equal(g615.preset.normal, D.PRESET.SUPER_RINGAN);
  assert.equal(g615.edition, 'normal');
  const g725 = D.decide(phone('Mali-G725 MC8', ''));
  assert.equal(g725.driver.name, 'JimVulkan mali-panvk r10');
  assert.equal(g725.support, 'untested');
});

test('table 4: Dimensity 8000/8100/9000 phones by model code -> faux123 first, malisx2 note', () => {
  const t12 = D.decide(phone('Mali-G610 MC6', '22071212AG', '15'));
  assert.equal(t12.family, 'mali-v10-d8100');
  assert.deepEqual(t12.driver, { name: 'PanVK faux123 v1.1.9', kind: 'download', status: 'try' });
  assert.equal(t12.driverNote, 'malisx2-old-kernel');
  assert.equal(t12.support, 'ok');
  for (const m of ['22041216G', '22041216UG', '22041216I', '22041216UI', '22041216C', '22041216UC', '22041211AC']) {
    assert.equal(D.oldKernelPhone(m), 'd8100', m);
    assert.equal(D.decide(phone('Mali-G610 MC6', m)).family, 'mali-v10-d8100', m);
  }
  const k50pro = D.decide(phone('Mali-G710 MC10', '22011211C'));
  assert.equal(k50pro.family, 'mali-v10-d9000');
  assert.equal(k50pro.driver.name, 'PanVK faux123 v1.1.9');
  assert.equal(k50pro.driverNote, 'malisx2-old-kernel');
  // Redmi K40S / POCO F4 (Snapdragon 870) share the 22021211 base: not caught.
  assert.equal(D.oldKernelPhone('22021211RC'), null);
  assert.equal(D.oldKernelPhone('22021211RG'), null);
  assert.equal(D.decide(phone('Adreno (TM) 650', '22021211RG')).driver.name, 'TurnipZ v0.5.0');
});

test('table 4: other Mali-G610 / G710 phones keep malisx2 first, with the Dimensity note', () => {
  const gt20 = D.decide(phone('Mali-G610 MC6', 'Infinix X6871'));
  assert.equal(gt20.family, 'mali-v10');
  assert.deepEqual(gt20.driver, { name: 'malisx2 0.7.0', kind: 'download', status: 'tested' });
  assert.equal(gt20.driverNote, 'malisx2-dimensity');
  const noModel = D.decide(phone('Mali-G710 MC10', ''));
  assert.equal(noModel.driver.name, 'malisx2 0.7.0');
  assert.equal(noModel.driverNote, 'malisx2-dimensity');
  // A D8100 model code with another GPU name (a mismatch) still follows the code only for the v9-v12 Malis.
  assert.equal(D.decide(phone('Adreno (TM) 730', '22071212AG')).driver.name, 'Mainline Turnip v32 sync');
  assert.equal(D.decide(phone('Mali-G57 MC2', 'Infinix X6853')).driverNote, null);
  assert.equal(D.decide(phone('Mali-G52 MC2', '')).driver.kind, 'download');
});

test('ANGLE-wrapped names parse like the bare ones', () => {
  assert.equal(D.parseGpu('ANGLE (Qualcomm, Adreno (TM) 610, OpenGL ES 3.2)').model, 610);
  assert.equal(D.parseGpu('ANGLE (Qualcomm, Vulkan 1.1.128 (Adreno (TM) 610 (0x06010001)), Qualcomm Incorporated)').model, 610);
  const mali = D.parseGpu('ANGLE (ARM, Mali-G57 MC2, OpenGL ES 3.2)');
  assert.equal(mali.model, 57);
  assert.equal(mali.cores, 2);
  assert.equal(mali.name, 'Mali-G57 MC2');
});

test('32-bit Android (armv7l) -> unsupported', () => {
  const r = D.decide({ gpu: 'Adreno (TM) 610', ua: 'Mozilla/5.0 (Linux; Android 11; SM-A025F) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/96.0 Mobile Safari/537.36', platform: 'Linux armv7l' });
  assert.equal(r.support, 'unsupported');
  assert.ok(r.problems.includes('32bit'));
});

test('Firefox for Android: real Android version, no model', () => {
  const c = D.parseClient({ ua: 'Mozilla/5.0 (Android 14; Mobile; rv:133.0) Gecko/133.0 Firefox/133.0' });
  assert.equal(c.os, 'android');
  assert.equal(c.android, 14);
  assert.equal(c.model, '');
});

test('release assets: the four APKs, the digest, the .sha256 files, 1.0 names, PGO left out', () => {
  const asset = (name, digest) => ({ name, size: 100, browser_download_url: 'https://example.invalid/' + name, digest });
  const sha = 'sha256:' + 'ab'.repeat(32);
  const a = D.pickAssets([
    asset('b4s-1.1.1-android-arm64.apk', sha), asset('b4s-1.1.1-android-arm64.apk.sha256'),
    asset('b4slite-1.1.1-android-arm64.apk'), asset('b4s-1.1.1-android-armv8.0.apk'),
    asset('b4s-1.1.1-pgo-android-arm64.apk'), asset('recompa.json'),
  ]);
  assert.equal(a.normal.arm64.name, 'b4s-1.1.1-android-arm64.apk');
  assert.equal(a.normal.arm64.sha256, 'ab'.repeat(32));
  assert.ok(a.normal.arm64.sha256Url.endsWith('.apk.sha256'));
  assert.equal(a.lite.arm64.sha256, null);
  assert.equal(a.normal.armv80.name, 'b4s-1.1.1-android-armv8.0.apk');
  assert.equal(a.lite.armv80, null);
  assert.equal(D.pickAssets([asset('b4s-1.0.apk')]).normal.arm64.name, 'b4s-1.0.apk');
});

console.log(`\n${passed} passed, ${failed} failed`);
if (failed) process.exit(1);
