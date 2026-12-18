/* DSi ARM946E-S cost model: 8 KB I-cache, 4 KB D-cache (4-way, 32-byte lines,
 * round-robin), ITCM/DTCM free, read-allocate D-cache with write buffer.
 * Per-PC counts are dumped for symbolization.
 * args: tick=0xADDR (GameSession::tick entry), start=N, end=N, out=file */
#include <glib.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <qemu-plugin.h>
QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

#define WAYS 4
#define LINE 32
typedef struct { uint32_t tag[256][WAYS]; uint8_t valid[256][WAYS]; uint8_t dirty[256][WAYS]; uint8_t rr[256]; int sets; } Cache;
static Cache ic, dc;
static uint64_t tick_addr, frame_start = 0, frame_end = UINT64_MAX, frame;
static int active;
static const char *out = "dsicache.out";
static uint32_t arm_lo[4096], arm_hi[4096]; static int narm;
static int is_arm(uint32_t pc) { for (int i = 0; i < narm; i++) if (pc >= arm_lo[i] && pc < arm_hi[i]) return 1; return 0; }

typedef struct { uint64_t insns, imiss, drmiss, dwmiss, dwb, loads, stores; } Stat;
#define MAXPC (1u << 22) /* PCs in halfwords: 0x02000000..0x02800000 and ITCM */
static Stat *stats;
static Stat total;
/* inclusive cost: shadow call stack built from BL/BLX */
static uint64_t cyc; /* running cost in 0.1 cycles */
static uint32_t tag_lo = 0; static uint32_t cur_tag = 65535; static uint64_t *tagcost; static uint64_t *wcost; static uint32_t wlo = 65530, whi = 65535;
#define WADD(n) do { if (cur_tag >= wlo && cur_tag < whi && idx >= 0) wcost[idx] += (n); } while (0)
#define W_INS 12
#define W_IM 360
#define W_DR 360
#define W_DW 60
#define W_WB 160
typedef struct { uint32_t ret, callee; uint64_t start; } Frame;
static Frame cstack[4096]; static int depth;
static uint32_t pending_ret; static int pending; static uint64_t npush, npop, ncalltr, maxdepth;
typedef struct { uint64_t incl, calls; } Incl;
static GHashTable *incl_tab;
typedef struct { uint32_t caller, callee; } Edge;
static GHashTable *edge_tab;
static void add_incl(uint32_t callee, uint32_t caller, uint64_t c) {
    Incl *e = g_hash_table_lookup(incl_tab, GUINT_TO_POINTER(callee));
    if (!e) { e = g_new0(Incl, 1); g_hash_table_insert(incl_tab, GUINT_TO_POINTER(callee), e); }
    e->incl += c; e->calls++;
    uint64_t key = ((uint64_t)caller << 32) | callee;
    uint64_t *k = g_new(uint64_t, 1); *k = key;
    Incl *f = g_hash_table_lookup(edge_tab, k);
    if (!f) { f = g_new0(Incl, 1); g_hash_table_insert(edge_tab, k, f); } else g_free(k);
    f->incl += c; f->calls++;
}
static GHashTable *ret_sites, *func_starts;
static void vcpu_ret(unsigned int cpu, void *ud) {
    if (!active) return;
    uint32_t pc = (uint32_t)(uintptr_t)ud;
    for (int d = depth - 1; d >= 0; d--) {
        if (cstack[d].ret == pc) {
            while (depth > d) {
                depth--; npop++;
                add_incl(cstack[depth].callee, depth > 0 ? cstack[depth - 1].callee : 0, cyc - cstack[depth].start);
            }
            return;
        }
    }
}
static void vcpu_call(unsigned int cpu, void *ud) { if (active) { pending = 1; pending_ret = (uint32_t)(uintptr_t)ud; } }


static inline int pc_index(uint32_t pc) {
    if (pc >= 0x02000000u && pc < 0x02800000u) return (pc - 0x02000000u) >> 1;
    if (pc >= 0x01ff0000u && pc < 0x01ff8000u) return (int)((0x800000u + (pc - 0x01ff0000u)) >> 1);
    return -1;
}
static inline int cache_access(Cache *c, uint32_t addr, int alloc, int write, int *wb) {
    uint32_t line = addr / LINE, set = line % c->sets, tag = line / c->sets;
    for (int w = 0; w < WAYS; w++)
        if (c->valid[set][w] && c->tag[set][w] == tag) { if (write) c->dirty[set][w] = 1; return 1; }
    if (alloc) {
        int w = c->rr[set]; c->rr[set] = (w + 1) % WAYS;
        if (c->valid[set][w] && c->dirty[set][w]) *wb = 1;
        c->valid[set][w] = 1; c->tag[set][w] = tag; c->dirty[set][w] = 0;
    }
    return 0;
}
static uint32_t free_lo = 0, free_hi = 0, stk_lo = 0, stk_hi = 0;
static uint32_t stk_min = 0xffffffffu, stk_min_pc = 0; static uint64_t stk_min_frame = 0;
static uint64_t stk_rmiss = 0, stk_wmiss = 0, stk_acc = 0;
static inline int tcm(uint32_t a) {
    if (a >= free_lo && a < free_hi) return 1;
    return (a >= 0x01ff0000u && a < 0x02000000u) || (a >= 0x02ff0000u && a < 0x03000000u) || a >= 0x04000000u && a < 0x08000000u;
}
static void vcpu_insn(unsigned int cpu, void *ud) {
    uint32_t pc = (uint32_t)(uintptr_t)ud;
    if (pc == (uint32_t)tick_addr) { frame++; active = frame > frame_start && frame <= frame_end; }
    if (!active) { depth = 0; pending = 0; return; }
    if (pending) {
        pending = 0;
        if (g_hash_table_contains(func_starts, GUINT_TO_POINTER(pc & ~1u))) {
        npush++; if (depth > (int)maxdepth) maxdepth = depth; if (depth < 4096) { cstack[depth].ret = pending_ret; cstack[depth].callee = pc; cstack[depth].start = cyc; depth++; }
        }
    }
    int idx = pc_index(pc);
    Stat *s = idx >= 0 ? &stats[idx] : &total;
    s->insns++; cyc += W_INS; tagcost[cur_tag] += W_INS; WADD(W_INS);
    if (!tcm(pc)) {
        int wb = 0;
        if (!cache_access(&ic, pc, 1, 0, &wb)) { s->imiss++; cyc += W_IM; tagcost[cur_tag] += W_IM; WADD(W_IM); }
    }
}
static void vcpu_mem(unsigned int cpu, qemu_plugin_meminfo_t info, uint64_t vaddr, void *ud) {
    if (!active) return;
    uint32_t pc = (uint32_t)(uintptr_t)ud, a = (uint32_t)vaddr;
    int idx = pc_index(pc);
    Stat *s = idx >= 0 ? &stats[idx] : &total;
    int st = qemu_plugin_mem_is_store(info);
    if (st) s->stores++; else s->loads++;
    if (st && tag_lo && a >= tag_lo && a < tag_lo + 65536) cur_tag = a - tag_lo;
    if (a >= stk_lo && a < stk_hi && a < stk_min) { stk_min = a; stk_min_pc = pc; stk_min_frame = frame; }
    if (tcm(a)) return;
    int wb = 0;
    int in_stk = a >= stk_lo && a < stk_hi;
    if (in_stk) stk_acc++;
    if (st) { if (!cache_access(&dc, a, 0, 1, &wb)) { s->dwmiss++; cyc += W_DW; tagcost[cur_tag] += W_DW; WADD(W_DW); if (in_stk) stk_wmiss++; } }
    else { if (!cache_access(&dc, a, 1, 0, &wb)) { s->drmiss++; cyc += W_DR; tagcost[cur_tag] += W_DR; WADD(W_DR); if (in_stk) stk_rmiss++; } if (wb) { s->dwb++; cyc += W_WB; tagcost[cur_tag] += W_WB; WADD(W_WB); } }
}
static void tb_trans(qemu_plugin_id_t id, struct qemu_plugin_tb *tb) {
    size_t n = qemu_plugin_tb_n_insns(tb);
    for (size_t i = 0; i < n; i++) {
        struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, i);
        uint64_t pc = qemu_plugin_insn_vaddr(insn);
        qemu_plugin_register_vcpu_insn_exec_cb(insn, vcpu_insn, QEMU_PLUGIN_CB_NO_REGS, (void *)(uintptr_t)pc);
        qemu_plugin_register_vcpu_mem_cb(insn, vcpu_mem, QEMU_PLUGIN_CB_NO_REGS, QEMU_PLUGIN_MEM_RW, (void *)(uintptr_t)pc);
        size_t sz = qemu_plugin_insn_size(insn);
        const uint8_t *b = qemu_plugin_insn_data(insn);
        int call = 0;
        int arm = is_arm((uint32_t)pc);
        if (sz == 4 && arm) {
            uint32_t w = b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24;
            if ((w & 0x0f000000) == 0x0b000000 && (w >> 28) != 0xf) call = 1; /* ARM BL */
            else if ((w >> 25) == 0x7d) call = 1; /* ARM BLX imm */
            else if ((w & 0x0ffffff0) == 0x012fff30) call = 1; /* ARM BLX reg */
        } else if (sz == 4) {
            uint32_t w = b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24;
            uint16_t h0 = b[0] | b[1] << 8, h1 = b[2] | b[3] << 8;
            if ((h0 & 0xf800) == 0xf000 && ((h1 & 0xd000) == 0xd000 || (h1 & 0xd000) == 0xc000)) call = 1; /* thumb BL/BLX */
            (void)w;
        } else if (sz == 2) {
            uint16_t h = b[0] | b[1] << 8;
            if ((h & 0xff87) == 0x4780) call = 1; /* thumb BLX reg */
        }
        if (call) { ncalltr++; g_hash_table_add(ret_sites, GUINT_TO_POINTER((uint32_t)(pc + sz))); }
        if (g_hash_table_contains(ret_sites, GUINT_TO_POINTER((uint32_t)pc)))
            qemu_plugin_register_vcpu_insn_exec_cb(insn, vcpu_ret, QEMU_PLUGIN_CB_NO_REGS, (void *)(uintptr_t)pc);
        if (call) qemu_plugin_register_vcpu_insn_exec_cb(insn, vcpu_call, QEMU_PLUGIN_CB_NO_REGS, (void *)(uintptr_t)(pc + sz));
    }
}
static void at_exit(qemu_plugin_id_t id, void *p) {
    FILE *f = fopen(out, "w");
    fprintf(f, "frames %" PRIu64 "\n", frame);
    for (uint32_t i = 0; i < MAXPC + 0x4000; i++) {
        Stat *s = &stats[i];
        if (!s->insns && !s->loads && !s->stores) continue;
        uint32_t pc = i < 0x400000u ? 0x02000000u + i * 2 : 0x01ff0000u + (i - 0x400000u) * 2;
        fprintf(f, "%08x %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 "\n", pc, s->insns, s->imiss,
                s->drmiss, s->dwmiss, s->dwb, s->loads, s->stores);
    }
    GHashTableIter it; gpointer k, v;
    g_hash_table_iter_init(&it, incl_tab);
    while (g_hash_table_iter_next(&it, &k, &v)) { Incl *e = v; fprintf(f, "incl %08x %" PRIu64 " %" PRIu64 "\n", GPOINTER_TO_UINT(k), e->incl, e->calls); }
    g_hash_table_iter_init(&it, edge_tab);
    while (g_hash_table_iter_next(&it, &k, &v)) { Incl *e = v; uint64_t key = *(uint64_t *)k; fprintf(f, "edge %08x %08x %" PRIu64 " %" PRIu64 "\n", (uint32_t)(key >> 32), (uint32_t)key, e->incl, e->calls); }
    fprintf(f, "cyc %" PRIu64 "\n", cyc);
    for (uint32_t i = 0; i < MAXPC + 0x4000; i++) if (wcost[i]) { uint32_t pc = i < 0x400000u ? 0x02000000u + i * 2 : 0x01ff0000u + (i - 0x400000u) * 2; fprintf(f, "w %08x %" PRIu64 "\n", pc, wcost[i]); }
    for (int t = 0; t < 65536; t++) if (tagcost[t]) fprintf(f, "tag %d %" PRIu64 "\n", t, tagcost[t]);
    fprintf(stderr, "stack minpc %08x frame %lu\n", stk_min_pc, stk_min_frame); fprintf(stderr, "stack min %08x acc %lu rmiss %lu wmiss %lu\n", stk_min, stk_acc, stk_rmiss, stk_wmiss);
    fprintf(stderr, "push %lu pop %lu calltr %lu maxdepth %lu depth %d\n", npush, npop, ncalltr, maxdepth, depth);
    Stat *s = &total;
    fprintf(f, "other %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 "\n", s->insns, s->imiss, s->drmiss, s->dwmiss, s->dwb, s->loads, s->stores);
    fclose(f);
}
QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id, const qemu_info_t *info, int argc, char **argv) {
    int isize = 8192, dsize = 4096;
    for (int i = 0; i < argc; i++) {
        char *v = strchr(argv[i], '='); if (!v) continue; v++;
        if (!strncmp(argv[i], "tick=", 5)) tick_addr = strtoull(v, NULL, 0);
        else if (!strncmp(argv[i], "start=", 6)) frame_start = strtoull(v, NULL, 0);
        else if (!strncmp(argv[i], "end=", 4)) frame_end = strtoull(v, NULL, 0);
        else if (!strncmp(argv[i], "out=", 4)) out = strdup(v);
        else if (!strncmp(argv[i], "isize=", 6)) isize = atoi(v);
        else if (!strncmp(argv[i], "funcs=", 6)) { FILE *f = fopen(v, "r"); unsigned a; if (!func_starts) func_starts = g_hash_table_new(g_direct_hash, g_direct_equal); while (f && fscanf(f, "%x", &a) == 1) g_hash_table_add(func_starts, GUINT_TO_POINTER(a & ~1u)); if (f) fclose(f); }
        else if (!strncmp(argv[i], "rets=", 5)) { FILE *f = fopen(v, "r"); unsigned a; if (!ret_sites) ret_sites = g_hash_table_new(g_direct_hash, g_direct_equal); while (f && fscanf(f, "%x", &a) == 1) g_hash_table_add(ret_sites, GUINT_TO_POINTER(a)); if (f) fclose(f); }
        else if (!strncmp(argv[i], "arm=", 4)) { FILE *f = fopen(v, "r"); unsigned a, b; while (f && narm < 4096 && fscanf(f, "%x %x", &a, &b) == 2) { arm_lo[narm] = a; arm_hi[narm++] = b; } if (f) fclose(f); }
        else if (!strncmp(argv[i], "wlo=", 4)) wlo = strtoul(v, NULL, 0);
        else if (!strncmp(argv[i], "whi=", 4)) whi = strtoul(v, NULL, 0);
        else if (!strncmp(argv[i], "tag=", 4)) tag_lo = strtoul(v, NULL, 0);
        else if (!strncmp(argv[i], "dsize=", 6)) dsize = atoi(v);
        else if (!strncmp(argv[i], "freelo=", 7)) free_lo = strtoul(v, NULL, 0);
        else if (!strncmp(argv[i], "freehi=", 7)) free_hi = strtoul(v, NULL, 0);
        else if (!strncmp(argv[i], "stklo=", 6)) stk_lo = strtoul(v, NULL, 0);
        else if (!strncmp(argv[i], "stkhi=", 6)) stk_hi = strtoul(v, NULL, 0);
    }
    ic.sets = isize / LINE / WAYS; dc.sets = dsize / LINE / WAYS;
    stats = calloc(MAXPC + 0x8000, sizeof(Stat)); tagcost = calloc(65536, sizeof(uint64_t)); wcost = calloc(MAXPC + 0x8000, sizeof(uint64_t));
    incl_tab = g_hash_table_new(g_direct_hash, g_direct_equal);
    if (!ret_sites) ret_sites = g_hash_table_new(g_direct_hash, g_direct_equal);
    if (!func_starts) func_starts = g_hash_table_new(g_direct_hash, g_direct_equal);
    edge_tab = g_hash_table_new(g_int64_hash, g_int64_equal);
    active = tick_addr == 0;
    qemu_plugin_register_vcpu_tb_trans_cb(id, tb_trans);
    qemu_plugin_register_atexit_cb(id, at_exit, NULL);
    return 0;
}
