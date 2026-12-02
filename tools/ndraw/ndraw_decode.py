#!/usr/bin/env python3
"""B4S nDraw, Phase 1: offline decoder of a B4S_NDRAW_DUMP capture (runtime/b4s/ndraw_stats.cpp).

Repeats the runtime's walk of the sRender command lists (the executor 0xdbf170's order and state record)
on the captured memory and prints the same per-frame lines ("ndraw-frame N: ...", B4S_NDRAW_STATS=2) and,
for the whole capture, the same summary as the runtime's 5 s report; so the statistics can be redone,
extended or cross-checked without the phone. Layouts: docs/research/ndraw-native-feasibility.md, Phase 1.

    ndraw_decode.py <capture.bin>                  per-frame lines and the summary
    ndraw_decode.py <capture.bin> --draws [N]      also every draw (first N per frame)
    ndraw_decode.py <capture.bin> --objects [N]    also the most used objects of each class (top N)

Capture format (little endian): "B4SNDRW1", u32 version (1), u32 0, u64 image base; then records
{char tag[4]; u32 0; u64 size; payload}: FRAM {u64 frame, u64 sRender}, per chunk CHNK {u32 context,
u32 entries, u64 list, u64 GfxContext*, u64 sRender} followed by MEM {u64 address, bytes} and MISS
{u64 address, u64 size} (bytes the runtime could not read), FEND {u32 frame}. A frame is captured whole.

Captures hold game data: keep them out of the repository (build/ is ignored).
"""
import argparse
import bisect
import struct
import sys
from collections import Counter, defaultdict

M64 = (1 << 64) - 1
SEED = 0x6E44726177
K_CTX_DESC, K_FRAME_MEM, K_FRAME_MEM_SIZE = 0x1100900, 0x678A0, 0x678BC
MAX_DEPTH = 80

STATS = ('entries chunks t0 t1 t2 t3 t4 t5 t6 tx draws auto indexed instanced inst_indexed clear ref ref_merged nested '
         'rt_switch pass_change clear_depth clear_stencil clear_at_pass_start state_switch blend_write dss_write '
         'rs_write vs_change ps_change gs_draws prim_change pipe_change sig_same tex_same cb_same vtx_same tex_binds '
         'rt_tex_binds smp_binds cb_binds cb_bytes vb_elems instances elements draws_ctx0 draws_ctx1 draws_ctx2 '
         'draws_ctx3').split()
CATS = ('cmds rtsets statesets bindings geoms progs vs ps gs textures samplers cbufs vbs ibs rtvs dsvs layouts '
        'blends dss raster pipelines bindsigs').split()
S = {name: i for i, name in enumerate(STATS)}
C = {name: i for i, name in enumerate(CATS)}
DRAW_KIND = {'auto': 'draw', 'indexed': 'indexed', 'instanced': 'instanced', 'inst_indexed': 'inst-indexed',
             'clear': 'clear', 'ref': 'ref'}


def mix(h, v):
    h = (h ^ v) & M64
    h = ((h << 27) | (h >> 37)) & M64
    return (h * 0x9E3779B97F4A7C15) & M64


class Missing(Exception):
    pass


class Memory:
    """The bytes of one captured frame: blocks by address (later blocks win where they overlap)."""

    def __init__(self):
        self.blocks = {}
        self.starts = []
        self.missing = []

    def add(self, addr, data):
        old = self.blocks.get(addr)
        if old is None or len(data) > len(old):
            self.blocks[addr] = data

    def seal(self):
        self.starts = sorted(self.blocks)

    def read(self, addr, n):
        i = bisect.bisect_right(self.starts, addr) - 1
        while i >= 0:
            a = self.starts[i]
            data = self.blocks[a]
            if addr + n <= a + len(data):
                return data[addr - a:addr - a + n]
            if a + 0x1000000 < addr:
                break
            i -= 1
        raise Missing(f'{addr:#x}+{n:#x}')

    def r64(self, a):
        return struct.unpack('<Q', self.read(a, 8))[0]

    def r32(self, a):
        return struct.unpack('<I', self.read(a, 4))[0]

    def r8(self, a):
        return self.read(a, 1)[0]


class Chunk:
    def __init__(self, ctx, count, entries, gfx, srender):
        self.ctx, self.count, self.entries, self.gfx, self.srender = ctx, count, entries, gfx, srender
        self.stats = [0] * len(STATS)
        self.uses = [0] * len(CATS)
        self.records = []
        self.draws = []
        self.error = None


class Bound:
    def __init__(self):
        self.rtset = self.stateset = self.binding = 0
        self.rtv = [0] * 4
        self.dsv = 0
        self.surf = [0] * 5
        self.fmt = [0] * 5
        self.blend = self.dss = self.rs = 0
        self.state_key = 0
        self.vs = self.ps = self.gs = self.fetch = self.layout = 0
        self.strides = 0
        self.pipe = self.tex_sig = self.cb_sig = self.vtx_sig = 0
        self.last_tex = self.last_cb = self.last_vtx = 0
        self.draws_in_pass = 0
        self.textures = []


class Walker:
    """runtime/b4s/ndraw_stats.cpp Walker, line by line."""

    def __init__(self, mem, chunk, keep_draws):
        self.m, self.out, self.b = mem, chunk, Bound()
        self.last = [0] * len(CATS)
        self.keep_draws = keep_draws

    def use(self, c, key):
        if not key:
            return
        self.out.uses[c] += 1
        if key != self.last[c]:
            self.last[c] = key
            self.out.records.append((c, key))

    def count(self, s, n=1):
        self.out.stats[s] += n

    def binding(self, B):
        m, b = self.m, self.b
        if not B:
            return
        P = m.r64(B + 8)
        vso, pso = m.r64(P + 0x28), m.r64(P + 0x30)
        es = m.r64(vso + 0x20)
        vs, gs = es, 0
        if es:
            gso = m.r64(P + 0x38)
            gs = m.r64(gso + 0x18)
            self.count(S['gs_draws'])
        else:
            vs = m.r64(vso + 0x18)
        ps = m.r64(pso + 0x18)
        if vs != b.vs or not b.binding:
            self.count(S['vs_change'])
        if ps != b.ps or not b.binding:
            self.count(S['ps_change'])
        b.vs, b.ps, b.gs = vs, ps, gs
        b.fetch = m.r64(vso + 0x28)
        b.layout = m.r64(P + 0x58)
        for c, key in (('bindings', B), ('progs', P), ('vs', vs), ('ps', ps), ('gs', gs), ('layouts', b.layout)):
            self.use(C[c], key)
        lst = m.r64(P + 8)
        g0, g1, g2 = m.r32(P + 0x10), m.r32(P + 0x14), m.r32(P + 0x18)
        stages = ((4 if es else 2, 0, g0), (1, g0 & 0xff, g1), (3, (g0 & 0xff) + (g1 & 0xff), g2))
        tex = cb = SEED
        b.textures = []
        for stage, base, groups in stages:
            ns, nt, nc = (groups >> 8) & 0xff, (groups >> 16) & 0xff, groups >> 24
            k = base
            for _ in range(ns):
                w = m.r32(lst + 4 * k)
                k += 1
                smp = m.r64(B + 0x10 + 8 * ((w >> 6) & 0x3ff))
                self.use(C['samplers'], smp)
                self.count(S['smp_binds'])
                tex = mix(mix(tex, stage << 8 | (w & 0x3f)), smp)
            for _ in range(nt):
                w = m.r32(lst + 4 * k)
                k += 1
                t = m.r64(B + 0x10 + 8 * ((w >> 6) & 0x3ff))
                kind = m.r32(t + 0x14)
                if kind in (2, 5):
                    self.count(S['rt_tex_binds'])
                self.use(C['textures'], t)
                self.count(S['tex_binds'])
                tex = mix(mix(tex, 1 << 16 | stage << 8 | (w & 0x3f)), t)
                b.textures.append(t)
            for _ in range(nc):
                w = m.r32(lst + 4 * k)
                k += 1
                address = m.r64(B + 0x10 + 8 * ((w >> 6) & 0x3ff)) & ~0xf & M64
                size = w >> 16
                self.use(C['cbufs'], address)
                self.count(S['cb_binds'])
                self.count(S['cb_bytes'], size)
                cb = mix(mix(cb, stage << 8 | (w & 0x3f)), (address ^ (size << 48)) & M64)
        b.tex_sig, b.cb_sig = tex, cb
        if not b.binding or ((m.r32(b.binding) ^ m.r32(B)) & 0x1fe00000):
            self.count(S['prim_change'])
        b.binding = B

    def rtset(self, R):
        m, b = self.m, self.b
        if R == b.rtset or not R:
            return
        self.count(S['rt_switch'])
        self.use(C['rtsets'], R)
        before = list(b.surf)
        for i in range(4):
            v = m.r64(R + 8 * i)
            self.use(C['rtvs'], v)
            if v and v != b.rtv[i]:
                rt = m.r64(v + 0x20)
                b.rtv[i] = v
                b.surf[i] = m.r32(rt)
                b.fmt[i] = m.r32(rt + 0x10) | m.r32(rt + 0x14) << 32
        d = m.r64(R + 0x20)
        self.use(C['dsvs'], d)
        if d != b.dsv:
            b.dsv = d
            b.surf[4] = b.fmt[4] = 0
            if d:
                drt = m.r64(d + 0x20)
                b.surf[4] = m.r32(drt + 0x10)
                b.fmt[4] = m.r32(drt) | m.r32(drt + 4) << 32
        if before != b.surf:
            self.count(S['pass_change'])
            b.draws_in_pass = 0
        b.rtset = R

    def stateset(self, St):
        m, b = self.m, self.b
        if St == b.stateset or not St:
            return
        prev = b.stateset
        bl, ds, rs = m.r64(St + 8), m.r64(St + 0x10), m.r64(St + 0x18)
        self.count(S['state_switch'])
        for c, key in (('statesets', St), ('blends', bl), ('dss', ds), ('raster', rs)):
            self.use(C[c], key)
        if bl != b.blend:
            if not prev or not b.blend or m.r32(b.blend + 0x10) != m.r32(bl + 0x10):
                self.count(S['blend_write'])
            b.blend = bl
        ref_differs = bool(prev) and m.r8(St + 4) != m.r8(prev + 4)
        if ds != b.dss or ref_differs:
            if not prev or not b.dss or ref_differs or m.r32(b.dss + 0x10) != m.r32(ds + 0x10):
                self.count(S['dss_write'])
            b.dss = ds
        variant_differs = bool(prev) and bool((m.r32(St + 4) ^ m.r32(prev + 4)) & 0x100)
        if rs != b.rs or variant_differs:
            if not prev or not b.rs or variant_differs or m.r32(b.rs + 0x10) != m.r32(rs + 0x10):
                self.count(S['rs_write'])
            b.rs = rs
        v = rs + ((m.r32(St + 4) >> 8) & 1) * 0x20
        key = mix(mix(mix(SEED, m.r32(bl + 0x24)), m.r32(bl + 0x28)), m.r32(bl + 0x2c))
        key = mix(mix(key, m.r32(ds + 0x1c)), m.r32(ds + 0x24))
        b.state_key = mix(mix(mix(key, m.r32(v + 0x24)), m.r32(v + 0x28)), m.r32(v + 0x2c))
        b.stateset = St

    def geometry(self, G, step):
        m, b = self.m, self.b
        if not G:
            return
        self.use(C['geoms'], G)
        ib = m.r64(G + 0x38)
        self.use(C['ibs'], ib)
        vtx = mix(mix(SEED, ib), step)
        for s in range(4):
            vb = m.r64(G + 8 * s)
            self.use(C['vbs'], vb)
            vtx = mix(mix(vtx, vb), m.r32(G + 0x24 + 4 * s))
        b.strides = m.r32(G + 0x20)
        b.vtx_sig = mix(vtx, b.strides)
        if b.layout:
            self.count(S['vb_elems'], m.r32(b.layout))

    def draw(self, c, kind, step, count, clear_flags, entry):
        m, b = self.m, self.b
        self.binding(m.r64(c + 0x18))
        self.rtset(m.r64(c + 8))
        self.stateset(m.r64(c + 0x10))
        self.geometry(m.r64(c + 0x20), step)
        if clear_flags & 0x10:
            self.count(S['clear_depth'])
        if clear_flags & 0x20:
            self.count(S['clear_stencil'])
        if clear_flags & 0x30 and not b.draws_in_pass:
            self.count(S['clear_at_pass_start'])
        self.count(S['draws'])
        self.count(S[kind])
        self.count(S['draws_ctx0'] + min(self.out.ctx, 3))
        self.count(S['elements'], count)
        b.draws_in_pass += 1
        pipe = mix(mix(mix(mix(SEED, b.vs), b.ps), b.gs), b.fetch)
        pipe = mix(mix(mix(mix(pipe, b.layout), b.strides), b.state_key),
                   (m.r32(b.binding) >> 21) & 0xff if b.binding else 0)
        for f in b.fmt:
            pipe = mix(pipe, f)
        pipe = pipe or 1
        if pipe != b.pipe:
            self.count(S['pipe_change'])
        b.pipe = pipe
        self.use(C['pipelines'], pipe)
        tex, cb, vtx = b.tex_sig == b.last_tex, b.cb_sig == b.last_cb, b.vtx_sig == b.last_vtx
        self.count(S['tex_same'], int(tex))
        self.count(S['cb_same'], int(cb))
        self.count(S['vtx_same'], int(vtx))
        self.count(S['sig_same'], int(tex and cb and vtx))
        sig = mix(mix(mix(SEED, b.tex_sig), b.cb_sig), b.vtx_sig)
        self.use(C['bindsigs'], sig or 1)
        b.last_tex, b.last_cb, b.last_vtx = b.tex_sig, b.cb_sig, b.vtx_sig
        if self.keep_draws:
            self.out.draws.append(dict(entry=entry, kind=DRAW_KIND[kind], cmd=c, rtset=b.rtset, stateset=b.stateset,
                                       binding=b.binding, geom=m.r64(c + 0x20), vs=b.vs, ps=b.ps, gs=b.gs, pipe=pipe,
                                       count=count, surf=list(b.surf), textures=list(b.textures),
                                       same=('T' if tex else '-') + ('C' if cb else '-') + ('V' if vtx else '-')))

    def run(self, entries, count):
        m = self.m
        st = [[entries, entries + 16 * count]]
        d = 0
        index = 0
        while True:
            e = st[d][0]
            st[d][0] += 16
            if e >= st[d][1]:
                done = False
                while True:
                    if d <= 0:
                        done = True
                        break
                    st.pop()
                    d -= 1
                    e = st[d][0]
                    if e < st[d][1]:
                        st[d][0] = e + 16
                        break
                if done:
                    return
            cmd = m.r64(e + 8)
            t = (m.r32(cmd) >> 16) & 0xf
            self.count(S['entries'])
            self.count(S['t0'] + min(t, 7))
            self.use(C['cmds'], cmd)
            if t == 0:
                self.draw(cmd, 'auto', 0, m.r32(cmd + 0x28), 0, index)
            elif t == 1:
                self.draw(cmd, 'indexed', 0, m.r32(cmd + 0x28), 0, index)
            elif t == 2:
                self.count(S['instances'], m.r32(cmd + 0x30))
                self.draw(cmd, 'instanced', m.r32(cmd + 0x34), m.r32(cmd + 0x28), 0, index)
            elif t == 3:
                self.count(S['instances'], m.r32(cmd + 0x34))
                self.draw(cmd, 'inst_indexed', m.r32(cmd + 0x38), m.r32(cmd + 0x28), 0, index)
            elif t == 4:
                inner = m.r64(cmd + 0x20)
                self.draw(inner, 'clear', 0, m.r32(inner + 0x28), m.r32(cmd + 4), index)
            elif t == 5:
                ref = m.r64(cmd + 0x30)
                if st[d][0] < st[d][1]:
                    nxt = m.r64(st[d][0] + 8)
                    if ((m.r32(nxt) & 0xf0000) == 0x50000 and m.r64(nxt + 0x28) == m.r64(cmd + 0x28)
                            and all(m.r32(nxt + o) == m.r32(cmd + o) for o in (0x14, 0x20, 0x1c, 0x18, 0x24))
                            and m.r64(nxt + 8) == m.r64(cmd + 8)):
                        st[d][0] += 16
                        self.count(S['entries'])
                        self.count(S['t5'])
                        self.count(S['ref_merged'])
                        self.use(C['cmds'], nxt)
                        index += 1
                self.draw(ref, 'ref', 0, m.r32(ref + 0x28), 0, index)
            elif t == 6:
                if d + 1 < MAX_DEPTH:
                    lst, n = m.r64(cmd + 0x10), m.r32(cmd + 0x18)
                    st.append([lst, lst + 16 * n])
                    d += 1
                    self.count(S['nested'])
            index += 1


class Seen:
    def __init__(self):
        self.last = [dict() for _ in CATS]

    def touch(self, c, key, frame):
        last = self.last[c].get(key)
        self.last[c][key] = frame
        if last == frame:
            return 0
        return 1 if last is not None and last + 1 == frame else 2


def read_capture(path):
    data = open(path, 'rb').read()
    if data[:8] != b'B4SNDRW1':
        sys.exit(f'{path}: not an nDraw capture (B4SNDRW1)')
    version, _, image_base = struct.unpack_from('<IIQ', data, 8)
    pos = 24
    frames = []
    frame = None
    while pos + 16 <= len(data):
        tag = data[pos:pos + 4]
        size, = struct.unpack_from('<Q', data, pos + 8)
        body = data[pos + 16:pos + 16 + size]
        pos += 16 + size
        if tag == b'FRAM':
            seq, srender = struct.unpack_from('<QQ', body)
            frame = dict(seq=seq, srender=srender, chunks=[], mem=Memory(), complete=False)
        elif frame is None:
            continue
        elif tag == b'CHNK':
            ctx, count, entries, gfx, srender = struct.unpack_from('<IIQQQ', body)
            frame['chunks'].append(Chunk(ctx, count, entries, gfx, srender))
        elif tag == b'MEM ':
            addr, = struct.unpack_from('<Q', body)
            frame['mem'].add(addr, body[8:])
        elif tag == b'MISS':
            frame['mem'].missing.append(struct.unpack_from('<QQ', body))
        elif tag == b'FEND':
            frame['complete'] = True
            frame['mem'].seal()
            frames.append(frame)
            frame = None
    return image_base, frames


def walk_frame(frame, seen, keep_draws, frame_mem_size):
    """frame_mem_size: [the largest size of cDraw's per-frame memory seen so far] (as the runtime keeps it)"""
    stats = [0] * len(STATS)
    distinct, prev, transient, uses = ([0] * len(CATS) for _ in range(4))
    errors = []
    for ch in frame['chunks']:
        walker = Walker(frame['mem'], ch, keep_draws)
        try:
            walker.run(ch.entries, ch.count)
        except Missing as e:
            ch.error = f'context {ch.ctx}: memory not captured at {e}'
            errors.append(ch.error)
        for k, v in enumerate(ch.stats):
            stats[k] += v
        stats[S['chunks']] += 1
        for k, v in enumerate(ch.uses):
            uses[k] += v
        m = frame['mem']
        bases = [m.r64(ch.srender + K_FRAME_MEM + 8 * k) for k in range(3)]
        frame_mem_size[0] = max(frame_mem_size[0], m.r32(ch.srender + K_FRAME_MEM_SIZE))
        for c, key in ch.records:
            r = seen.touch(c, key, frame['seq'])
            if r:
                distinct[c] += 1
                prev[c] += r == 1
                transient[c] += (CATS[c] not in ('pipelines', 'bindsigs')
                                 and any(b and 0 <= key - b < frame_mem_size[0] for b in bases))
    return dict(stats=stats, distinct=distinct, prev=prev, transient=transient, uses=uses, errors=errors)


def frame_line(seq, f):
    parts = [f'ndraw-frame {seq}:'] + [f'{name}={f["stats"][k]}' for k, name in enumerate(STATS)] + ['|']
    parts += [f'{name}={f["distinct"][c]}/{f["prev"][c]}/{f["transient"][c]}/{f["uses"][c]}' for c, name in enumerate(CATS)]
    return ' '.join(parts)


def pct(part, whole):
    return f'{100.0 * part / whole:.0f} %' if whole else '0 %'


def summary(results):
    n = len(results)
    t = [sum(r['stats'][k] for r in results) for k in range(len(STATS))]
    tot = {key: [sum(r[key][c] for r in results) for c in range(len(CATS))] for key in ('distinct', 'prev', 'transient', 'uses')}

    def avg(name):
        return t[S[name]] / n

    max_draws = max(r['stats'][S['draws']] for r in results)
    out = [
        f'ndraw: in the capture: {n} frames; per frame: {avg("entries"):.0f} list entries in {avg("chunks"):.1f} chunks '
        f'(draws per context {avg("draws_ctx0"):.0f}/{avg("draws_ctx1"):.0f}/{avg("draws_ctx2"):.0f}/{avg("draws_ctx3"):.0f}); '
        f'commands t0 {avg("t0"):.0f} t1 {avg("t1"):.0f} t2 {avg("t2"):.0f} t3 {avg("t3"):.0f} t4 {avg("t4"):.0f} '
        f't5 {avg("t5"):.0f} t6 {avg("t6"):.0f} other {avg("tx"):.0f}; {avg("draws"):.0f} draws (max {max_draws}): '
        f'{avg("auto"):.0f} auto, {avg("indexed"):.0f} indexed, {avg("instanced"):.0f} instanced, '
        f'{avg("inst_indexed"):.0f} instanced indexed, {avg("clear"):.0f} clears, {avg("ref"):.0f} type-5 refs '
        f'(+{avg("ref_merged"):.0f} merged); {avg("elements"):.0f} indices/vertices, {avg("instances"):.0f} instances',
        f'ndraw: per frame: {avg("pass_change"):.1f} passes (target changes; {avg("rt_switch"):.1f} RT-set switches, '
        f'{(t[S["draws"]] / t[S["pass_change"]]) if t[S["pass_change"]] else 0.0:.1f} draws per pass); clears: '
        f'{avg("clear_depth"):.1f} depth, {avg("clear_stencil"):.1f} stencil, {avg("clear_at_pass_start"):.1f} of them '
        f'first in their pass; {avg("state_switch"):.0f} state-set switches (register writes: blend {avg("blend_write"):.0f}, '
        f'depth-stencil {avg("dss_write"):.0f}, raster {avg("rs_write"):.0f}); shader changes VS {avg("vs_change"):.0f} '
        f'PS {avg("ps_change"):.0f}; {avg("gs_draws"):.0f} GS draws; {avg("prim_change"):.0f} primitive-type changes',
        f'ndraw: per frame: {tot["distinct"][C["pipelines"]] / n:.0f} distinct pipeline keys '
        f'({pct(tot["prev"][C["pipelines"]], tot["distinct"][C["pipelines"]])} also in the previous frame; the key changes '
        f'in {pct(t[S["pipe_change"]], t[S["draws"]])} of draws); same as the previous draw: all bindings '
        f'{pct(t[S["sig_same"]], t[S["draws"]])}, textures+samplers {pct(t[S["tex_same"]], t[S["draws"]])}, CBs '
        f'{pct(t[S["cb_same"]], t[S["draws"]])}, vertex+index {pct(t[S["vtx_same"]], t[S["draws"]])}; binds: '
        f'{avg("tex_binds"):.0f} textures ({avg("rt_tex_binds"):.0f} render targets), {avg("smp_binds"):.0f} samplers, '
        f'{avg("cb_binds"):.0f} CBs ({avg("cb_bytes") / 1024:.0f} KB), {avg("vb_elems"):.0f} vertex elements',
    ]
    line = 'ndraw: distinct per frame (also in the previous frame / in cDraw frame memory; uses):'
    for c, name in enumerate(CATS):
        d = tot['distinct'][c]
        tr = '-' if name in ('pipelines', 'bindsigs') else pct(tot['transient'][c], d)
        line += f' {name} {d / n:.0f} ({pct(tot["prev"][c], d)} / {tr}; {tot["uses"][c] / n:.0f})'
    out.append(line)
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('capture')
    ap.add_argument('--draws', nargs='?', type=int, const=1 << 30, default=0, help='list draws (first N per frame)')
    ap.add_argument('--objects', nargs='?', type=int, const=10, default=0, help='most used objects per class')
    args = ap.parse_args()
    image_base, frames = read_capture(args.capture)
    if not frames:
        sys.exit(f'{args.capture}: no complete frame')
    print(f'{args.capture}: {len(frames)} frames (sequence {frames[0]["seq"]}..{frames[-1]["seq"]}), image base '
          f'{image_base:#x}; "also in the previous frame" of frame {frames[0]["seq"]} has no previous frame here')
    seen = Seen()
    frame_mem_size = [0]
    results = []
    use_counts = [Counter() for _ in CATS]
    for frame in frames:
        r = walk_frame(frame, seen, args.draws > 0, frame_mem_size)
        results.append(r)
        print(frame_line(frame['seq'], r))
        for err in r['errors']:
            print(f'  error: {err}')
        if frame['mem'].missing:
            print(f'  {len(frame["mem"].missing)} ranges the runtime could not read')
        for ch in frame['chunks']:
            for c, key in ch.records:
                use_counts[c][key] += 1
            for d in ch.draws[:args.draws]:
                print(f'  ctx {ch.ctx} #{d["entry"]:5d} {d["kind"]:12s} n={d["count"]:6d} cmd {d["cmd"]:#x} rt {d["rtset"]:#x} '
                      f'st {d["stateset"]:#x} bind {d["binding"]:#x} geom {d["geom"]:#x} vs {d["vs"]:#x} ps {d["ps"]:#x} '
                      f'pipe {d["pipe"]:016x} same {d["same"]} targets {" ".join(f"{s:#x}" for s in d["surf"])} '
                      f'tex {" ".join(f"{t:#x}" for t in d["textures"])}')
    for line in summary(results):
        print(line)
    if args.objects:
        for c, name in enumerate(CATS):
            top = use_counts[c].most_common(args.objects)
            print(f'{name}: {len(use_counts[c])} distinct; most used (runs of the same object count once): ' +
                  ', '.join(f'{k:#x}={v}' for k, v in top))


if __name__ == '__main__':
    main()
