// Generates app/icon_art.blood from the Blood Icons art rows.
// Source: https://github.com/decocereus/blood-icons (art.blood, commit 635a57881b347ca4127cf18fb54413748f116a72).
// Run with: node tools/gen-icons.mjs /path/to/blood-icons/src/art/art.blood
// Needs the earcut and polygon-clipping npm packages (npm install --no-save earcut polygon-clipping).
import fs from "node:fs";
import path from "node:path";
import earcut from "earcut";
import polygonClipping from "polygon-clipping";

const ROOT = path.resolve(path.dirname(new URL(import.meta.url).pathname), "..");
const SRC = process.argv[2] ?? "/tmp/blood-icons/src/art/art.blood";

// Native icon set used by Blood Split. Keys are Lookup names in Blood Icons, values are Icon enum variants.
const WANTED = [
    ["ArrowLeft", "arrow-left"],
    ["ArrowRight", "arrow-right"],
    ["Close", "x"],
    ["Search", "search"],
    ["House", "house"],
    ["Folder", "folder"],
    ["Video", "video"],
    ["Check", "check"],
    ["ChevronDown", "chevron-down"],
    ["ChevronUp", "chevron-up"],
    ["Droplet", "droplet"],
    ["Scissors", "scissors"],
    ["Click", "mouse-pointer-click"],
    ["RotateCcw", "rotate-ccw"],
    ["RotateCw", "rotate-cw"],
    ["Eye", "eye"],
    ["EyeOff", "eye-off"],
    ["Undo", "undo"],
    ["Camera", "camera"],
    ["Clock", "clock"],
    ["LayersArrowDown", "layers-arrow-down"],
    ["ArrowRightLeft", "arrow-right-left"],
    ["MapPin", "map-pin"],
];

const MOVES = [
    "bi-beat", "bi-blink", "bi-bounce", "bi-clap", "bi-drive", "bi-fall", "bi-flap", "bi-flicker",
    "bi-flip", "bi-float", "bi-go bi-d", "bi-go bi-dl", "bi-go bi-dr", "bi-go bi-l", "bi-go bi-r",
    "bi-go bi-u", "bi-go bi-ul", "bi-go bi-ur", "bi-guard", "bi-hop", "bi-launch", "bi-lift",
    "bi-look", "bi-nudge", "bi-open", "bi-pop", "bi-pour", "bi-press", "bi-pulse", "bi-rattle",
    "bi-roll", "bi-seek", "bi-shake", "bi-spin", "bi-stretch", "bi-sway", "bi-swing", "bi-talk",
    "bi-turn", "bi-twinkle", "bi-whirl", "bi-wiggle", "bi-write",
];

function loadRows(src) {
    const text = fs.readFileSync(src, "utf8");
    const rows = new Map();
    for (const match of text.matchAll(/pub const \w+: str = ("(?:[^"\\]|\\.)*")/g)) {
        const value = JSON.parse(match[1].replaceAll("$$", "$"));
        rows.set(value.slice(0, value.indexOf("\t")), value);
    }
    return rows;
}

class Reader {
    constructor(bytes, at) {
        this.bytes = bytes;
        this.at = at;
    }
    atEnd() { return this.at >= this.bytes.length; }
    peek() { return this.at < this.bytes.length ? this.bytes[this.at] : 0; }
    next() { return this.at < this.bytes.length ? this.bytes[this.at++] : 124; }
    two() { const hi = this.next(); return (hi - 33) * 90 + this.next() - 33; }
    moves() { const i = this.next() - 33; return i < 0 || i >= MOVES.length ? "" : MOVES[i]; }
}

function shortNumber(v, first) {
    const n = Math.abs(v);
    let s = v < 0 ? "-" : (first ? "" : " ");
    const whole = Math.floor(n / 100);
    const rest = n % 100;
    if (whole > 0 || rest === 0) s += String(whole);
    if (rest > 0) {
        s += "." + Math.floor((rest / 10) % 10);
        if (rest % 10 > 0) s += String(rest % 10);
    }
    return s;
}

function readLines(r) {
    let out = "";
    while (!r.atEnd()) {
        if (r.peek() === 124) { r.at++; return out; }
        out += "M" + shortNumber((r.two() - 4050) * 5, true) + " " + shortNumber((r.two() - 4050) * 5, false) + "c";
        let first = true;
        while (!r.atEnd() && r.peek() !== 124) {
            const c = r.next();
            if (c === 125) break;
            const v = c === 126 ? r.two() - 4050 : c - 78;
            out += shortNumber(v * 5, first);
            first = false;
        }
        out += "z";
    }
    return out;
}

function decode(row) {
    const bytes = Buffer.from(row, "utf8");
    const r = new Reader(bytes, row.indexOf("\t") + 1);
    const move = r.moves();
    const level = r.two() / 10;
    const room = readLines(r);
    const ink = readLines(r);
    const parts = [];
    while (!r.atEnd()) {
        const partMove = r.moves();
        if (r.next() === 64) { r.two(); r.two(); }
        parts.push(readLines(r));
    }
    return { move, level, room, ink, parts };
}

function parsePath(d) {
    if (d.length === 0) return [];
    const out = [];
    const tokens = [...d.matchAll(/[Mcz]|-?(?:\d+\.?\d*|\.\d+)/g)].map((m) => m[0]);
    let i = 0;
    let cmd = "";
    let x = 0;
    let y = 0;
    let start = null;
    let cur = null;
    const num = () => parseFloat(tokens[i++]);
    while (i < tokens.length) {
        if (/[A-Za-z]/.test(tokens[i])) cmd = tokens[i++];
        if (cmd === "M") {
            if (cur) out.push(cur);
            start = [num(), num()];
            x = start[0];
            y = start[1];
            cur = [[x, y]];
            cmd = "c";
        } else if (cmd === "c") {
            const c1 = [x + num(), y + num()];
            const c2 = [x + num(), y + num()];
            const p1 = [x + num(), y + num()];
            const p0 = [x, y];
            const flat = (a, b, c, e, depth) => {
                const dx = e[0] - 3 * c[0] + 3 * b[0] - a[0];
                const dy = e[1] - 3 * c[1] + 3 * b[1] - a[1];
                if (depth > 8 || Math.hypot(dx, dy) < 0.12) { cur.push(e); return; }
                const mid = (u, v) => [(u[0] + v[0]) / 2, (u[1] + v[1]) / 2];
                const ab = mid(a, b);
                const bc = mid(b, c);
                const cd = mid(c, e);
                const abc = mid(ab, bc);
                const bcd = mid(bc, cd);
                const abcd = mid(abc, bcd);
                flat(a, ab, abc, abcd, depth + 1);
                flat(abcd, bcd, cd, e, depth + 1);
            };
            flat(p0, c1, c2, p1, 0);
            x = p1[0];
            y = p1[1];
        } else if (cmd === "z") {
            if (cur) {
                const first = cur[0];
                const last = cur[cur.length - 1];
                if (first[0] !== last[0] || first[1] !== last[1]) cur.push([first[0], first[1]]);
                out.push(cur);
                cur = null;
            }
            x = start[0];
            y = start[1];
            cmd = "";
        } else {
            throw new Error("unexpected path command " + cmd);
        }
    }
    if (cur) out.push(cur);
    return out;
}

function ringClosed(p) {
    const q = p.map((pt) => [pt[0], pt[1]]);
    const first = q[0];
    const last = q[q.length - 1];
    if (first[0] !== last[0] || first[1] !== last[1]) q.push([first[0], first[1]]);
    return q;
}

function pointInPoly(pt, poly) {
    let inside = false;
    for (let i = 0, j = poly.length - 2; i < poly.length - 1; j = i++) {
        const a = poly[j];
        const b = poly[i];
        if (((a[1] > pt[1]) !== (b[1] > pt[1])) && pt[0] < ((b[0] - a[0]) * (pt[1] - a[1])) / (b[1] - a[1]) + a[0]) {
            inside = !inside;
        }
    }
    return inside;
}

function polyArea(p) {
    let a = 0;
    for (let i = 0; i < p.length - 1; i++) a += p[i][0] * p[i + 1][1] - p[i + 1][0] * p[i][1];
    return a / 2;
}

function toMulti(contours) {
    const rings = contours.map(ringClosed);
    const info = rings.map((ring, i) => {
        let depth = 0;
        let parent = -1;
        let parentArea = Infinity;
        for (let j = 0; j < rings.length; j++) {
            if (i === j || !pointInPoly(ring[0], rings[j])) continue;
            depth += 1;
            const area = Math.abs(polyArea(rings[j]));
            if (area < parentArea) { parentArea = area; parent = j; }
        }
        return { i, depth, parent };
    });
    const outers = new Map();
    for (const one of info) if (one.depth % 2 === 0) outers.set(one.i, [rings[one.i]]);
    for (const one of info) {
        if (one.depth % 2 === 0) continue;
        let parent = one.parent;
        while (parent >= 0 && info[parent].depth % 2 !== 0) parent = info[parent].parent;
        if (parent >= 0 && outers.has(parent)) { outers.get(parent).push(rings[one.i]); continue; }
        for (const [oi, poly] of outers) {
            if (pointInPoly(rings[one.i][0], rings[oi])) { poly.push(rings[one.i]); break; }
        }
    }
    return [...outers.values()];
}

function clipHalf(multi, y0, y1) {
    const rect = [[[-10, y0], [40, y0], [40, y1], [-10, y1], [-10, y0]]];
    return polygonClipping.intersection(multi, [rect]);
}

function triangulate(multi) {
    const tris = [];
    for (const poly of multi) {
        const flat = [];
        const holes = [];
        for (let r = 0; r < poly.length; r++) {
            const ring = poly[r];
            if (r > 0) holes.push(flat.length / 2);
            for (let i = 0; i < ring.length; i++) {
                if (i === ring.length - 1 && ring[i][0] === ring[0][0] && ring[i][1] === ring[0][1]) continue;
                flat.push(ring[i][0], ring[i][1]);
            }
        }
        const idx = earcut(flat, holes, 2);
        for (let i = 0; i < idx.length; i += 3) {
            tris.push([
                flat[idx[i] * 2], flat[idx[i] * 2 + 1],
                flat[idx[i + 1] * 2], flat[idx[i + 1] * 2 + 1],
                flat[idx[i + 2] * 2], flat[idx[i + 2] * 2 + 1],
            ]);
        }
    }
    return tris;
}

function build(name, row) {
    const d = decode(row);
    const roomContours = parsePath(d.room);
    const inkContours = parsePath(d.ink);
    for (const part of d.parts) inkContours.push(...parsePath(part));
    const ink = toMulti(inkContours);
    if (roomContours.length > 0) {
        const room = toMulti(roomContours);
        return {
            kind: "Vessel",
            a: triangulate(clipHalf(room, d.level, 40)),
            b: triangulate(ink),
        };
    }
    return {
        kind: "Dipped",
        a: triangulate(clipHalf(ink, -10, d.level)),
        b: triangulate(clipHalf(ink, d.level, 40)),
    };
}

function quantize(tris) {
    const out = [];
    for (const tri of tris) {
        for (const value of tri) {
            const q = Math.round(value * 100);
            if (q < 0 || q > 2400) throw new Error("icon coordinate out of range: " + value);
            out.push(q);
        }
    }
    return out;
}

const rows = loadRows(SRC);
const verts = [];
const meshes = [];
let totalTris = 0;
for (const [variant, lookup] of WANTED) {
    const row = rows.get(lookup);
    if (!row) throw new Error("missing Blood Icons row: " + lookup);
    const art = build(lookup, row);
    const a = quantize(art.a);
    const b = quantize(art.b);
    const meshA = { first: verts.length, tris: a.length / 6 };
    verts.push(...a);
    const meshB = { first: verts.length, tris: b.length / 6 };
    verts.push(...b);
    totalTris += meshA.tris + meshB.tris;
    meshes.push({ variant, lookup, kind: art.kind, a: meshA, b: meshB });
}

const lines = [];
lines.push("// Generated by tools/gen-icons.mjs from Blood Icons art rows. Do not edit.");
lines.push("// Source: https://github.com/decocereus/blood-icons (art.blood, commit 635a57881b347ca4127cf18fb54413748f116a72).");
lines.push("// Blood Icons is MIT licensed; Lucide and Feather notices are in assets/licenses/BLOOD-ICONS-NOTICE.txt.");
lines.push("// Coordinates are 1/100 of a 24-unit viewBox; each triangle is 6 u16 values.");
lines.push("namespace blood_split");
lines.push("");
lines.push("pub const ICON_VERTS: [u16; " + verts.length + "] = [");
for (let i = 0; i < verts.length; i += 18) {
    lines.push("    " + verts.slice(i, i + 18).join(", ") + ",");
}
lines.push("]");
lines.push("");
for (const mesh of meshes) {
    const name = "ART_" + mesh.variant.replace(/([a-z])([A-Z])/g, "$1_$2").toUpperCase();
    lines.push(`pub const ${name}: IconArt = IconArt {`);
    lines.push(`    kind: IconKind.${mesh.kind}`);
    lines.push(`    a: IconMesh { first: ${mesh.a.first}u64, tris: ${mesh.a.tris}u64 }`);
    lines.push(`    b: IconMesh { first: ${mesh.b.first}u64, tris: ${mesh.b.tris}u64 }`);
    lines.push("}");
    lines.push(`// ${mesh.lookup}: ${mesh.a.tris} + ${mesh.b.tris} triangles`);
    lines.push("");
}
const outPath = path.join(ROOT, "app", "icon_art.blood");
fs.writeFileSync(outPath, lines.join("\n"));
console.log(`wrote ${outPath}: ${meshes.length} icons, ${totalTris} triangles, ${verts.length} vertices`);
