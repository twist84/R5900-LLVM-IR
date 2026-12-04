struct Params {
    v: array<vec4<u32>, 16>,
}

@group(0) @binding(0) var<storage, read_write> vram: array<atomic<u32>>;
@group(0) @binding(1) var<storage, read> tables: array<u32>;
@group(0) @binding(2) var<uniform> params: Params;
@group(0) @binding(3) var<storage, read> data: array<u32>;
@group(0) @binding(4) var<storage, read_write> clut: array<u32>;
@group(0) @binding(5) var<storage, read_write> scratch: array<u32>;
@group(0) @binding(6) var<storage, read> cache: array<u32>;
@group(0) @binding(7) var<storage, read_write> decoded: array<u32>;
@group(0) @binding(8) var<storage, read> native_atlases: array<u32>;

override SCALE: u32 = 1u;
override RASTER_WORKGROUP: u32 = 16u;
override RASTER_TILE: u32 = 16u;
override RASTER_LAZY_SETUP: u32 = 0u;
override RASTER_EARLY_DEPTH: u32 = 0u;
override RASTER_BILINEAR_COORDS: u32 = 0u;
override RASTER_PLOT_ADDRESS_CACHE: u32 = 0u;
override RASTER_RESIDENT: u32 = 0u;

const PSMCT32: u32 = 0x00u;
const PSMCT24: u32 = 0x01u;
const PSMCT16: u32 = 0x02u;
const PSMCT16S: u32 = 0x0Au;
const PSMT8: u32 = 0x13u;
const PSMT4: u32 = 0x14u;
const PSMT8H: u32 = 0x1Bu;
const PSMT4HL: u32 = 0x24u;
const PSMT4HH: u32 = 0x2Cu;
const PSMZ32: u32 = 0x30u;
const PSMZ24: u32 = 0x31u;
const PSMZ16: u32 = 0x32u;
const PSMZ16S: u32 = 0x3Au;

const T_OFF32: u32 = 0u;
const T_OFFZ32: u32 = 2048u;
const T_OFF16: u32 = 4096u;
const T_OFF16S: u32 = 8192u;
const T_OFFZ16: u32 = 12288u;
const T_OFFZ16S: u32 = 16384u;
const T_OFF8: u32 = 20480u;
const T_OFF4: u32 = 28672u;

const CLUT_ENTRIES: u32 = 512u;

fn prm(i: u32) -> u32 {
    return params.v[i / 4u][i % 4u];
}

struct Loc {
    word: u32,
    shift: u32,
    mask: u32,
}

fn page_addr(bp: u32, bw: u32, x: u32, y: u32, pw: u32, ph: u32) -> u32 {
    let per_row = max(1u, bw * 64u / pw);
    return bp * 256u + ((x / pw) + (y / ph) * per_row) * 8192u;
}

fn locate(psm: u32, bp: u32, bw: u32, x: u32, y: u32) -> Loc {
    var a = 0u;
    var shift = 0u;
    var mask = 0xFFFFFFFFu;
    switch psm {
        case 0x30u {
            a = page_addr(bp, bw, x, y, 64u, 32u) + tables[T_OFFZ32 + (y & 31u) * 64u + (x & 63u)];
        }
        case 0x31u {
            a = page_addr(bp, bw, x, y, 64u, 32u) + tables[T_OFFZ32 + (y & 31u) * 64u + (x & 63u)];
            mask = 0xFFFFFFu;
        }
        case 0x01u {
            a = page_addr(bp, bw, x, y, 64u, 32u) + tables[T_OFF32 + (y & 31u) * 64u + (x & 63u)];
            mask = 0xFFFFFFu;
        }
        case 0x02u {
            a = page_addr(bp, bw, x, y, 64u, 64u) + tables[T_OFF16 + (y & 63u) * 64u + (x & 63u)];
            shift = (a & 2u) * 8u;
            mask = 0xFFFFu;
        }
        case 0x0Au {
            a = page_addr(bp, bw, x, y, 64u, 64u) + tables[T_OFF16S + (y & 63u) * 64u + (x & 63u)];
            shift = (a & 2u) * 8u;
            mask = 0xFFFFu;
        }
        case 0x32u {
            a = page_addr(bp, bw, x, y, 64u, 64u) + tables[T_OFFZ16 + (y & 63u) * 64u + (x & 63u)];
            shift = (a & 2u) * 8u;
            mask = 0xFFFFu;
        }
        case 0x3Au {
            a = page_addr(bp, bw, x, y, 64u, 64u) + tables[T_OFFZ16S + (y & 63u) * 64u + (x & 63u)];
            shift = (a & 2u) * 8u;
            mask = 0xFFFFu;
        }
        case 0x13u {
            a = page_addr(bp, bw, x, y, 128u, 64u) + tables[T_OFF8 + (y & 63u) * 128u + (x & 127u)];
            shift = (a & 3u) * 8u;
            mask = 0xFFu;
        }
        case 0x14u {
            let n = tables[T_OFF4 + (y & 127u) * 128u + (x & 127u)];
            a = page_addr(bp, bw, x, y, 128u, 128u) + n / 2u;
            shift = (a & 3u) * 8u + (n & 1u) * 4u;
            mask = 0xFu;
        }
        case 0x1Bu {
            a = page_addr(bp, bw, x, y, 64u, 32u) + tables[T_OFF32 + (y & 31u) * 64u + (x & 63u)];
            shift = 24u;
            mask = 0xFFu;
        }
        case 0x24u {
            a = page_addr(bp, bw, x, y, 64u, 32u) + tables[T_OFF32 + (y & 31u) * 64u + (x & 63u)];
            shift = 24u;
            mask = 0xFu;
        }
        case 0x2Cu {
            a = page_addr(bp, bw, x, y, 64u, 32u) + tables[T_OFF32 + (y & 31u) * 64u + (x & 63u)];
            shift = 28u;
            mask = 0xFu;
        }
        default {
            a = page_addr(bp, bw, x, y, 64u, 32u) + tables[T_OFF32 + (y & 31u) * 64u + (x & 63u)];
        }
    }
    return Loc((a & 0x3FFFFFu) >> 2u, shift, mask);
}

struct Fmt {
    base: u32,
    per_row: u32,
    table: u32,
    bits: u32,
    mask: u32,
}

fn fmt_of(psm: u32, bp: u32, bw: u32) -> Fmt {
    var pws = 6u;
    var phs = 5u;
    var table = T_OFF32;
    var amask = 0u;
    var nbit = 0u;
    var fixed = 0u;
    var mask = 0xFFFFFFFFu;
    switch psm {
        case 0x30u {
            table = T_OFFZ32;
        }
        case 0x31u {
            table = T_OFFZ32;
            mask = 0xFFFFFFu;
        }
        case 0x01u {
            mask = 0xFFFFFFu;
        }
        case 0x02u {
            phs = 6u;
            table = T_OFF16;
            amask = 2u;
            mask = 0xFFFFu;
        }
        case 0x0Au {
            phs = 6u;
            table = T_OFF16S;
            amask = 2u;
            mask = 0xFFFFu;
        }
        case 0x32u {
            phs = 6u;
            table = T_OFFZ16;
            amask = 2u;
            mask = 0xFFFFu;
        }
        case 0x3Au {
            phs = 6u;
            table = T_OFFZ16S;
            amask = 2u;
            mask = 0xFFFFu;
        }
        case 0x13u {
            pws = 7u;
            phs = 6u;
            table = T_OFF8;
            amask = 3u;
            mask = 0xFFu;
        }
        case 0x14u {
            pws = 7u;
            phs = 7u;
            table = T_OFF4;
            amask = 3u;
            nbit = 1u;
            mask = 0xFu;
        }
        case 0x1Bu {
            fixed = 24u;
            mask = 0xFFu;
        }
        case 0x24u {
            fixed = 24u;
            mask = 0xFu;
        }
        case 0x2Cu {
            fixed = 28u;
            mask = 0xFu;
        }
        default {
        }
    }
    return Fmt(bp * 256u, max(1u, (bw * 64u) >> pws), table, pws | (phs << 4u) | (amask << 8u) | (nbit << 10u) | (fixed << 11u), mask);
}

fn addr(f: Fmt, x: u32, y: u32) -> Loc {
    let pws = f.bits & 15u;
    let phs = (f.bits >> 4u) & 15u;
    let amask = (f.bits >> 8u) & 3u;
    let nbit = (f.bits >> 10u) & 1u;
    let n = tables[f.table + ((y & ((1u << phs) - 1u)) << pws) + (x & ((1u << pws) - 1u))];
    let a = f.base + ((x >> pws) + (y >> phs) * f.per_row) * 8192u + (n >> nbit);
    return Loc((a & 0x3FFFFFu) >> 2u, (f.bits >> 11u) + (a & amask) * 8u + (n & nbit) * 4u, f.mask);
}

fn load_at(l: Loc, k: u32) -> u32 {
    return (atomicLoad(&vram[l.word * SCALE * SCALE + k]) >> l.shift) & l.mask;
}

fn read_sample(psm: u32, bp: u32, bw: u32, x: u32, y: u32, k: u32) -> u32 {
    let l = locate(psm, bp, bw, x, y);
    return (atomicLoad(&vram[l.word * SCALE * SCALE + k]) >> l.shift) & l.mask;
}

fn read_pixel(psm: u32, bp: u32, bw: u32, x: u32, y: u32) -> u32 {
    return read_sample(psm, bp, bw, x, y, 0u);
}

fn store(l: Loc, k: u32, value: u32) {
    let w = l.word * SCALE * SCALE + k;
    if (l.mask == 0xFFFFFFFFu) {
        atomicStore(&vram[w], value);
        return;
    }
    atomicAnd(&vram[w], ~(l.mask << l.shift));
    atomicOr(&vram[w], (value & l.mask) << l.shift);
}

fn write_sample(psm: u32, bp: u32, bw: u32, x: u32, y: u32, k: u32, value: u32) {
    store(locate(psm, bp, bw, x, y), k, value);
}

fn write_pixel(psm: u32, bp: u32, bw: u32, x: u32, y: u32, value: u32) {
    let l = locate(psm, bp, bw, x, y);
    for (var k = 0u; k < SCALE * SCALE; k = k + 1u) {
        store(l, k, value);
    }
}

fn bits_at(offset: u32, bit: u32, count: u32) -> u32 {
    let w = offset + bit / 32u;
    let s = bit % 32u;
    var v = data[w] >> s;
    if (s + count > 32u) {
        v = v | (data[w + 1u] << (32u - s));
    }
    if (count == 32u) {
        return v;
    }
    return v & ((1u << count) - 1u);
}

fn cache_bits_at(offset: u32, bit: u32, count: u32) -> u32 {
    let w = offset + bit / 32u;
    let s = bit % 32u;
    var v = cache[w] >> s;
    if (s + count > 32u) {
        v = v | (cache[w + 1u] << (32u - s));
    }
    if (count == 32u) {
        return v;
    }
    return v & ((1u << count) - 1u);
}


@compute @workgroup_size(64)
fn upload(@builtin(global_invocation_id) gid: vec3<u32>) {
    let i = gid.x + gid.y * 64u * 1024u;
    if (i >= prm(2u)) {
        return;
    }
    let records = prm(0u);
    var lo = 0u;
    var hi = prm(1u);
    while (hi - lo > 1u) {
        let mid = (lo + hi) / 2u;
        if (data[records + mid * 12u + 11u] <= i) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    let r = records + lo * 12u;
    let k = i - data[r + 11u];
    let rrw = data[r + 5u];
    let p = data[r + 6u] + k;
    let x = (data[r + 3u] + p % rrw) & 0x7FFu;
    let y = (data[r + 4u] + p / rrw) & 0x7FFu;
    let bpp = data[r + 10u] & 0xFFu;
    var v = 0u;
    if ((data[r + 10u] & 0x80000000u) != 0u) {
        v = cache_bits_at(data[r + 8u], data[r + 9u] + k * bpp, bpp);
    } else {
        v = bits_at(data[r + 8u], data[r + 9u] + k * bpp, bpp);
    }
    write_pixel(data[r + 2u], data[r], data[r + 1u], x, y, v);
}

@compute @workgroup_size(64)
fn copy_read(@builtin(global_invocation_id) gid: vec3<u32>) {
    let i = gid.x + gid.y * 64u * 1024u;
    let w = prm(5u);
    let n = select(SCALE * SCALE, 1u, prm(8u) != 0u);
    if (i >= w * prm(6u) * n) {
        return;
    }
    let pixel = i / n;
    let x = (prm(3u) + pixel % w) & 0x7FFu;
    let y = (prm(4u) + pixel / w) & 0x7FFu;
    scratch[i] = read_sample(prm(2u), prm(0u), prm(1u), x, y, i % n);
}

@compute @workgroup_size(64)
fn copy_write(@builtin(global_invocation_id) gid: vec3<u32>) {
    let i = gid.x + gid.y * 64u * 1024u;
    let w = prm(5u);
    let h = prm(6u);
    let uniform = prm(8u) != 0u;
    let n = select(SCALE * SCALE, 1u, uniform);
    if (i >= w * h * n) {
        return;
    }
    let dir = prm(7u);
    let k = i % n;
    let x = (i / n) % w;
    let y = (i / n) / w;
    var sx = x;
    var sy = y;
    if ((dir & 1u) != 0u) {
        sx = w - 1u - x;
    }
    if ((dir & 2u) != 0u) {
        sy = h - 1u - y;
    }
    let value = scratch[(sy * w + sx) * n + k];
    let dx = (prm(3u) + x) & 0x7ffu;
    let dy = (prm(4u) + y) & 0x7ffu;
    if (uniform) {
        write_pixel(prm(2u), prm(0u), prm(1u), dx, dy, value);
    } else {
        write_sample(prm(2u), prm(0u), prm(1u), dx, dy, k, value);
    }
}

@compute @workgroup_size(256)
fn load_clut(@builtin(local_invocation_index) k: u32) {
    let count = prm(1u);
    for (var n = 0u; n < count; n = n + 1u) {
        let r = prm(0u) + n * 12u;
        let src = data[r] * CLUT_ENTRIES;
        let dst = data[r + 1u] * CLUT_ENTRIES;
        clut[dst + k] = clut[src + k];
        clut[dst + k + 256u] = clut[src + k + 256u];
        storageBarrier();
        let cbp = data[r + 2u];
        let cpsm = data[r + 3u];
        let csm = data[r + 4u];
        let csa = data[r + 5u];
        let eight = data[r + 6u] != 0u;
        var entries = 16u;
        if (eight) {
            entries = 256u;
        }
        if (k < entries) {
            if (csm != 0u) {
                clut[dst + ((csa * 16u + k) & 511u)] = read_pixel(cpsm, cbp, data[r + 7u], data[r + 8u] * 16u + k, data[r + 9u]);
            } else {
                var x = k & 7u;
                var y = k >> 3u;
                var slot = ((csa & 15u) * 16u + k) & 255u;
                if (eight) {
                    let j = (k & ~0x18u) | ((k & 0x08u) << 1u) | ((k & 0x10u) >> 1u);
                    x = j & 15u;
                    y = j >> 4u;
                    slot = k;
                }
                clut[dst + slot] = read_pixel(cpsm, cbp, 1u, x, y);
            }
        }
        storageBarrier();
    }
}

@compute @workgroup_size(8, 8)
fn display(@builtin(global_invocation_id) gid: vec3<u32>) {
    let w = prm(5u) * SCALE;
    let h = prm(6u) * SCALE;
    if (gid.x >= w || gid.y >= h) {
        return;
    }
    let psm = prm(2u);
    var sy = gid.y;
    if (prm(7u) != 0u) {
        sy = gid.y / 2u;
    }
    var c = read_sample(psm, prm(0u), prm(1u), prm(3u) + gid.x / SCALE, prm(4u) + sy / SCALE, (sy % SCALE) * SCALE + gid.x % SCALE);
    if (psm == PSMCT16 || psm == PSMCT16S) {
        c = ((c & 0x1Fu) << 3u) | ((c & 0x3E0u) << 6u) | ((c & 0x7C00u) << 9u);
    }
    scratch[prm(8u) + gid.y * w + gid.x] = c | 0xFF000000u;
}

struct Setup {
    flags: u32,
    fbp: u32,
    fbw: u32,
    fpsm: u32,
    fbmsk: u32,
    zbp: u32,
    zpsm: u32,
    modes: u32,
    aref: u32,
    fix: u32,
    scax0: i32,
    scax1: i32,
    scay0: i32,
    scay1: i32,
    tbp: u32,
    tbw: u32,
    tpsm: u32,
    tw: u32,
    th: u32,
    cpsm: u32,
    csa: u32,
    minu: u32,
    maxu: u32,
    minv: u32,
    maxv: u32,
    ta0: u32,
    ta1: u32,
    fogcol: u32,
    clut: u32,
    zmax: u32,
    dec: u32,
    native: u32,
    tf: Fmt,
    ff: Fmt,
    zf: Fmt,
}

const F_IIP: u32 = 1u;
const F_TME: u32 = 2u;
const F_FGE: u32 = 4u;
const F_ABE: u32 = 8u;
const F_FST: u32 = 16u;
const F_ZMSK: u32 = 32u;
const F_ATE: u32 = 64u;
const F_DATE: u32 = 128u;
const F_DATM: u32 = 256u;
const F_ZTE: u32 = 512u;
const F_PABE: u32 = 1024u;
const F_COLCLAMP: u32 = 2048u;
const F_FBA: u32 = 4096u;
const F_TCC: u32 = 8192u;
const F_BILINEAR: u32 = 16384u;
const F_AEM: u32 = 32768u;

fn load_setup(at: u32) -> Setup {
    var s: Setup;
    s.flags = data[at];
    s.fbp = data[at + 1u];
    s.fbw = data[at + 2u];
    s.fpsm = data[at + 3u];
    s.fbmsk = data[at + 4u];
    s.zbp = data[at + 5u];
    s.zpsm = data[at + 6u];
    s.modes = data[at + 7u];
    s.aref = data[at + 8u];
    s.fix = data[at + 9u];
    s.scax0 = i32(data[at + 10u] & 0xFFFFu);
    s.scax1 = i32(data[at + 10u] >> 16u);
    s.scay0 = i32(data[at + 11u] & 0xFFFFu);
    s.scay1 = i32(data[at + 11u] >> 16u);
    s.tbp = data[at + 12u];
    s.tbw = data[at + 13u];
    s.tpsm = data[at + 14u];
    s.tw = data[at + 15u] & 0xFFu;
    s.th = data[at + 15u] >> 8u;
    s.cpsm = data[at + 16u];
    s.csa = data[at + 17u];
    s.minu = data[at + 18u] & 0xFFFFu;
    s.maxu = data[at + 18u] >> 16u;
    s.minv = data[at + 19u] & 0xFFFFu;
    s.maxv = data[at + 19u] >> 16u;
    s.ta0 = data[at + 20u] & 0xFFu;
    s.ta1 = (data[at + 20u] >> 8u) & 0xFFu;
    s.fogcol = data[at + 21u];
    s.clut = data[at + 22u];
    s.zmax = data[at + 23u];
    s.dec = data[at + 24u];
    s.native = data[at + 25u];
    s.tf = fmt_of(s.tpsm, s.tbp, s.tbw);
    s.ff = fmt_of(s.fpsm, s.fbp, s.fbw);
    s.zf = fmt_of(s.zpsm, s.zbp, s.fbw);
    return s;
}

fn has(s: Setup, f: u32) -> bool {
    return (s.flags & f) != 0u;
}

fn mode(s: Setup, shift: u32, bits: u32) -> u32 {
    return (s.modes >> shift) & ((1u << bits) - 1u);
}

fn clamp255(v: i32) -> i32 {
    return clamp(v, 0, 255);
}

fn expand16(c: u32, s: Setup) -> u32 {
    let r = (c & 0x1Fu) << 3u;
    let g = ((c >> 5u) & 0x1Fu) << 3u;
    let b = ((c >> 10u) & 0x1Fu) << 3u;
    var a = s.ta0;
    if ((c & 0x8000u) != 0u) {
        a = s.ta1;
    } else if (has(s, F_AEM) && (c & 0x7FFFu) == 0u) {
        a = 0u;
    }
    return r | (g << 8u) | (b << 16u) | (a << 24u);
}

fn wrap_coord(v: i32, size: i32, m: u32, mn: u32, mx: u32) -> i32 {
    switch m {
        case 0u {
            return v & (size - 1);
        }
        case 1u {
            return clamp(v, 0, size - 1);
        }
        case 2u {
            return clamp(v, i32(mn), i32(mx));
        }
        default {
            return i32((u32(v) & mn) | mx);
        }
    }
}

fn texel_x(s: Setup, xi: i32) -> u32 {
    return u32(wrap_coord(xi, 1 << s.tw, mode(s, 24u, 2u), s.minu, s.maxu));
}

fn texel_y(s: Setup, yi: i32) -> u32 {
    return u32(wrap_coord(yi, 1 << s.th, mode(s, 26u, 2u), s.minv, s.maxv));
}

var<private> snapshot_lo: u32 = 0u;
var<private> snapshot_hi: u32 = 0u;
var<private> snapshot_stride: u32 = 1u;
var<private> snapshot_run: u32 = 1u;
var<private> snapshot_samples: u32 = 1u;

fn load_texel(l: Loc, k: u32) -> u32 {
    if (l.word >= snapshot_lo && l.word < snapshot_hi && (l.word - snapshot_lo) % snapshot_stride < snapshot_run) {
        let sample = select(k, 0u, snapshot_samples == 1u);
        return (scratch[(l.word - snapshot_lo) * snapshot_samples + sample] >> l.shift) & l.mask;
    }
    return load_at(l, k);
}

fn fetch(s: Setup, xi: i32, yi: i32, k: u32) -> u32 {
    let x = texel_x(s, xi);
    let y = texel_y(s, yi);
    return fetch_wrapped(s, x, y, k);
}

fn fetch_wrapped(s: Setup, x: u32, y: u32, k: u32) -> u32 {
    if (s.dec != 0xFFFFFFFFu) {
        return decoded[s.dec + (y << s.tw) + x];
    }
    return convert(s, load_texel(addr(s.tf, x, y), k));
}

fn convert(s: Setup, raw: u32) -> u32 {
    switch s.tpsm {
        case 0x00u, 0x30u {
            return raw;
        }
        case 0x01u, 0x31u {
            var a = s.ta0;
            if (has(s, F_AEM) && (raw & 0xFFFFFFu) == 0u) {
                a = 0u;
            }
            return (raw & 0xFFFFFFu) | (a << 24u);
        }
        case 0x02u, 0x0Au, 0x32u, 0x3Au {
            return expand16(raw, s);
        }
        case 0x13u, 0x1Bu {
            let e = clut[s.clut * CLUT_ENTRIES + (raw & 255u)];
            if (s.cpsm == PSMCT32 || s.cpsm == PSMCT24) {
                return e;
            }
            return expand16(e, s);
        }
        case 0x14u, 0x24u, 0x2Cu {
            let e = clut[s.clut * CLUT_ENTRIES + (((s.csa & 15u) * 16u + (raw & 15u)) & 511u)];
            if (s.cpsm == PSMCT32 || s.cpsm == PSMCT24) {
                return e;
            }
            return expand16(e, s);
        }
        default {
            return raw;
        }
    }
}

fn native_wrap(v: i32, size: u32, mode: u32,
    mn: u32, mx: u32, scale: u32) -> u32 {
    switch mode {
        case 0u { return u32(v) & (size - 1u); }
        case 1u { return u32(clamp(v, 0, i32(size) - 1)); }
        case 2u { return u32(clamp(v, i32(mn * scale),
            i32((mx + 1u) * scale) - 1)); }
        default {
            return (u32(v) & (mn * scale + scale - 1u)) | (mx * scale);
        }
    }
}

fn native_fetch(s: Setup, xi: i32, yi: i32) -> u32 {
    let scale = s.native >> 16u;
    let atlas = s.native & 0xffffu;
    let x = native_wrap(xi, (1u << s.tw) * scale,
        mode(s, 24u, 2u), s.minu, s.maxu, scale);
    let y = native_wrap(yi, (1u << s.th) * scale,
        mode(s, 26u, 2u), s.minv, s.maxv, scale);
    return native_atlases[atlas * 1048576u + y * 1024u + x];
}

const UPSCALED_DECODE: u32 = 0x80000000u;

fn upscaled_fetch(s: Setup, xi: i32, yi: i32) -> u32 {
    let width = 2u << s.tw;
    let height = 2u << s.th;
    let x = native_wrap(xi, width, mode(s, 24u, 2u), s.minu, s.maxu, 2u);
    let y = native_wrap(yi, height, mode(s, 26u, 2u), s.minv, s.maxv, 2u);
    return decoded[(s.dec & ~UPSCALED_DECODE) + y * width + x];
}

fn sample(s: Setup, uin: f32, vin: f32, k: u32) -> u32 {
    if (s.native != 0xFFFFFFFFu) {
        let scale = f32(s.native >> 16u);
        let su = uin * scale;
        let sv = vin * scale;
        if (!has(s, F_BILINEAR)) {
            return native_fetch(s, i32(floor(su)), i32(floor(sv)));
        }
        let u = su - 0.5;
        let v = sv - 0.5;
        let x0 = i32(floor(u));
        let y0 = i32(floor(v));
        if (RASTER_BILINEAR_COORDS != 0u) {
            let ns = s.native >> 16u;
            let atlas = (s.native & 0xffffu) * 1048576u;
            let mx = mode(s, 24u, 2u);
            let my = mode(s, 26u, 2u);
            let width = (1u << s.tw) * ns;
            let height = (1u << s.th) * ns;
            let ax = native_wrap(x0, width, mx, s.minu, s.maxu, ns);
            let bx = native_wrap(x0 + 1, width, mx, s.minu, s.maxu, ns);
            let ay = atlas + native_wrap(y0, height, my, s.minv, s.maxv, ns) * 1024u;
            let by = atlas + native_wrap(y0 + 1, height, my, s.minv, s.maxv, ns) * 1024u;
            return blend4(native_atlases[ay + ax], native_atlases[ay + bx],
                native_atlases[by + ax], native_atlases[by + bx],
                u - f32(x0), v - f32(y0));
        }
        return blend4(native_fetch(s, x0, y0),
            native_fetch(s, x0 + 1, y0),
            native_fetch(s, x0, y0 + 1),
            native_fetch(s, x0 + 1, y0 + 1),
            u - f32(x0), v - f32(y0));
    }
    if (s.dec != 0xFFFFFFFFu && (s.dec & UPSCALED_DECODE) != 0u) {
        let su = uin * 2.0;
        let sv = vin * 2.0;
        if (!has(s, F_BILINEAR)) {
            return upscaled_fetch(s, i32(floor(su)), i32(floor(sv)));
        }
        let u = su - 0.5;
        let v = sv - 0.5;
        let x0 = i32(floor(u));
        let y0 = i32(floor(v));
        return blend4(upscaled_fetch(s, x0, y0), upscaled_fetch(s, x0 + 1, y0),
            upscaled_fetch(s, x0, y0 + 1), upscaled_fetch(s, x0 + 1, y0 + 1),
            u - f32(x0), v - f32(y0));
    }
    if (!has(s, F_BILINEAR)) {
        return fetch(s, i32(floor(uin)), i32(floor(vin)), k);
    }
    let u = uin - 0.5;
    let v = vin - 0.5;
    let x0 = i32(floor(u));
    let y0 = i32(floor(v));
    if (RASTER_BILINEAR_COORDS != 0u) {
        let ax = texel_x(s, x0);
        let bx = texel_x(s, x0 + 1);
        let ay = texel_y(s, y0);
        let by = texel_y(s, y0 + 1);
        return blend4(fetch_wrapped(s, ax, ay, k), fetch_wrapped(s, bx, ay, k),
            fetch_wrapped(s, ax, by, k), fetch_wrapped(s, bx, by, k),
            u - f32(x0), v - f32(y0));
    }
    return blend4(fetch(s, x0, y0, k), fetch(s, x0 + 1, y0, k), fetch(s, x0, y0 + 1, k), fetch(s, x0 + 1, y0 + 1, k), u - f32(x0), v - f32(y0));
}

fn blend4(c00: u32, c10: u32, c01: u32, c11: u32, fx: f32, fy: f32) -> u32 {
    var out = 0u;
    for (var ch = 0u; ch < 32u; ch = ch + 8u) {
        let a = f32((c00 >> ch) & 0xFFu);
        let b = f32((c10 >> ch) & 0xFFu);
        let c = f32((c01 >> ch) & 0xFFu);
        let d = f32((c11 >> ch) & 0xFFu);
        let top = a + (b - a) * fx;
        let bottom = c + (d - c) * fx;
        out = out | (u32(clamp(top + (bottom - top) * fy + 0.5, 0.0, 255.0)) << ch);
    }
    return out;
}

// Mutable per-invocation destination values. The CPU only enables this
// path after proving full-word ownership and absence of texture aliases.
var<private> resident_active: bool = false;
var<private> resident_frame_loaded: bool = false;
var<private> resident_frame_dirty: bool = false;
var<private> resident_frame_value: u32;
var<private> resident_frame_address: Loc;
var<private> resident_depth_loaded: bool = false;
var<private> resident_depth_dirty: bool = false;
var<private> resident_depth_value: u32;
var<private> resident_depth_address: Loc;

fn resident_read_frame(l: Loc, k: u32) -> u32 {
    if (!resident_frame_loaded) {
        resident_frame_value = load_at(l, k);
        resident_frame_loaded = true;
    }
    return resident_frame_value;
}

fn read_frame(s: Setup, l: Loc, k: u32) -> u32 {
    if (RASTER_RESIDENT != 0u && resident_active) {
        return resident_read_frame(l, k);
    }
    let raw = load_at(l, k);
    switch s.fpsm {
        case 0x01u {
            return raw | 0x80000000u;
        }
        case 0x02u, 0x0Au {
            var a = 0u;
            if ((raw & 0x8000u) != 0u) {
                a = 0x80000000u;
            }
            return ((raw & 0x1Fu) << 3u) | (((raw >> 5u) & 0x1Fu) << 11u) | (((raw >> 10u) & 0x1Fu) << 19u) | a;
        }
        default {
            return raw;
        }
    }
}

fn pack16(v: u32) -> u32 {
    var a = 0u;
    if ((v & 0x80000000u) != 0u) {
        a = 0x8000u;
    }
    return ((v >> 3u) & 0x1Fu) | (((v >> 11u) & 0x1Fu) << 5u) | (((v >> 19u) & 0x1Fu) << 10u) | a;
}

fn write_frame(s: Setup, l: Loc, k: u32, c: u32, mask: u32) {
    if (RASTER_RESIDENT != 0u && resident_active) {
        var value = c;
        if (mask != 0u) {
            value = (c & ~mask) | (resident_read_frame(l, k) & mask);
        }
        resident_frame_value = value;
        resident_frame_loaded = true;
        resident_frame_dirty = true;
        resident_frame_address = l;
        return;
    }
    switch s.fpsm {
        case 0x02u, 0x0Au {
            let old = load_at(l, k);
            var m16 = pack16(mask);
            if ((mask & 0x80000000u) != 0u) {
                m16 = m16 | 0x8000u;
            }
            store(l, k, (pack16(c) & ~m16) | (old & m16));
        }
        case 0x01u {
            let l32 = Loc(l.word, 0u, 0xFFFFFFFFu);
            let old = load_at(l32, k);
            let m = mask | 0xFF000000u;
            store(l32, k, (c & ~m) | (old & m));
        }
        default {
            var v = c;
            if (mask != 0u) {
                let old = load_at(l, k);
                v = (c & ~mask) | (old & mask);
            }
            store(l, k, v);
        }
    }
}

struct Attr {
    r: f32,
    g: f32,
    b: f32,
    a: f32,
    s: f32,
    t: f32,
    q: f32,
    f: f32,
    z: u32,
}

// Read each destination/depth value at most once. Attribute interpolation
// is pure, so moving it after the existing rejection tests cannot change
// their order or the values used by subsequent blending and stores.
struct PlotState {
    accepted: bool,
    z: u32,
    fl: Loc,
    zl: Loc,
    dst: u32,
    have_dst: bool,
    zte: bool,
}

// Per-invocation, read-only address cache. Never cache mutable VRAM
// contents; each primitive still observes all previous stores.
var<private> plot_frame_valid: bool = false;
var<private> plot_depth_valid: bool = false;
var<private> plot_frame_loc: Loc;
var<private> plot_depth_loc: Loc;

fn plot_frame_address(s: Setup, x: u32, y: u32) -> Loc {
    if (RASTER_PLOT_ADDRESS_CACHE == 0u) {
        return addr(s.ff, x, y);
    }
    if (!plot_frame_valid) {
        plot_frame_loc = addr(s.ff, x, y);
        plot_frame_valid = true;
    }
    return plot_frame_loc;
}

fn plot_depth_address(s: Setup, x: u32, y: u32) -> Loc {
    if (RASTER_PLOT_ADDRESS_CACHE == 0u) {
        return addr(s.zf, x, y);
    }
    if (!plot_depth_valid) {
        plot_depth_loc = addr(s.zf, x, y);
        plot_depth_valid = true;
    }
    return plot_depth_loc;
}

fn plot_read_depth(l: Loc, k: u32) -> u32 {
    if (RASTER_RESIDENT != 0u && resident_active) {
        if (!resident_depth_loaded) {
            resident_depth_value = load_at(l, k);
            resident_depth_loaded = true;
        }
        return resident_depth_value;
    }
    return load_at(l, k);
}

fn plot_write_depth(l: Loc, k: u32, z: u32) {
    if (RASTER_RESIDENT != 0u && resident_active) {
        resident_depth_value = z;
        resident_depth_loaded = true;
        resident_depth_dirty = true;
        resident_depth_address = l;
    } else {
        store(l, k, z);
    }
}

fn prepare_plot(s: Setup, x: i32, y: i32, k: u32, depth: u32) -> PlotState {
    var result: PlotState;
    if (x < s.scax0 || x > s.scax1 || y < s.scay0 || y > s.scay1) {
        return result;
    }
    let scanmsk = mode(s, 28u, 2u);
    if (scanmsk == 2u && (y & 1) == 0) {
        return result;
    }
    if (scanmsk == 3u && (y & 1) != 0) {
        return result;
    }
    let ux = u32(x);
    let uy = u32(y);
    let z = min(depth, s.zmax);
    let fl = plot_frame_address(s, ux, uy);
    var zl = Loc(0u, 0u, 0u);

    var dst = 0u;
    var have_dst = false;
    if (has(s, F_DATE)) {
        dst = read_frame(s, fl, k);
        have_dst = true;
        if (((dst & 0x80000000u) != 0u) != has(s, F_DATM)) {
            return result;
        }
    }

    let zte = has(s, F_ZTE);
    if (zte) {
        let ztst = mode(s, 8u, 2u);
        if (ztst == 0u) {
            return result;
        }
        zl = plot_depth_address(s, ux, uy);
        if (ztst != 1u) {
            let old = plot_read_depth(zl, k) & s.zmax;
            if ((ztst == 2u && z < old) || (ztst == 3u && z <= old)) {
                return result;
            }
        }
    }

    return PlotState(true, z, fl, zl, dst, have_dst, zte);
}

fn plot_prepared(s: Setup, k: u32, at: Attr, prepared: PlotState) {
    let z = prepared.z;
    let fl = prepared.fl;
    let zl = prepared.zl;
    var dst = prepared.dst;
    let have_dst = prepared.have_dst;
    let zte = prepared.zte;
    var r = i32(at.r);
    var g = i32(at.g);
    var b = i32(at.b);
    var a = i32(at.a);
    if (has(s, F_TME)) {
        var u: f32;
        var v: f32;
        if (has(s, F_FST)) {
            u = at.s / 16.0;
            v = at.t / 16.0;
        } else {
            var q = at.q;
            if (q == 0.0) {
                q = 1.0;
            }
            u = at.s / q * f32(1u << s.tw);
            v = at.t / q * f32(1u << s.th);
        }
        let t = sample(s, u, v, k);
        let tr = i32(t & 0xFFu);
        let tg = i32((t >> 8u) & 0xFFu);
        let tb = i32((t >> 16u) & 0xFFu);
        let ta = i32(t >> 24u);
        let tcc = has(s, F_TCC);
        switch mode(s, 20u, 2u) {
            case 0u {
                r = clamp255((tr * r) >> 7u);
                g = clamp255((tg * g) >> 7u);
                b = clamp255((tb * b) >> 7u);
                if (tcc) {
                    a = clamp255((ta * a) >> 7u);
                }
            }
            case 1u {
                r = tr;
                g = tg;
                b = tb;
                if (tcc) {
                    a = ta;
                }
            }
            case 2u {
                r = clamp255(((tr * r) >> 7u) + a);
                g = clamp255(((tg * g) >> 7u) + a);
                b = clamp255(((tb * b) >> 7u) + a);
                if (tcc) {
                    a = clamp255(ta + a);
                }
            }
            default {
                r = clamp255(((tr * r) >> 7u) + a);
                g = clamp255(((tg * g) >> 7u) + a);
                b = clamp255(((tb * b) >> 7u) + a);
                if (tcc) {
                    a = ta;
                }
            }
        }
    }
    if (has(s, F_FGE)) {
        let f = i32(at.f);
        let fr = i32(s.fogcol & 0xFFu);
        let fg = i32((s.fogcol >> 8u) & 0xFFu);
        let fb = i32((s.fogcol >> 16u) & 0xFFu);
        r = (f * r + (255 - f) * fr) >> 8u;
        g = (f * g + (255 - f) * fg) >> 8u;
        b = (f * b + (255 - f) * fb) >> 8u;
    }

    var write_fb = true;
    var write_z = !has(s, F_ZMSK);
    var write_alpha = true;
    if (has(s, F_ATE)) {
        let av = u32(a);
        var ok = false;
        switch mode(s, 0u, 3u) {
            case 0u {
                ok = false;
            }
            case 1u {
                ok = true;
            }
            case 2u {
                ok = av < s.aref;
            }
            case 3u {
                ok = av <= s.aref;
            }
            case 4u {
                ok = av == s.aref;
            }
            case 5u {
                ok = av >= s.aref;
            }
            case 6u {
                ok = av > s.aref;
            }
            default {
                ok = av != s.aref;
            }
        }
        if (!ok) {
            switch mode(s, 4u, 2u) {
                case 0u {
                    return;
                }
                case 1u {
                    write_z = false;
                }
                case 2u {
                    write_fb = false;
                }
                default {
                    write_z = false;
                    write_alpha = false;
                }
            }
        }
    }

    if (write_fb) {
        let colclamp = has(s, F_COLCLAMP);
        if (has(s, F_ABE) && (!has(s, F_PABE) || (a & 0x80) != 0)) {
            if (!have_dst) {
                dst = read_frame(s, fl, k);
            }
            let cd = vec3<i32>(i32(dst & 0xFFu), i32((dst >> 8u) & 0xFFu), i32((dst >> 16u) & 0xFFu));
            let cs = vec3<i32>(r, g, b);
            let ad = i32(dst >> 24u);
            let ba = mode(s, 12u, 2u);
            let bb = mode(s, 14u, 2u);
            let bc = mode(s, 16u, 2u);
            let bd = mode(s, 18u, 2u);
            var cc = i32(s.fix);
            if (bc == 0u) {
                cc = a;
            } else if (bc == 1u) {
                cc = ad;
            }
            var av = vec3<i32>(0);
            var bv = vec3<i32>(0);
            var dv = vec3<i32>(0);
            if (ba == 0u) {
                av = cs;
            } else if (ba == 1u) {
                av = cd;
            }
            if (bb == 0u) {
                bv = cs;
            } else if (bb == 1u) {
                bv = cd;
            }
            if (bd == 0u) {
                dv = cs;
            } else if (bd == 1u) {
                dv = cd;
            }
            var o = (((av - bv) * cc) >> vec3<u32>(7u)) + dv;
            if (colclamp) {
                o = clamp(o, vec3<i32>(0), vec3<i32>(255));
            } else {
                o = o & vec3<i32>(0xFF);
            }
            r = o.x;
            g = o.y;
            b = o.z;
        } else if (!colclamp) {
            r = r & 0xFF;
            g = g & 0xFF;
            b = b & 0xFF;
        }
        var out_a = u32(a & 0xFF);
        if (has(s, F_FBA)) {
            out_a = out_a | 0x80u;
        }
        var mask = s.fbmsk;
        if (!write_alpha) {
            mask = mask | 0xFF000000u;
        }
        write_frame(s, fl, k, u32(r) | (u32(g) << 8u) | (u32(b) << 16u) | (out_a << 24u), mask);
    }
    if (write_z && zte) {
        plot_write_depth(zl, k, z);
    }
}


const PRIM_WORDS: u32 = 28u;
const SETUP_WORDS: u32 = 26u;

fn fat(i: u32) -> f32 {
    return bitcast<f32>(data[i]);
}

fn vertex_attr(p: u32, n: u32) -> vec4<f32> {
    let c = data[p + 12u + n];
    return vec4<f32>(f32(c & 0xFFu), f32((c >> 8u) & 0xFFu), f32((c >> 16u) & 0xFFu), f32(c >> 24u));
}

fn vertex_tex(p: u32, n: u32) -> vec4<f32> {
    return vec4<f32>(fat(p + 15u + n * 3u), fat(p + 16u + n * 3u), fat(p + 17u + n * 3u), f32((data[p + 11u] >> (n * 8u)) & 0xFFu));
}

fn z_at(p: u32, d: f32) -> u32 {
    let z0 = data[p + 24u];
    let step = floor(d);
    if (step >= 0.0) {
        return z0 + u32(min(step, f32(0xFFFFFFFFu - z0)));
    }
    return z0 - u32(min(-step, f32(z0)));
}

fn edge_in(w: f32, inclusive: u32) -> bool {
    return w > 0.0 || (w == 0.0 && inclusive != 0u);
}

// Convert the magnitude of a signed 33-bit depth difference to IEEE
// binary32 with round-to-nearest-even. Avoid i32 overflow and dependence
// on the implementation's integer-to-float rounding.
fn triangle_depth_delta(a: u32, b: u32) -> u32 {
    let negative = a < b;
    var magnitude = max(a, b) - min(a, b);
    if (magnitude == 0u) {
        return 0u;
    }
    var exponent = 31u - countLeadingZeros(magnitude);
    var significand = 0u;
    if (exponent <= 23u) {
        significand = magnitude << (23u - exponent);
    } else {
        let shift = exponent - 23u;
        significand = magnitude >> shift;
        let remainder = magnitude & ((1u << shift) - 1u);
        let halfway = 1u << (shift - 1u);
        if (remainder > halfway || (remainder == halfway && (significand & 1u) != 0u)) {
            significand = significand + 1u;
        }
        if (significand == 0x1000000u) {
            exponent = exponent + 1u;
            significand = significand >> 1u;
        }
    }
    return select(0u, 0x80000000u, negative) |
        ((exponent + 127u) << 23u) | (significand & 0x7fffffu);
}

fn triangle_inclusive(ax: f32, ay: f32, bx: f32, by: f32, positive: bool) -> bool {
    // Vertex coordinates are exact 12.4 fixed point values in f32.
    return select(ay < by || (ay == by && bx < ax),
        ay > by || (ay == by && bx > ax), positive);
}

fn write_triangle_edge(dst: u32, a: vec2<i32>, b: vec2<i32>, sign: i32) {
    decoded[dst] = bitcast<u32>((a.y - b.y) * sign);
    decoded[dst + 1u] = bitcast<u32>((b.x - a.x) * sign);
    decoded[dst + 2u] = bitcast<u32>((a.x * b.y - b.x * a.y) * sign);
}

@compute @workgroup_size(64)
fn triangle_setup(@builtin(global_invocation_id) gid: vec3<u32>) {
    let index = gid.x + gid.y * 65536u;
    if (index >= prm(1u)) {
        return;
    }
    let p = prm(0u) + index * PRIM_WORDS;
    let flags = data[p + 27u];
    if (data[p + 1u] != 0u || (flags & 0x80000000u) == 0u) {
        return;
    }
    let positive = (flags & 1u) != 0u;
    let x0 = fat(p + 4u); let y0 = fat(p + 5u);
    let x1 = fat(p + 6u); let y1 = fat(p + 7u);
    let x2 = fat(p + 8u); let y2 = fat(p + 9u);
    let dst = prm(2u) + index * prm(3u);
    decoded[dst] = select(0u, 1u, triangle_inclusive(x1, y1, x2, y2, positive)) |
        select(0u, 2u, triangle_inclusive(x2, y2, x0, y0, positive)) |
        select(0u, 4u, triangle_inclusive(x0, y0, x1, y1, positive));
    decoded[dst + 1u] = triangle_depth_delta(data[p + 25u], data[p + 24u]);
    decoded[dst + 2u] = triangle_depth_delta(data[p + 26u], data[p + 24u]);
    if (prm(3u) == 13u) {
        // 12.4 coordinates in [0,1023] have exact integer representations.
        // Other coordinates retain conservative bounding-box binning.
        let a = vec2<f32>(x0, y0);
        let b = vec2<f32>(x1, y1);
        let c = vec2<f32>(x2, y2);
        let low = min(min(a, b), c);
        let high = max(max(a, b), c);
        let valid = all(low >= vec2<f32>(0.0)) && all(high <= vec2<f32>(1023.0));
        decoded[dst + 3u] = select(0u, 1u, valid);
        if (valid) {
            let fa = vec2<i32>(a * 16.0);
            let fb = vec2<i32>(b * 16.0);
            let fc = vec2<i32>(c * 16.0);
            let sign = select(-1, 1, positive);
            write_triangle_edge(dst + 4u, fb, fc, sign);
            write_triangle_edge(dst + 7u, fc, fa, sign);
            write_triangle_edge(dst + 10u, fa, fb, sign);
        }
    }
}

fn shade_at(p: u32, s: Setup, x: i32, y: i32, k: u32, px: f32, py: f32) {
    let kind = data[p + 1u];
    var at: Attr;
    var prepared: PlotState;
    switch kind {
        case 0u {
            let x0 = fat(p + 4u);
            let y0 = fat(p + 5u);
            let x1 = fat(p + 6u);
            let y1 = fat(p + 7u);
            let x2 = fat(p + 8u);
            let y2 = fat(p + 9u);
            let inv = fat(p + 10u);
            let w0 = ((x1 - px) * (y2 - py) - (x2 - px) * (y1 - py)) * inv;
            let w1 = ((x2 - px) * (y0 - py) - (x0 - px) * (y2 - py)) * inv;
            let c2 = ((x0 - px) * (y1 - py) - (x1 - px) * (y0 - py)) * inv;
            var inclusive = data[p + 27u];
            var dz1 = fat(p + 25u);
            var dz2 = fat(p + 26u);
            if (prm(15u) != 0u && (inclusive & 0x80000000u) != 0u) {
                let aux = prm(15u) + ((p - prm(1u)) / PRIM_WORDS) * prm(16u);
                inclusive = decoded[aux];
                dz1 = bitcast<f32>(decoded[aux + 1u]);
                dz2 = bitcast<f32>(decoded[aux + 2u]);
            }
            if (!edge_in(w0, inclusive & 1u) || !edge_in(w1, inclusive & 2u) || !edge_in(c2, inclusive & 4u)) {
                return;
            }
            let w2 = 1.0 - w0 - w1;
            let depth = z_at(p, dz1 * w1 + dz2 * w2);
            if (RASTER_EARLY_DEPTH != 0u) {
                prepared = prepare_plot(s, x, y, k, depth);
                if (!prepared.accepted) {
                    return;
                }
            }
            let c = vertex_attr(p, 0u) * w0 + vertex_attr(p, 1u) * w1 + vertex_attr(p, 2u) * w2;
            let t = vertex_tex(p, 0u) * w0 + vertex_tex(p, 1u) * w1 + vertex_tex(p, 2u) * w2;
            at = Attr(c.x, c.y, c.z, c.w, t.x, t.y, t.z, t.w, depth);
        }
        case 1u {
            let x0 = fat(p + 4u);
            let y0 = fat(p + 5u);
            let dx = fat(p + 6u);
            let dy = fat(p + 7u);
            let a = vertex_tex(p, 0u);
            let b = vertex_tex(p, 1u);
            var du = b.x - a.x;
            var dv = b.y - a.y;
            if (has(s, F_FST)) {
                du = du / 16.0;
                dv = dv / 16.0;
            } else {
                var q = b.z;
                if (q == 0.0) {
                    q = 1.0;
                }
                du = du / q * f32(1u << s.tw);
                dv = dv / q * f32(1u << s.th);
            }
            var ux = px;
            var uy = py;
            let direct = s.tpsm == 0x00u || s.tpsm == 0x01u || s.tpsm == 0x02u || s.tpsm == 0x0Au || s.tpsm >= 0x30u;
            let point = has(s, F_TME) && (!has(s, F_BILINEAR) || direct);
            if (point && abs(du) >= abs(dx) * 0.999) {
                ux = f32(x);
            }
            if (point && abs(dv) >= abs(dy) * 0.999) {
                uy = f32(y);
            }
            // Coverage and interpolation must use the same sample position.
            // Preserve whole-pixel coverage for untextured sprites and
            // for the axes explicitly snapped above (e.g. framebuffer copies).
            let cx = select(f32(x), ux, has(s, F_TME));
            let cy = select(f32(y), uy, has(s, F_TME));
            if (SCALE > 1u && (cx < min(x0, x0 + dx) || cx >= max(x0, x0 + dx) || cy < min(y0, y0 + dy) || cy >= max(y0, y0 + dy))) {
                return;
            }
            var tx = 0.0;
            var ty = 0.0;
            if (dx != 0.0) {
                tx = (ux - x0) / dx;
            }
            if (dy != 0.0) {
                ty = (uy - y0) / dy;
            }
            let c = vertex_attr(p, 1u);
            at = Attr(c.x, c.y, c.z, c.w, a.x + (b.x - a.x) * tx, a.y + (b.y - a.y) * ty, b.z, b.w, data[p + 24u]);
        }
        case 2u {
            let x0 = fat(p + 4u);
            let y0 = fat(p + 5u);
            let x1 = fat(p + 6u);
            let y1 = fat(p + 7u);
            let steps = i32(data[p + 8u]);
            let count = max(steps, 1);
            var guess = 0;
            if (abs(x1 - x0) >= abs(y1 - y0)) {
                if (x1 != x0) {
                    guess = i32(round((px - x0) / (x1 - x0) * f32(steps)));
                }
            } else {
                guess = i32(round((py - y0) / (y1 - y0) * f32(steps)));
            }
            var hit = -1;
            for (var k = guess - 1; k <= guess + 1; k = k + 1) {
                if (k < 0 || k >= count || hit >= 0) {
                    continue;
                }
                var t = 0.0;
                if (steps != 0) {
                    t = f32(k) / f32(steps);
                }
                if (i32(round(x0 + (x1 - x0) * t)) == x && i32(round(y0 + (y1 - y0) * t)) == y) {
                    hit = k;
                }
            }
            if (hit < 0) {
                return;
            }
            var t = 0.0;
            if (steps != 0) {
                t = f32(hit) / f32(steps);
            }
            let c = vertex_attr(p, 0u) * (1.0 - t) + vertex_attr(p, 1u) * t;
            let tex = vertex_tex(p, 0u) * (1.0 - t) + vertex_tex(p, 1u) * t;
            at = Attr(c.x, c.y, c.z, c.w, tex.x, tex.y, tex.z, tex.w, z_at(p, fat(p + 25u) * t));
        }
        default {
            if (x != i32(data[p + 4u]) || y != i32(data[p + 5u])) {
                return;
            }
            let c = vertex_attr(p, 0u);
            let t = vertex_tex(p, 0u);
            at = Attr(c.x, c.y, c.z, c.w, t.x, t.y, t.z, t.w, data[p + 24u]);
        }
    }
    // All primitive kinds share one shading/store call site. Triangles
    // may have already performed the identical destination/depth tests.
    if (RASTER_EARLY_DEPTH == 0u || kind != 0u) {
        prepared = prepare_plot(s, x, y, k, at.z);
    }
    if (prepared.accepted) {
        plot_prepared(s, k, at, prepared);
    }
}

fn decode_source(s: Setup, xi: i32, yi: i32) -> u32 {
    return convert(s, load_at(addr(s.tf, texel_x(s, xi), texel_y(s, yi)), 0u));
}

@compute @workgroup_size(64)
fn decode(@builtin(global_invocation_id) gid: vec3<u32>) {
    let i = gid.x + gid.y * 64u * 1024u;
    if (i >= prm(2u)) {
        return;
    }
    let s = load_setup(prm(0u));
    let x = i & ((1u << s.tw) - 1u);
    let y = i >> s.tw;
    let center = convert(s, load_at(addr(s.tf, x, y), 0u));
    if ((s.dec & UPSCALED_DECODE) == 0u) {
        decoded[prm(1u) + i] = center;
        return;
    }
    // Scale2x edge reconstruction after GS format/CLUT/alpha decoding.
    // Compare complete RGBA values and select whole texels, so nearest
    // sampling introduces no interpolated alpha or palette colours.
    let north = decode_source(s, i32(x), i32(y) - 1);
    let west = decode_source(s, i32(x) - 1, i32(y));
    let east = decode_source(s, i32(x) + 1, i32(y));
    let south = decode_source(s, i32(x), i32(y) + 1);
    let edge = north != south && west != east;
    let width = 2u << s.tw;
    let out = prm(1u) + (y * 2u) * width + x * 2u;
    decoded[out] = select(center, west, edge && west == north);
    decoded[out + 1u] = select(center, east, edge && north == east);
    decoded[out + width] = select(center, west, edge && west == south);
    decoded[out + width + 1u] = select(center, east, edge && south == east);
}

@compute @workgroup_size(64)
fn snapshot(@builtin(global_invocation_id) gid: vec3<u32>) {
    let i = gid.x + gid.y * 64u * 1024u;
    if (i >= prm(1u)) {
        return;
    }
    let n = select(SCALE * SCALE, 1u, prm(4u) != 0u);
    let run = prm(3u) * n;
    let at = (i / run) * prm(2u) * n + i % run;
    let source = (prm(0u) + at / n) * SCALE * SCALE + at % n;
    scratch[at] = atomicLoad(&vram[source]);
}

@compute @workgroup_size(64)
fn resolve(@builtin(global_invocation_id) gid: vec3<u32>) {
    let relative = gid.x + gid.y * 64u * 1024u;
    let i = prm(0u) + relative;
    if (relative >= prm(1u) || i >= 1048576u) {
        return;
    }
    scratch[i] = atomicLoad(&vram[i * SCALE * SCALE]);
}

fn outside_primitive(p: u32, x: i32, y: i32) -> bool {
    let lo = data[p + 2u];
    let hi = data[p + 3u];
    return x < i32(lo & 0xFFFFu) || y < i32(lo >> 16u) || x > i32(hi & 0xFFFFu) || y > i32(hi >> 16u);
}

// Shared by coarse and fine binning. Reject only if an entire tile is
// strictly outside an oriented edge, with a guard band of 1024 fixed
// cross-product units. The bounds ensure signed 32-bit evaluation fits:
// coefficients <=16368, sample coordinates <=32752, constant <=267912704.
// The guard exceeds binary32 product/subtraction rounding error in the
// original raster edge expression; near-edge samples remain raster work.
fn triangle_tile_possible(p: u32, primitive: u32, x0: u32, y0: u32, x1: u32, y1: u32) -> bool {
    if (prm(12u) == 0u || data[p + 1u] != 0u ||
        (data[p + 27u] & 0x80000000u) == 0u || x1 > 2047u || y1 > 2047u) {
        return true;
    }
    let aux = prm(12u) + primitive * 13u;
    if (decoded[aux + 3u] == 0u) {
        return true;
    }
    for (var edge = 0u; edge < 3u; edge = edge + 1u) {
        let at = aux + 4u + edge * 3u;
        let a = bitcast<i32>(decoded[at]);
        let b = bitcast<i32>(decoded[at + 1u]);
        let c = bitcast<i32>(decoded[at + 2u]);
        let x = i32(select(x0, x1, a >= 0)) * 16;
        let y = i32(select(y0, y1, b >= 0)) * 16;
        if (a * x + b * y + c < -1024) {
            return false;
        }
    }
    return true;
}

fn coarse_primitive_possible(wid: vec3<u32>, lane: u32) -> bool {
    let primitive = wid.y * 64u + lane;
    let x0 = (prm(2u) + (wid.x % prm(10u)) * 4u) * prm(6u);
    let y0 = (prm(3u) + (wid.x / prm(10u)) * 4u) * prm(6u);
    let x1 = x0 + prm(6u) * 4u - 1u;
    let y1 = y0 + prm(6u) * 4u - 1u;
    if (primitive < prm(1u)) {
        let p = prm(0u) + primitive * PRIM_WORDS;
        let lo = data[p + 2u];
        let hi = data[p + 3u];
        if ((lo & 0xFFFFu) <= x1 && x0 <= (hi & 0xFFFFu) &&
            (lo >> 16u) <= y1 && y0 <= (hi >> 16u) &&
            triangle_tile_possible(p, primitive, x0, y0, x1, y1)) {
            return true;
        }
    }
    return false;
}

// A coarse 4x4 tile group tests one 64-primitive chunk at a time.
// Only a completely empty coarse group/chunk can reject fine work.
var<workgroup> coarse_hit: atomic<u32>;

@compute @workgroup_size(64)
fn coarse_bins(@builtin(workgroup_id) wid: vec3<u32>,
               @builtin(local_invocation_index) lane: u32) {
    if (lane == 0u) {
        atomicStore(&coarse_hit, 0u);
    }
    workgroupBarrier();
    if (coarse_primitive_possible(wid, lane)) {
        atomicOr(&coarse_hit, 1u);
    }
    workgroupBarrier();
    if (lane == 0u) {
        decoded[prm(9u) + wid.x * prm(11u) + wid.y] = atomicLoad(&coarse_hit);
    }
}

fn fine_primitive_hit(primitive: u32, x0: u32, y0: u32, x1: u32, y1: u32) -> u32 {
    if (primitive < prm(1u)) {
        let p = prm(0u) + primitive * PRIM_WORDS;
        let lo = data[p + 2u];
        let hi = data[p + 3u];
        if ((lo & 0xFFFFu) <= x1 && x0 <= (hi & 0xFFFFu) &&
            (lo >> 16u) <= y1 && y0 <= (hi >> 16u) &&
            triangle_tile_possible(p, primitive, x0, y0, x1, y1)) {
            return 1u;
        }
    }
    return 0u;
}

// One workgroup per candidate tile. Process primitive chunks in submission
// order and use a workgroup-local inclusive prefix sum for stable compaction.
// Every invocation reaches every barrier, including inactive tail lanes.
var<workgroup> bin_prefix: array<u32, 64>;
var<workgroup> bin_coarse_hit: u32;

@compute @workgroup_size(64)
fn bin_tiles(@builtin(workgroup_id) wid: vec3<u32>,
             @builtin(local_invocation_index) lane: u32) {
    let tile = wid.x;
    let tx = prm(2u) + tile % prm(4u);
    let ty = prm(3u) + tile / prm(4u);
    let tile_size = prm(6u);
    let x0 = tx * tile_size;
    let y0 = ty * tile_size;
    let x1 = x0 + tile_size - 1u;
    let y1 = y0 + tile_size - 1u;
    let base = prm(7u) + tile * prm(8u);
    var total = 0u;
    for (var chunk = 0u; chunk < prm(1u); chunk = chunk + 64u) {
        if (prm(9u) != 0u) {
            if (lane == 0u) {
                let coarse = (tile % prm(4u)) / 4u +
                    ((tile / prm(4u)) / 4u) * prm(10u);
                bin_coarse_hit = decoded[prm(9u) + coarse * prm(11u) + chunk / 64u];
            }
            if (workgroupUniformLoad(&bin_coarse_hit) == 0u) {
                continue;
            }
        }
        let primitive = chunk + lane;
        let hit = fine_primitive_hit(primitive, x0, y0, x1, y1);
        bin_prefix[lane] = hit;
        workgroupBarrier();
        for (var step = 1u; step < 64u; step = step * 2u) {
            var value = bin_prefix[lane];
            if (lane >= step) {
                value = value + bin_prefix[lane - step];
            }
            workgroupBarrier();
            bin_prefix[lane] = value;
            workgroupBarrier();
        }
        if (hit != 0u) {
            decoded[base + total + bin_prefix[lane]] = primitive;
        }
        total = total + bin_prefix[63u];
        workgroupBarrier();
    }
    if (lane == 0u) {
        decoded[base] = total;
    }
}

// Compact active tile IDs in deterministic row-major order. The bounded
// serial scan is an initial pilot (at most 1024 count loads), separate
// from primitive compaction. Indirect arguments are copied on GPU.
@compute @workgroup_size(1)
fn compact_tiles() {
    var count = 0u;
    for (var tile = 0u; tile < prm(2u); tile = tile + 1u) {
        if (decoded[prm(0u) + tile * prm(1u)] != 0u) {
            decoded[prm(3u) + count] = tile;
            count = count + 1u;
        }
    }
    let args = prm(4u);
    decoded[args] = count * prm(5u);
    decoded[args + 1u] = 1u;
    decoded[args + 2u] = 1u;
}

// Each lane owns a contiguous run of 16 tiles (1024 total). Scan the
// lane counts, then scatter in row-major order without atomic allocation.
var<workgroup> compact_prefix: array<u32, 64>;

@compute @workgroup_size(64)
fn compact_tiles_parallel(@builtin(local_invocation_index) lane: u32) {
    let begin = lane * 16u;
    let end = min(begin + 16u, prm(2u));
    var mask = 0u;
    for (var tile = begin; tile < end; tile = tile + 1u) {
        if (decoded[prm(0u) + tile * prm(1u)] != 0u) {
            mask = mask | (1u << (tile - begin));
        }
    }
    compact_prefix[lane] = countOneBits(mask);
    workgroupBarrier();
    for (var step = 1u; step < 64u; step = step * 2u) {
        var value = compact_prefix[lane];
        if (lane >= step) {
            value = value + compact_prefix[lane - step];
        }
        workgroupBarrier();
        compact_prefix[lane] = value;
        workgroupBarrier();
    }
    var out = compact_prefix[lane] - countOneBits(mask);
    for (var bit = 0u; bit < 16u; bit = bit + 1u) {
        if ((mask & (1u << bit)) != 0u) {
            decoded[prm(3u) + out] = begin + bit;
            out = out + 1u;
        }
    }
    if (lane == 0u) {
        let args = prm(4u);
        decoded[args] = compact_prefix[63u] * prm(5u);
        decoded[args + 1u] = 1u;
        decoded[args + 2u] = 1u;
    }
}

@compute @workgroup_size(RASTER_WORKGROUP, RASTER_WORKGROUP)
fn raster(@builtin(workgroup_id) wid: vec3<u32>, @builtin(local_invocation_id) lid: vec3<u32>) {
    let linear = wid.x + wid.y * 1024u;
    let subtiles = RASTER_TILE / RASTER_WORKGROUP;
    var index = linear / (subtiles * subtiles);
    let subtile = linear % (subtiles * subtiles);
    if (index >= prm(3u)) {
        return;
    }
    let gpu_bins = prm(9u) != 0u;
    if (prm(9u) == 2u) {
        index = decoded[prm(14u) + index];
    }
    let tile = prm(0u) + index * 2u;
    var origin = 0u;
    if (gpu_bins) {
        origin = (prm(10u) + index % prm(12u)) |
            ((prm(11u) + index / prm(12u)) << 16u);
    } else {
        origin = data[tile];
    }
    let sx = (origin & 0xFFFFu) * RASTER_TILE + (subtile % subtiles) * RASTER_WORKGROUP + lid.x;
    let sy = (origin >> 16u) * RASTER_TILE + (subtile / subtiles) * RASTER_WORKGROUP + lid.y;
    let x = i32(sx / SCALE);
    let y = i32(sy / SCALE);
    let k = (sy % SCALE) * SCALE + sx % SCALE;
    let px = f32(x) + f32(sx % SCALE) / f32(SCALE);
    let py = f32(y) + f32(sy % SCALE) / f32(SCALE);
    var first = 0u;
    var count = 0u;
    let lists = prm(4u);
    if (gpu_bins) {
        first = lists + index * prm(13u) + 1u;
        count = decoded[first - 1u];
    } else {
        first = data[tile + 1u];
        count = data[tile + 3u] - first;
    }
    let prims = prm(1u);
    let setups = prm(2u);
    snapshot_lo = prm(5u);
    snapshot_hi = prm(6u);
    snapshot_stride = max(prm(7u), 1u);
    snapshot_run = prm(8u);
    snapshot_samples = select(SCALE * SCALE, 1u, prm(18u) != 0u);
    if (RASTER_RESIDENT != 0u) {
        resident_active = prm(17u) != 0u;
        resident_frame_loaded = false;
        resident_frame_dirty = false;
        resident_depth_loaded = false;
        resident_depth_dirty = false;
    }
    var last_setup = 0xFFFFFFFFu;
    var s: Setup;
    for (var i = 0u; i < count; i = i + 1u) {
        let h = first + i;
        var primitive = 0u;
        if (gpu_bins) {
            primitive = decoded[h];
        } else {
            primitive = (data[lists + (h >> 1u)] >> ((h & 1u) * 16u)) & 0xFFFFu;
        }
        let p = prims + primitive * PRIM_WORDS;
        // Pipeline-specialized: skip the read-only Setup record for rejected
        // pixels. last_setup always describes the Setup actually held in s.
        if (RASTER_LAZY_SETUP != 0u) {
            if (outside_primitive(p, x, y)) {
                continue;
            }
        }
        let si = data[p];
        if (si != last_setup) {
            s = load_setup(setups + si * SETUP_WORDS);
            last_setup = si;
            if (RASTER_PLOT_ADDRESS_CACHE != 0u) {
                plot_frame_valid = false;
                plot_depth_valid = false;
            }
        }
        if (RASTER_LAZY_SETUP == 0u) {
            if (outside_primitive(p, x, y)) {
                continue;
            }
        }
        shade_at(p, s, x, y, k, px, py);
    }
    if (RASTER_RESIDENT != 0u && resident_active) {
        if (resident_frame_dirty) {
            store(resident_frame_address, k, resident_frame_value);
        }
        if (resident_depth_dirty) {
            store(resident_depth_address, k, resident_depth_value);
        }
    }
}

// GS_SUBGROUP_EXTENSION
// Optional module suffix; the portable module never parses this code.
// Verify the subgroup lane mapping before using subgroup prefix sums.
var<workgroup> compact_group_info: array<u32, 64>;
var<workgroup> compact_group_offsets: array<u32, 64>;
var<workgroup> compact_layout_ok: u32;
var<workgroup> compact_total: u32;

// Shared ordered exclusive prefix. The local-order scan is the
// fallback for non-contiguous mappings; no subgroup width is assumed.
fn ordered_subgroup_prefix(lane: u32, sg_lane: u32, count: u32) -> u32 {
    let first_lane = subgroupBroadcastFirst(lane);
    let local_prefix = subgroupExclusiveAdd(count);
    let group_total = subgroupAdd(count);
    let layout_ok = subgroupAll(lane == first_lane + sg_lane);
    compact_prefix[lane] = count;
    compact_group_info[lane] = select(0u, group_total, lane == first_lane) |
        select(0x80000000u, 0u, layout_ok);
    workgroupBarrier();

    if (lane == 0u) {
        var valid = true;
        var total = 0u;
        for (var i = 0u; i < 64u; i = i + 1u) {
            let info = compact_group_info[i];
            valid = valid && (info & 0x80000000u) == 0u;
            compact_group_offsets[i] = total;
            total = total + (info & 0x7fffffffu);
        }
        if (!valid) {
            // Arbitrary/non-contiguous subgroup layout: scan actual
            // local invocation order, not subgroup invocation order.
            total = 0u;
            for (var i = 0u; i < 64u; i = i + 1u) {
                let n = compact_prefix[i];
                compact_group_offsets[i] = total;
                total = total + n;
            }
        }
        compact_layout_ok = select(0u, 1u, valid);
        compact_total = total;
    }
    workgroupBarrier();
    var out = compact_group_offsets[lane];
    if (compact_layout_ok != 0u) {
        out = compact_group_offsets[first_lane] + local_prefix;
    }
    return out;
}

@compute @workgroup_size(64)
fn compact_tiles_subgroups(@builtin(local_invocation_index) lane: u32,
    @builtin(subgroup_invocation_id) sg_lane: u32) {
    let begin = lane * 16u;
    let end = min(begin + 16u, prm(2u));
    var mask = 0u;
    for (var tile = begin; tile < end; tile = tile + 1u) {
        if (decoded[prm(0u) + tile * prm(1u)] != 0u) {
            mask = mask | (1u << (tile - begin));
        }
    }
    let count = countOneBits(mask);
    var out = ordered_subgroup_prefix(lane, sg_lane, count);
    for (var bit = 0u; bit < 16u; bit = bit + 1u) {
        if ((mask & (1u << bit)) != 0u) {
            decoded[prm(3u) + out] = begin + bit;
            out = out + 1u;
        }
    }
    if (lane == 0u) {
        let args = prm(4u);
        decoded[args] = compact_total * prm(5u);
        decoded[args + 1u] = 1u;
        decoded[args + 2u] = 1u;
    }
}

// Every subgroup uses its first active invocation to publish its hit
// reduction. Inactive tail lanes vote false. No subgroup size assumed.
// BroadcastFirst is supported by the pinned Naga version; subgroupElect
// is not. The broadcast is unconditional, after all lanes reconverge.
@compute @workgroup_size(64)
fn coarse_bins_subgroups(@builtin(workgroup_id) wid: vec3<u32>,
    @builtin(local_invocation_index) lane: u32) {
    if (lane == 0u) {
        atomicStore(&coarse_hit, 0u);
    }
    workgroupBarrier();
    let hit = coarse_primitive_possible(wid, lane);
    let group_hit = subgroupAny(hit);
    let leader = subgroupBroadcastFirst(lane);
    if (lane == leader && group_hit) {
        atomicOr(&coarse_hit, 1u);
    }
    workgroupBarrier();
    if (lane == 0u) {
        decoded[prm(9u) + wid.x * prm(11u) + wid.y] = atomicLoad(&coarse_hit);
    }
}

// Stable fine lists: subgroup prefix produces the same exclusive
// local-order index as the portable inclusive scan, chunk by chunk.
@compute @workgroup_size(64)
fn bin_tiles_subgroups(@builtin(workgroup_id) wid: vec3<u32>,
    @builtin(local_invocation_index) lane: u32,
    @builtin(subgroup_invocation_id) sg_lane: u32) {
    let tile = wid.x;
    let tx = prm(2u) + tile % prm(4u);
    let ty = prm(3u) + tile / prm(4u);
    let tile_size = prm(6u);
    let x0 = tx * tile_size;
    let y0 = ty * tile_size;
    let x1 = x0 + tile_size - 1u;
    let y1 = y0 + tile_size - 1u;
    let base = prm(7u) + tile * prm(8u);
    var total = 0u;
    for (var chunk = 0u; chunk < prm(1u); chunk = chunk + 64u) {
        if (prm(9u) != 0u) {
            if (lane == 0u) {
                let coarse = (tile % prm(4u)) / 4u +
                    ((tile / prm(4u)) / 4u) * prm(10u);
                bin_coarse_hit = decoded[prm(9u) + coarse * prm(11u) + chunk / 64u];
            }
            if (workgroupUniformLoad(&bin_coarse_hit) == 0u) {
                continue;
            }
        }
        let primitive = chunk + lane;
        let hit = fine_primitive_hit(primitive, x0, y0, x1, y1);
        let index = ordered_subgroup_prefix(lane, sg_lane, hit);
        if (hit != 0u) {
            decoded[base + total + index + 1u] = primitive;
        }
        total = total + compact_total;
        // Finish reading shared offsets/count before the next chunk.
        workgroupBarrier();
    }
    if (lane == 0u) {
        decoded[base] = total;
    }
}
