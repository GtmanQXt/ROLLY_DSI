/* per-frame instruction counts: args tick=0xADDR out=file */
#include <glib.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <qemu-plugin.h>
QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;
static uint64_t tick_addr, count, last; static const char *out = "pf.out";
static FILE *f;
static void on_tick(unsigned int cpu, void *ud) { fprintf(f, "%" PRIu64 "\n", count - last); last = count; }
static void tb_exec(unsigned int cpu, void *ud) { count += (uintptr_t)ud; }
static void tb_trans(qemu_plugin_id_t id, struct qemu_plugin_tb *tb) {
    size_t n = qemu_plugin_tb_n_insns(tb);
    qemu_plugin_register_vcpu_tb_exec_cb(tb, tb_exec, QEMU_PLUGIN_CB_NO_REGS, (void *)(uintptr_t)n);
    for (size_t i = 0; i < n; i++) {
        struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, i);
        if (qemu_plugin_insn_vaddr(insn) == tick_addr)
            qemu_plugin_register_vcpu_insn_exec_cb(insn, on_tick, QEMU_PLUGIN_CB_NO_REGS, NULL);
    }
}
static void at_exit(qemu_plugin_id_t id, void *p) { fclose(f); }
QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id, const qemu_info_t *info, int argc, char **argv) {
    for (int i = 0; i < argc; i++) {
        char *v = strchr(argv[i], '='); if (!v) continue; v++;
        if (!strncmp(argv[i], "tick=", 5)) tick_addr = strtoull(v, NULL, 0);
        else if (!strncmp(argv[i], "out=", 4)) out = strdup(v);
    }
    f = fopen(out, "w");
    qemu_plugin_register_vcpu_tb_trans_cb(id, tb_trans);
    qemu_plugin_register_atexit_cb(id, at_exit, NULL);
    return 0;
}
