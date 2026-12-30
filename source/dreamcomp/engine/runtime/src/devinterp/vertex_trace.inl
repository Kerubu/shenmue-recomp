// DREAM_VTRACE (dreamcomp, measurement only; dev builds): where every vertex of a frame comes from.
//
// While a trace window is open the game's main code runs in this interpreter, and every value that
// came out of a matrix multiplication carries a tag through registers, RAM and the store queues:
// which FTRV produced it, with which matrix (XMTRX) and from which model vertex. When a display
// list reaches the Tile Accelerator (channel-2 DMA from RAM, or store queues) each vertex is
// written out with those tags, the RAM address it was sent from and the code address that stored
// it. Included by interpreter.cpp. Nothing here runs unless the launcher opens a window.
//
// Tags: 0 none; 0x80000000 | event << 2 | component; 0x40000000 | n = mixed from two different
// events (n into `mix`, e.g. a corner made by clipping); otherwise the RAM address (0x0c......)
// the value was loaded from.
struct VTrace {
    struct Event { std::uint32_t pc, mid, in_addr; float in[4], out[4]; std::uint32_t in_tag[4]; };
    struct Mat { float m[16]; std::uint32_t addr[16], tag[16], pc, uses, sp, stack[10]; };
    std::vector<std::uint32_t> ram_tag, ram_pc;
    std::vector<Event> ev;
    std::vector<Mat> mat;
    std::unordered_multimap<std::uint64_t, std::uint32_t> mat_of;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> mix;
    std::unordered_map<std::uint32_t, std::pair<std::uint32_t, std::uint32_t>> other;  // on-chip RAM
    std::uint32_t r[16] = {}, fr[16] = {}, xf[16] = {}, xaddr[16] = {}, faddr[16] = {}, fpul = 0;
    std::uint32_t sq[2][8] = {}, sq_pc[2][8] = {};
    std::FILE* out = nullptr;
    std::uint64_t instructions = 0, stores = 0;
    // TA stream state
    unsigned ta_list = 7, ta_poly = 0, ta_skip = 0, ta_vert_words = 8, ta_bursts = 0;
    std::uint32_t ta_pcw = 0, ta_tsp = 0, ta_tcw = 0, ta_isp = 0;

    static bool in_ram(std::uint32_t a) { return (a & 0x1C000000u) == 0x0C000000u && a < 0xE0000000u; }
    void put(std::uint32_t a, std::uint32_t t, std::uint32_t pc) {
        ++stores;
        if (a >= 0xE0000000u && a < 0xE4000000u) {
            sq[(a >> 5) & 1][(a >> 2) & 7] = t, sq_pc[(a >> 5) & 1][(a >> 2) & 7] = pc;
        } else if (in_ram(a)) {
            ram_tag[(a & 0xFFFFFFu) >> 2] = t, ram_pc[(a & 0xFFFFFFu) >> 2] = pc;
        } else if (a >= 0x7C000000u && a < 0x80000000u) {
            other[a & ~3u] = {t, pc};
        }
    }
    std::uint32_t get(std::uint32_t a) const {
        if (in_ram(a)) {
            const std::uint32_t t = ram_tag[(a & 0xFFFFFFu) >> 2];
            return t & 0xC0000000u ? t : (0x0C000000u | (a & 0xFFFFFCu));
        }
        if (auto it = other.find(a & ~3u); it != other.end())
            return it->second.first;
        return 0;
    }
    std::uint32_t join(std::uint32_t a, std::uint32_t b) {
        const bool ea = (a & 0xC0000000u) != 0, eb = (b & 0xC0000000u) != 0;
        if (!ea && !eb) return a ? a : b;
        if (!eb) return a;
        if (!ea) return b;
        if ((a & 0x80000000u) && (b & 0x80000000u) && ((a ^ b) & ~3u) == 0)
            return (a & 3u) < (b & 3u) ? a : b;   // x * (1/w) stays x
        if (a == b) return a;
        if ((a & 0x40000000u) && !(a & 0x80000000u)) return a;  // already mixed: keep the first pair
        if ((b & 0x40000000u) && !(b & 0x80000000u)) return b;
        mix.emplace_back(a, b);
        return 0x40000000u | static_cast<std::uint32_t>(mix.size() - 1);
    }
    std::uint32_t matrix(const Ctx& c, ::dream::Memory& m, std::uint32_t pc) {
        std::uint64_t h = 1469598103934665603ull;
        for (float f : c.xf) { std::uint32_t u; std::memcpy(&u, &f, 4); h = (h ^ u) * 1099511628211ull; }
        for (std::uint32_t a : xaddr) h = (h ^ a) * 1099511628211ull;
        auto [lo, hi] = mat_of.equal_range(h);
        for (auto it = lo; it != hi; ++it)
            if (!std::memcmp(mat[it->second].m, c.xf, 64)) { ++mat[it->second].uses; return it->second; }
        Mat q{};
        std::memcpy(q.m, c.xf, 64); std::memcpy(q.addr, xaddr, 64); std::memcpy(q.tag, xf, 64);
        q.pc = pc, q.uses = 1, q.sp = c.r[15];
        unsigned n = 0;   // return addresses on the guest stack: which code is drawing
        if (c.pr && n < 10) q.stack[n++] = c.pr;
        for (std::uint32_t a = c.r[15] & ~3u, i = 0; i < 160 && n < 10 && in_ram(a); ++i, a += 4) {
            const std::uint32_t v = m.read32(a);
            if ((v & 0x1FFFFFFFu) >= 0x0C010000u && (v & 0x1FFFFFFFu) < 0x0C200000u && !(v & 1u)) {
                const std::uint16_t op = m.read16(v - 4);
                if ((op & 0xF0FFu) == 0x400Bu || (op & 0xF000u) == 0xB000u || (op & 0xF0FFu) == 0x0003u)
                    q.stack[n++] = v;
            }
        }
        const auto id = static_cast<std::uint32_t>(mat.size());
        mat.push_back(q);
        mat_of.emplace(h, id);
        return id;
    }
    // Called before the instruction runs (registers still hold the operands).
    void step(const Ctx& c, ::dream::Memory& m, std::uint32_t pc, const Instr& ins);
    void after_ftrv(const Ctx& c, unsigned n) {
        for (unsigned i = 0; i < 4; ++i) ev.back().out[i] = c.fr[n + i];
    }
    void feed(const std::uint32_t* w, const std::uint32_t* t, const std::uint32_t* p, std::uint32_t from);
    void finish();
};
VTrace* g_vt = nullptr;

void VTrace::step(const Ctx& c, ::dream::Memory& m, std::uint32_t pc, const Instr& ins) {
    (void)m;
    const unsigned n = ins.n, mm = ins.m;
    const std::uint32_t rn = c.r[n], rm = c.r[mm], r0 = c.r[0], d4 = u32(ins.imm * 4);
    const bool sz = (c.fpscr & sh4::FPSCR_SZ) != 0;
    ++instructions;
    // 64-bit moves use register pairs; an odd number names the other bank (XD).
    auto pair_get = [&](unsigned k, std::uint32_t* t) {
        const std::uint32_t* b = (k & 1u) ? xf : fr;
        t[0] = b[k & ~1u], t[1] = b[k | 1u];
    };
    auto pair_set = [&](unsigned k, std::uint32_t t0, std::uint32_t t1, std::uint32_t a0, std::uint32_t a1) {
        std::uint32_t* b = (k & 1u) ? xf : fr; std::uint32_t* a = (k & 1u) ? xaddr : faddr;
        b[k & ~1u] = t0, b[k | 1u] = t1, a[k & ~1u] = a0, a[k | 1u] = a1;
    };
    auto fload = [&](std::uint32_t a) {
        if (sz) pair_set(n, get(a), get(a + 4), a, a + 4);
        else fr[n] = get(a), faddr[n] = a;
    };
    auto fstore = [&](std::uint32_t a) {
        if (sz) { std::uint32_t t[2]; pair_get(mm, t); put(a, t[0], pc); put(a + 4, t[1], pc); }
        else put(a, fr[mm], pc);
    };
    switch (ins.op) {
        case Op::FMOV_LOAD: case Op::FMOV_LOAD_INC: fload(rm); break;
        case Op::FMOV_LOAD_R0: fload(rm + r0); break;
        case Op::FMOV_STORE: fstore(rn); break;
        case Op::FMOV_STORE_DEC: fstore(rn - (sz ? 8 : 4)); break;
        case Op::FMOV_STORE_R0: fstore(rn + r0); break;
        case Op::FMOV:
            if (sz) {
                std::uint32_t t[2]; pair_get(mm, t);
                const std::uint32_t* a = (mm & 1u) ? xaddr : faddr;
                const std::uint32_t a0 = a[mm & ~1u], a1 = a[mm | 1u];
                pair_set(n, t[0], t[1], a0, a1);
            } else fr[n] = fr[mm], faddr[n] = faddr[mm];
            break;
        case Op::FRCHG:
            for (unsigned i = 0; i < 16; ++i) std::swap(fr[i], xf[i]), std::swap(faddr[i], xaddr[i]);
            break;
        case Op::FLDI0: case Op::FLDI1: fr[n] = 0, faddr[n] = 0; break;
        case Op::FADD: case Op::FSUB: case Op::FMUL: case Op::FDIV:
            fr[n] = join(fr[n], fr[mm]), faddr[n] = 0; break;
        case Op::FMAC: fr[n] = join(fr[n], join(fr[0], fr[mm])), faddr[n] = 0; break;
        case Op::FNEG: case Op::FABS: case Op::FSQRT: case Op::FSRRA: faddr[n] = 0; break;
        case Op::FLDS: case Op::FTRC: fpul = fr[n]; break;
        case Op::FSTS: case Op::FLOAT: fr[n] = fpul, faddr[n] = 0; break;
        case Op::FSCA: fr[n & ~1u] = fr[n | 1u] = 0, faddr[n & ~1u] = faddr[n | 1u] = 0; break;
        case Op::FIPR: fr[n + 3] = 0, faddr[n + 3] = 0; break;
        case Op::FTRV: {
            Event e{};
            e.pc = pc, e.mid = matrix(c, m, pc), e.in_addr = faddr[n];
            for (unsigned i = 0; i < 4; ++i) e.in[i] = c.fr[n + i], e.in_tag[i] = fr[n + i];
            const auto id = static_cast<std::uint32_t>(ev.size());
            ev.push_back(e);
            for (unsigned i = 0; i < 4; ++i) fr[n + i] = 0x80000000u | (id << 2) | i, faddr[n + i] = 0;
            break;
        }
        case Op::LDS_FPUL: fpul = r[mm]; break;
        case Op::STS_FPUL: r[n] = fpul; break;
        case Op::LDS_L_FPUL: fpul = get(rm); break;
        case Op::STS_L_FPUL: put(rn - 4, fpul, pc); break;
        case Op::MOV: r[n] = r[mm]; break;
        case Op::MOV_L_L: case Op::MOV_L_LI: r[n] = get(rm); break;
        case Op::MOV_L_L_DISP: r[n] = get(rm + d4); break;
        case Op::MOV_L_L_R0: r[n] = get(rm + r0); break;
        case Op::MOV_L_L_GBR: r[0] = get(c.gbr + d4); break;
        case Op::MOV_L_S: put(rn, r[mm], pc); break;
        case Op::MOV_L_SD: put(rn - 4, r[mm], pc); break;
        case Op::MOV_L_S_DISP: put(rn + d4, r[mm], pc); break;
        case Op::MOV_L_S_R0: put(rn + r0, r[mm], pc); break;
        case Op::MOV_L_S_GBR: put(c.gbr + d4, r[0], pc); break;
        case Op::MOV_I: case Op::MOVT: case Op::MOV_W_PCREL: case Op::MOV_L_PCREL:
        case Op::MOV_B_L: case Op::MOV_W_L: case Op::MOV_B_LI: case Op::MOV_W_LI:
        case Op::MOV_B_L_R0: case Op::MOV_W_L_R0: r[n] = 0; break;
        case Op::MOVA: case Op::MOV_B_L_DISP0: case Op::MOV_W_L_DISP0: r[0] = 0; break;
        case Op::MOVCA_L: put(rn, r[0], pc); break;
        default:
            break;
    }
}

// One 32-byte piece of a display list on its way to the Tile Accelerator.
void VTrace::feed(const std::uint32_t* w, const std::uint32_t* t, const std::uint32_t* p, std::uint32_t from) {
    ++ta_bursts;
    if (ta_skip) { --ta_skip; return; }
    const std::uint32_t pcw = w[0];
    const unsigned para = pcw >> 29;
    if (para == 0) { std::fprintf(out, "L end %u\n", ta_list); ta_list = 7; return; }
    if (para == 4 || para == 5) {
        if (ta_list == 7) ta_list = (pcw >> 24) & 7u;
        const unsigned col = (pcw >> 4) & 3u; const bool tex = pcw & 8u, ofs = pcw & 4u, vol = pcw & 64u;
        const bool modvol = ta_list == 1 || ta_list == 3;
        ++ta_poly, ta_pcw = pcw, ta_isp = w[1], ta_tsp = w[2], ta_tcw = w[3];
        ta_vert_words = 8;
        if (modvol || para == 5) ta_vert_words = 16;
        else if (tex && (col == 1 || vol)) ta_vert_words = 16;
        if (!modvol && para == 4 && ((col == 2 && (vol || (tex && ofs))))) ta_skip = 1;
        std::fprintf(out, "P %u %u %08x %08x %08x %08x %08x %08x\n", ta_poly, ta_list, pcw, w[1], w[2], w[3], from, p[0]);
        return;
    }
    if (para == 7) {
        if (ta_vert_words == 16) ta_skip = 1;
        std::fprintf(out, "V %u %u %d %08x %08x %08x %08x %08x %08x %08x %08x %08x\n", ta_poly, ta_list,
                     (pcw >> 28) & 1u, from, p[1], w[1], w[2], w[3], t[1], t[2], t[3], p[3]);
        return;
    }
}

void VTrace::finish() {
    std::fprintf(out, "S instructions %llu stores %llu events %zu matrices %zu mixes %zu bursts %u\n",
                 static_cast<unsigned long long>(instructions), static_cast<unsigned long long>(stores),
                 ev.size(), mat.size(), mix.size(), ta_bursts);
    for (std::size_t i = 0; i < mix.size(); ++i)
        std::fprintf(out, "X %zu %08x %08x\n", i, mix[i].first, mix[i].second);
    for (std::size_t i = 0; i < mat.size(); ++i) {
        const Mat& q = mat[i];
        std::fprintf(out, "M %zu %08x %u %08x", i, q.pc, q.uses, q.sp);
        for (float f : q.m) std::fprintf(out, " %.9g", static_cast<double>(f));
        for (std::uint32_t a : q.addr) std::fprintf(out, " %08x", a);
        for (std::uint32_t a : q.tag) std::fprintf(out, " %08x", a);
        for (std::uint32_t a : q.stack) std::fprintf(out, " %08x", a);
        std::fputc('\n', out);
    }
    for (std::size_t i = 0; i < ev.size(); ++i) {
        const Event& e = ev[i];
        std::fprintf(out, "E %zu %08x %u %08x %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g %08x\n", i, e.pc, e.mid, e.in_addr,
                     static_cast<double>(e.in[0]), static_cast<double>(e.in[1]), static_cast<double>(e.in[2]), static_cast<double>(e.in[3]),
                     static_cast<double>(e.out[0]), static_cast<double>(e.out[1]), static_cast<double>(e.out[2]), static_cast<double>(e.out[3]), e.in_tag[0]);
    }
    std::fclose(out);
    out = nullptr;
}
