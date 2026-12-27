#include "bmd.hpp"
#include "tool_lang.hpp"

namespace assets {

namespace {

struct Reader {
    const std::vector<uint8_t>& b;
    bool ok = true;
    uint32_t u32(uint32_t off) {
        if (off > b.size() || b.size() - off < 4) {
            ok = false;
            return 0;
        }
        return b[off] | (uint32_t{b[off + 1]} << 8) | (uint32_t{b[off + 2]} << 16) | (uint32_t{b[off + 3]} << 24);
    }
    uint16_t u16(uint32_t off) {
        if (off > b.size() || b.size() - off < 2) {
            ok = false;
            return 0;
        }
        return static_cast<uint16_t>(b[off] | (b[off + 1] << 8));
    }
    int32_t s32(uint32_t off) { return static_cast<int32_t>(u32(off)); }
    int16_t s16(uint32_t off) { return static_cast<int16_t>(u16(off)); }
    std::string str(uint32_t off) {
        std::string s;
        if (off == 0 || off >= b.size()) return s;
        for (uint32_t i = off; i < b.size() && b[i] && s.size() < 128; ++i) s.push_back(static_cast<char>(b[i]));
        return s;
    }
    std::vector<uint8_t> bytes(uint32_t off, uint32_t n) {
        if (off > b.size() || b.size() - off < n) {
            ok = false;
            return {};
        }
        return {b.begin() + off, b.begin() + off + n};
    }
    // An array of `count` records of `size` bytes at `off`, all inside the file.
    bool table(uint32_t off, uint32_t count, uint32_t size) {
        const bool fits = count <= 0x10000 && off <= b.size() && uint64_t{count} * size <= b.size() - off;
        ok &= fits;
        return fits;
    }
};

}  // namespace

uint32_t Bmd::transform(uint32_t i) const {
    const uint32_t off = transform_map + 2 * i;
    if (transform_map == 0 || off > bytes.size() || bytes.size() - off < 2) return kNone;
    return bytes[off] | (uint32_t{bytes[off + 1]} << 8);
}

bool parse_bmd(std::vector<uint8_t> bytes, Bmd& out, std::string& error) {
    out = Bmd{};
    out.bytes = std::move(bytes);
    Reader r{out.bytes};
    if (out.bytes.size() < 0x3C) {
        error = toollang::tr("too short for a model", "zu kurz für ein Modell");
        return false;
    }
    out.scale_shift = out.bytes[0];
    const uint32_t nbones = r.u32(0x04), bones = r.u32(0x08), ngroups = r.u32(0x0C), groups = r.u32(0x10);
    const uint32_t ntex = r.u32(0x14), tex = r.u32(0x18), npal = r.u32(0x1C), pal = r.u32(0x20);
    const uint32_t nmat = r.u32(0x24), mat = r.u32(0x28);
    out.transform_map = r.u32(0x2C);
    out.weighted = r.u32(0x30);
    if (out.scale_shift > 16 || out.weighted > 0x1000 || !r.table(bones, nbones, 0x40) || !r.table(groups, ngroups, 8) || !r.table(tex, ntex, 0x14) ||
        !r.table(pal, npal, 0x10) || !r.table(mat, nmat, 0x30)) {
        error = toollang::tr("the header does not fit a model", "Kopf passt nicht zu einem Modell");
        return false;
    }
    for (uint32_t i = 0; i < nbones; ++i) {
        const uint32_t o = bones + i * 0x40;
        BmdBone b;
        b.id = r.s16(o);
        b.name = r.str(r.u32(o + 4));
        b.parent = r.s16(o + 8);
        b.child = r.s16(o + 0xA);
        b.sibling = r.s16(o + 0xC);
        for (int k = 0; k < 3; ++k) {
            b.scale[k] = r.s32(o + 0x10 + 4 * k);
            b.rot[k] = r.u16(o + 0x1C + 2 * k);
            b.trans[k] = r.s32(o + 0x24 + 4 * k);
        }
        const uint32_t n = r.u16(o + 0x30);
        b.materials = r.bytes(r.u32(o + 0x34), n);
        b.lists = r.bytes(r.u32(o + 0x38), n);
        b.flags = r.u16(o + 0x3C);
        out.bones.push_back(std::move(b));
    }
    for (uint32_t g = 0; g < ngroups && r.ok; ++g) {
        const uint32_t count = r.u32(groups + g * 8), lists = r.u32(groups + g * 8 + 4);
        std::vector<BmdList> group;
        if (!r.table(lists, count, 0x10)) break;
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t o = lists + i * 0x10;
            BmdList l;
            const uint32_t nt = r.u32(o);
            l.transforms = r.bytes(r.u32(o + 4), nt < 0x100 ? nt : 0);
            l.size = r.u32(o + 8);
            l.data = r.u32(o + 0xC);
            if (!out.at(l.data, l.size)) r.ok = false;
            group.push_back(std::move(l));
        }
        out.groups.push_back(std::move(group));
    }
    for (uint32_t i = 0; i < ntex; ++i) {
        const uint32_t o = tex + i * 0x14;
        BmdTexture t;
        t.name = r.str(r.u32(o));
        t.data = r.u32(o + 4);
        t.size = r.u32(o + 8);
        t.width = r.u16(o + 0xC);
        t.height = r.u16(o + 0xE);
        t.flags = r.u32(o + 0x10);
        out.textures.push_back(std::move(t));
    }
    for (uint32_t i = 0; i < npal; ++i) {
        const uint32_t o = pal + i * 0x10;
        BmdPalette p;
        p.name = r.str(r.u32(o));
        p.data = r.u32(o + 4);
        p.size = r.u32(o + 8);
        out.palettes.push_back(std::move(p));
    }
    for (uint32_t i = 0; i < nmat; ++i) {
        const uint32_t o = mat + i * 0x30;
        BmdMaterial m;
        m.name = r.str(r.u32(o));
        m.texture = r.u32(o + 4);
        m.palette = r.u32(o + 8);
        m.scale_s = r.s32(o + 0xC);
        m.scale_t = r.s32(o + 0x10);
        m.rotation = r.u16(o + 0x14);
        m.trans_s = r.s32(o + 0x18);
        m.trans_t = r.s32(o + 0x1C);
        m.teximage = r.u32(o + 0x20);
        m.polyattr = r.u32(o + 0x24);
        m.difamb = r.u32(o + 0x28);
        m.speemi = r.u32(o + 0x2C);
        out.materials.push_back(std::move(m));
    }
    if (!r.ok) {
        error = toollang::tr("references point out of the file", "Verweise zeigen aus der Datei hinaus");
        return false;
    }
    return true;
}

}  // namespace assets
