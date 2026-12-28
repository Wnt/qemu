/*
 * HP "neptune" SoC (Color LaserJet MFP M477) bring-up I/O device.
 *
 * One device, three MMIO windows:
 *  - catch-all logger over 0xE0000000-0xEFFFFFFF and 0xF8000000-0xFFFFFFFF
 *    (mapped by the board at low priority, so real models overlay it);
 *  - the trace/postcode port page 0xE0400000 (code 0xE04002C4, tag
 *    0xE0400284, value 0xE0400244), mapped at normal priority.
 *
 * Every access produces one log line. Reads are answered from a rule table
 * loaded from a text file (property "rules"). Registers are big-endian as
 * the firmware sees them (DEVICE_BIG_ENDIAN): a 32-bit LDR/STR of value V
 * by the BE8 guest is logged as V.
 *
 * Log lines (one per event, fields space separated, tag first):
 *   TRACE icount=N pc=0x.. lr=0x.. reg=code|tag|value addr=0x.. size=S val=0x..
 *   MMIO  icount=N pc=0x.. lr=0x.. op=R|W addr=0x.. size=S val=0x.. rule=K
 *   STALL pc=0x.. addr=0x.. last_value=0x.. icount=N reads=N lr=0x..
 *   FAULT icount=N pc=0x.. lr=0x.. type=T far=0x.. fsr=0x.. cpsr=0x..
 *   INFO  free text
 * icount is the virtual instruction count (-icount), or "-" without icount.
 *
 * Rule file format: see
 * hpn_parse_rules below.
 *
 * No host time is used. All guest-visible state has vmstate.
 *
 * Heartbeat (property "heartbeat-ns", default 1 ms of virtual time, 0 = off;
 * only with -icount): a QEMU_CLOCK_VIRTUAL timer on a fixed grid (multiples
 * of the period) whose callback does nothing but re-arm itself. It changes
 * no guest-visible state; it only bounds the icount slice. Without any
 * armed virtual timer the slice is INT32_MAX instructions
 * (accel/tcg/tcg-accel-ops-icount.c icount_get_limit). In rr=record the
 * vCPU holds the replay mutex for a whole slice (icount_prepare_for_run..
 * icount_process_data) and the main loop needs it after every poll,
 * so QMP, gdbstub and chardev
 * work waited up to a whole slice: minutes during MMIO-bound busy-waits.
 * The heartbeat also gives record mode an event at least every period.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "qemu/module.h"
#include "hw/core/sysbus.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/cpu.h"
#include "migration/vmstate.h"
#include "accel/tcg/cpu-loop.h"
#include "tcg/insn-start-words.h"
#include "exec/icount.h"
#include "exec/target_page.h"
#include "system/runstate.h"
#include "system/tcg.h"
#include "qemu/timer.h"
#include "target/arm/cpu.h"
#include "hw/arm/hp-neptune-io.h"

enum {
    HPN_R_ECHO,
    HPN_R_CONST,
    HPN_R_SEQ,
    HPN_R_BITSET,
    HPN_R_BITCLR,
};

static const char *const hpn_rule_names[] = {
    [HPN_R_ECHO] = "echo",
    [HPN_R_CONST] = "const",
    [HPN_R_SEQ] = "seq",
    [HPN_R_BITSET] = "bitset",
    [HPN_R_BITCLR] = "bitclr",
};

struct HPNRule {
    uint32_t lo, hi;        /* inclusive word-address range */
    int kind;
    uint32_t value;         /* const value / echo + bit* initial value */
    uint32_t mask;          /* bitset/bitclr mask */
    uint32_t n;             /* bitset/bitclr: reads before the change */
    bool rearm;             /* a write restarts the read counter */
    bool loop;              /* seq: wrap around instead of holding */
    uint32_t *seq;
    uint32_t nseq;
};

/* ------------------------------------------------------------------ */
/* logging helpers                                                     */

static FILE *hpn_log(HPNeptuneIOState *s)
{
    return s->log ? s->log : stderr;
}

/*
 * Log buffering.  With -icount the log file is block-buffered (2 MiB) and
 * flushed every HPN_LOG_FLUSH_LINES lines (so a flush always ends at a line
 * end: the buffer never fills mid-line), at every heartbeat (1 ms of
 * virtual time), whenever the VM stops (gdb/QMP stop, so a harness that
 * reads the log at a stop sees everything), after every INFO line (so the
 * start-up lines are on disk before the VM first runs: restore proofs
 * take the log size there), at an exit request and at exit().  Line buffering cost one write(2) per MMIO line: up to a third of
 * the vCPU thread's time in MMIO-heavy stretches (a rule-fed poll writes a
 * line per read).  Without -icount the log stays line-buffered.
 */
#define HPN_LOG_BUF_SIZE    (2 << 20)
#define HPN_LOG_FLUSH_LINES 4096

static void hpn_log_flush(HPNeptuneIOState *s)
{
    if (s->log_buffered) {
        fflush(s->log);
        s->log_lines = 0;
    }
}

static void hpn_log_line(HPNeptuneIOState *s)
{
    if (s->log_buffered && ++s->log_lines >= HPN_LOG_FLUSH_LINES) {
        hpn_log_flush(s);
    }
}

static void hpn_log_vm_state(void *opaque, bool running, RunState state)
{
    if (!running) {
        hpn_log_flush(opaque);
    }
}

static void hpn_fmt_icount(char *buf, size_t len)
{
    if (icount_enabled()) {
        snprintf(buf, len, "%" PRId64, icount_get_raw());
    } else {
        snprintf(buf, len, "-");
    }
}

/*
 * Exact guest PC of the instruction doing the current I/O access.
 * cputlb's io_prepare() stores the host return address in mem_io_pc; the
 * unwind data of that host PC gives the guest PC (data[0]; only the page
 * offset with CF_PCREL, in which case env->regs[15] holds the TB's page).
 * Does not modify CPU state (unlike cpu_restore_state, which would also
 * adjust icount).
 */
static void hpn_get_pc(uint32_t *pc, uint32_t *lr)
{
    CPUState *cs = current_cpu;
    uint64_t data[INSN_START_WORDS];

    if (!cs) {
        *pc = 0xffffffff;
        *lr = 0xffffffff;
        return;
    }
    CPUARMState *env = cpu_env(cs);
    uint32_t cur = env->regs[15];

    *lr = env->regs[14];
    if (tcg_enabled() && cs->mem_io_pc &&
        cpu_unwind_state_data(cs, cs->mem_io_pc, data)) {
        uint32_t mask = (uint32_t)qemu_target_page_mask();
        if ((data[0] & mask) == 0) {
            *pc = (cur & mask) | (uint32_t)data[0];
        } else {
            *pc = (uint32_t)data[0];
        }
    } else {
        *pc = cur;
    }
}

void hp_neptune_io_info(HPNeptuneIOState *s, const char *fmt, ...)
{
    va_list ap;
    FILE *f = hpn_log(s);

    fputs("INFO ", f);
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    /* rare (start-up, reset requests): written out at once */
    hpn_log_flush(s);
}

static void hpn_request_exit(HPNeptuneIOState *s, int code)
{
    if (s->exiting) {
        return;
    }
    s->exiting = true;
    fflush(hpn_log(s));
    qemu_system_shutdown_request_with_code(SHUTDOWN_CAUSE_GUEST_SHUTDOWN,
                                           code);
    if (current_cpu) {
        cpu_exit(current_cpu);
    }
}

void hp_neptune_io_log_line(HPNeptuneIOState *s, const char *line)
{
    FILE *f = hpn_log(s);

    fputs(line, f);
    fputc('\n', f);
    /* rare (fault-stop reports): written out at once */
    hpn_log_flush(s);
}

void hp_neptune_io_log_fault(HPNeptuneIOState *s, const char *kind,
                             uint32_t pc, uint32_t lr, uint32_t far,
                             uint32_t fsr, uint32_t cpsr)
{
    char ic[32];

    if (s->exiting) {
        return;
    }
    hpn_fmt_icount(ic, sizeof(ic));
    fprintf(hpn_log(s),
            "FAULT icount=%s pc=0x%08x lr=0x%08x type=%s far=0x%08x "
            "fsr=0x%08x cpsr=0x%08x\n", ic, pc, lr, kind, far, fsr, cpsr);
    hpn_log_line(s);
    if (s->fault_exit) {
        hpn_request_exit(s, HPN_EXIT_FAULT);
    }
}

/* ------------------------------------------------------------------ */
/* rule table                                                          */

static HPNRule *hpn_find_rule(HPNeptuneIOState *s, uint32_t waddr)
{
    /* last matching rule wins */
    for (int i = (int)s->nrules - 1; i >= 0; i--) {
        HPNRule *r = &s->rules[i];
        if (waddr >= r->lo && waddr <= r->hi) {
            return r;
        }
    }
    return s->default_rule;
}

static bool hpn_parse_u32(const char *tok, uint32_t *out)
{
    char *end;
    unsigned long long v;

    errno = 0;
    v = strtoull(tok, &end, 0);
    if (errno || end == tok || *end || v > UINT32_MAX) {
        return false;
    }
    *out = v;
    return true;
}

static bool hpn_parse_range(const char *tok, uint32_t *lo, uint32_t *hi)
{
    g_autofree char *copy = g_strdup(tok);
    char *dash = strchr(copy, '-');

    if (dash) {
        *dash = '\0';
        if (!hpn_parse_u32(copy, lo) || !hpn_parse_u32(dash + 1, hi)) {
            return false;
        }
    } else {
        if (!hpn_parse_u32(copy, lo)) {
            return false;
        }
        *hi = *lo;
    }
    *lo &= ~3u;
    *hi &= ~3u;
    return *lo <= *hi;
}

/*
 * Rule file: one rule per line, '#' starts a comment, tokens separated by
 * blanks. Numbers are C literals (0x.., decimal). ADDR is one address or
 * an inclusive range LO-HI; rules apply per 4-byte word (each word in a
 * range has its own state). The last matching rule wins.
 *
 *   const  ADDR VALUE                 reads return VALUE (writes are kept
 *                                     for nothing but the log)
 *   echo   ADDR [INIT]                reads return the last written value,
 *                                     INIT (default 0) before any write
 *   seq    ADDR V1 V2 ... [hold|loop] successive reads return V1, V2, ...;
 *                                     after the end: hold the last (default)
 *                                     or loop
 *   bitset ADDR MASK N [INIT] [rearm] reads return the echo value with MASK
 *                                     clear for the first N reads, then set
 *   bitclr ADDR MASK N [INIT] [rearm] same, MASK set first, then clear
 *   default echo | default const VALUE
 *                                     rule for words matched by no line
 *                                     (built-in default: echo, INIT 0)
 * "rearm": a guest write to the word restarts its read counter (and the
 * seq position). seq also accepts "rearm".
 */
static bool hpn_parse_rules(HPNeptuneIOState *s, const char *path,
                            Error **errp)
{
    g_autofree char *text = NULL;
    g_autoptr(GError) gerr = NULL;
    g_auto(GStrv) lines = NULL;
    GArray *rules = g_array_new(false, true, sizeof(HPNRule));
    HPNRule def = { .kind = HPN_R_ECHO };
    bool have_def = false;

    if (!g_file_get_contents(path, &text, NULL, &gerr)) {
        error_setg(errp, "hp-neptune-io: cannot read rules '%s': %s",
                   path, gerr->message);
        g_array_free(rules, true);
        return false;
    }
    lines = g_strsplit(text, "\n", -1);
    for (int ln = 0; lines[ln]; ln++) {
        char *hash = strchr(lines[ln], '#');
        g_auto(GStrv) tok = NULL;
        int nt = 0;
        HPNRule r = { 0 };
        int i;

        if (hash) {
            *hash = '\0';
        }
        g_strdelimit(lines[ln], "\t\r,", ' ');
        tok = g_strsplit(g_strstrip(lines[ln]), " ", -1);
        /* compact away empty tokens from repeated blanks */
        for (i = 0; tok[i]; i++) {
            if (*tok[i]) {
                char *t = tok[i];
                tok[i] = NULL;
                tok[nt++] = t;
            } else {
                g_free(tok[i]);
                tok[i] = NULL;
            }
        }
        if (nt == 0) {
            continue;
        }
#define BAD() do { \
        error_setg(errp, "hp-neptune-io: %s:%d: bad rule", path, ln + 1); \
        goto fail; } while (0)

        if (!strcmp(tok[0], "default")) {
            if (nt == 2 && !strcmp(tok[1], "echo")) {
                def.kind = HPN_R_ECHO;
            } else if (nt == 3 && !strcmp(tok[1], "const") &&
                       hpn_parse_u32(tok[2], &def.value)) {
                def.kind = HPN_R_CONST;
            } else {
                BAD();
            }
            have_def = true;
            continue;
        }
        if (nt < 2 || !hpn_parse_range(tok[1], &r.lo, &r.hi)) {
            BAD();
        }
        if (!strcmp(tok[0], "const")) {
            r.kind = HPN_R_CONST;
            if (nt != 3 || !hpn_parse_u32(tok[2], &r.value)) {
                BAD();
            }
        } else if (!strcmp(tok[0], "echo")) {
            r.kind = HPN_R_ECHO;
            if (nt > 3 || (nt == 3 && !hpn_parse_u32(tok[2], &r.value))) {
                BAD();
            }
        } else if (!strcmp(tok[0], "seq")) {
            GArray *vals = g_array_new(false, false, sizeof(uint32_t));
            r.kind = HPN_R_SEQ;
            for (i = 2; i < nt; i++) {
                uint32_t v;
                if (!strcmp(tok[i], "hold")) {
                    r.loop = false;
                } else if (!strcmp(tok[i], "loop")) {
                    r.loop = true;
                } else if (!strcmp(tok[i], "rearm")) {
                    r.rearm = true;
                } else if (hpn_parse_u32(tok[i], &v)) {
                    g_array_append_val(vals, v);
                } else {
                    g_array_free(vals, true);
                    BAD();
                }
            }
            if (vals->len == 0) {
                g_array_free(vals, true);
                BAD();
            }
            r.nseq = vals->len;
            r.seq = (uint32_t *)g_array_free(vals, false);
        } else if (!strcmp(tok[0], "bitset") || !strcmp(tok[0], "bitclr")) {
            r.kind = !strcmp(tok[0], "bitset") ? HPN_R_BITSET : HPN_R_BITCLR;
            if (nt < 4 || !hpn_parse_u32(tok[2], &r.mask) ||
                !hpn_parse_u32(tok[3], &r.n)) {
                BAD();
            }
            for (i = 4; i < nt; i++) {
                if (!strcmp(tok[i], "rearm")) {
                    r.rearm = true;
                } else if (!hpn_parse_u32(tok[i], &r.value)) {
                    BAD();
                }
            }
        } else {
            BAD();
        }
#undef BAD
        g_array_append_val(rules, r);
    }
    s->nrules = rules->len;
    s->rules = (HPNRule *)g_array_free(rules, false);
    if (have_def) {
        *s->default_rule = def;
    }
    return true;

fail:
    for (guint k = 0; k < rules->len; k++) {
        g_free(g_array_index(rules, HPNRule, k).seq);
    }
    g_array_free(rules, true);
    return false;
}

/* ------------------------------------------------------------------ */
/* word state                                                          */

static HPNWord *hpn_word(HPNeptuneIOState *s, uint32_t waddr)
{
    gpointer p = g_hash_table_lookup(s->index, GUINT_TO_POINTER(waddr));
    HPNWord *w;
    HPNRule *r;

    if (p) {
        return &s->words[GPOINTER_TO_UINT(p) - 1];
    }
    if ((uint32_t)s->nwords == s->words_cap) {
        s->words_cap = s->words_cap ? s->words_cap * 2 : 256;
        s->words = g_renew(HPNWord, s->words, s->words_cap);
    }
    w = &s->words[s->nwords++];
    memset(w, 0, sizeof(*w));
    w->addr = waddr;
    r = hpn_find_rule(s, waddr);
    if (r->kind != HPN_R_CONST && r->kind != HPN_R_SEQ) {
        w->value = r->value;
    }
    g_hash_table_insert(s->index, GUINT_TO_POINTER(waddr),
                        GUINT_TO_POINTER((guint)s->nwords));
    return w;
}

bool hp_neptune_io_peek(HPNeptuneIOState *s, uint32_t addr, uint32_t *val)
{
    gpointer p = g_hash_table_lookup(s->index, GUINT_TO_POINTER(addr & ~3u));

    if (!p) {
        return false;
    }
    *val = s->words[GPOINTER_TO_UINT(p) - 1].value;
    return true;
}

static uint32_t hpn_word_read(HPNeptuneIOState *s, HPNWord *w, HPNRule *r)
{
    uint32_t v;

    switch (r->kind) {
    case HPN_R_CONST:
        v = r->value;
        break;
    case HPN_R_SEQ:
        if (w->seq_idx < r->nseq) {
            v = r->seq[w->seq_idx];
        } else if (r->loop) {
            v = r->seq[w->seq_idx % r->nseq];
        } else {
            v = r->seq[r->nseq - 1];
        }
        if (w->seq_idx < UINT32_MAX) {
            w->seq_idx++;
        }
        break;
    case HPN_R_BITSET:
        v = w->reads < r->n ? (w->value & ~r->mask) : (w->value | r->mask);
        break;
    case HPN_R_BITCLR:
        v = w->reads < r->n ? (w->value | r->mask) : (w->value & ~r->mask);
        break;
    case HPN_R_ECHO:
    default:
        v = w->value;
        break;
    }
    if (w->reads < UINT32_MAX) {
        w->reads++;
    }
    return v;
}

/* ------------------------------------------------------------------ */
/* poll / stall detector                                               */

static void hpn_poll_read(HPNeptuneIOState *s, uint32_t pc, uint32_t lr,
                          uint32_t addr, uint32_t val)
{
    HPNPoll *p = NULL;
    uint32_t i;

    if (!s->stall_threshold) {
        return;
    }
    s->rmw_valid = 0;
    for (i = 0; i < s->npolls; i++) {
        if (s->polls[i].pc == pc && s->polls[i].addr == addr) {
            p = &s->polls[i];
            break;
        }
    }
    if (!p) {
        if (s->npolls < HPN_POLL_SLOTS) {
            p = &s->polls[s->npolls++];
        } else {
            /* evict the slot with the lowest count */
            p = &s->polls[0];
            for (i = 1; i < HPN_POLL_SLOTS; i++) {
                if (s->polls[i].count < p->count) {
                    p = &s->polls[i];
                }
            }
        }
        memset(p, 0, sizeof(*p));
        p->pc = pc;
        p->addr = addr;
    }
    p->last_value = val;
    s->rmw_pc = pc;
    s->rmw_addr = addr;
    s->rmw_valid = 1;
    if (p->count < UINT32_MAX) {
        p->count++;
    }
    if (p->count > s->stall_threshold && !p->reported) {
        char ic[32];

        p->reported = 1;
        hpn_fmt_icount(ic, sizeof(ic));
        fprintf(hpn_log(s),
                "STALL pc=0x%08x addr=0x%08x last_value=0x%08x icount=%s "
                "reads=%u lr=0x%08x\n", pc, addr, val, ic, p->count, lr);
        hpn_log_line(s);
        if (s->stall_exit) {
            hpn_request_exit(s, HPN_EXIT_STALL);
        }
    }
}

/*
 * A write to address W resets every poll counter on a different address,
 * except a read-modify-write: a write to the address of the immediately
 * preceding device access (a read of W) is neither progress nor a poll, so
 * it takes back that read's count and resets nothing. Without this, a
 * shared RMW helper is reported instead of the real poll.
 */
static void hpn_poll_write(HPNeptuneIOState *s, uint32_t addr)
{
    uint32_t i, k = 0;

    if (s->rmw_valid && s->rmw_addr == addr) {
        s->rmw_valid = 0;
        for (i = 0; i < s->npolls; i++) {
            if (s->polls[i].pc == s->rmw_pc && s->polls[i].addr == addr &&
                s->polls[i].count > 0 && !s->polls[i].reported) {
                s->polls[i].count--;
                break;
            }
        }
        return;
    }
    s->rmw_valid = 0;
    for (i = 0; i < s->npolls; i++) {
        if (s->polls[i].addr == addr) {
            s->polls[k++] = s->polls[i];
        }
    }
    s->npolls = k;
}

/* ------------------------------------------------------------------ */
/* MMIO                                                                */

static const char *hpn_trace_reg(uint32_t addr)
{
    switch (addr) {
    case HPN_TRACE_CODE:
        return "code";
    case HPN_TRACE_TAG:
        return "tag";
    case HPN_TRACE_VALUE:
        return "value";
    default:
        return NULL;
    }
}

static unsigned hpn_shift(uint32_t addr, unsigned size)
{
    /* big-endian byte lanes within the 32-bit word */
    return (4 - size - (addr & 3)) * 8;
}

static uint64_t hpn_read(HPNeptuneIOState *s, uint32_t addr, unsigned size)
{
    uint32_t waddr = addr & ~3u;
    HPNRule *r = hpn_find_rule(s, waddr);
    HPNWord *w = hpn_word(s, waddr);
    uint32_t word = hpn_word_read(s, w, r);
    uint32_t val, pc, lr;
    char ic[32];

    if (size == 4) {
        val = word;
    } else {
        val = (word >> hpn_shift(addr, size)) & ((1u << (size * 8)) - 1);
    }
    if (s->exiting) {
        return val;
    }
    hpn_get_pc(&pc, &lr);
    hpn_fmt_icount(ic, sizeof(ic));
    fprintf(hpn_log(s),
            "MMIO icount=%s pc=0x%08x lr=0x%08x op=R addr=0x%08x size=%u "
            "val=0x%0*x rule=%s\n", ic, pc, lr, addr, size, size * 2, val,
            hpn_rule_names[r->kind]);
    hpn_log_line(s);
    hpn_poll_read(s, pc, lr, addr, val);
    return val;
}

static void hpn_write(HPNeptuneIOState *s, uint32_t addr, uint64_t value,
                      unsigned size)
{
    uint32_t waddr = addr & ~3u;
    HPNRule *r = hpn_find_rule(s, waddr);
    HPNWord *w = hpn_word(s, waddr);
    uint32_t val = value;
    uint32_t pc, lr;
    const char *treg = hpn_trace_reg(addr);
    char ic[32];

    if (size == 4) {
        w->value = val;
    } else {
        unsigned sh = hpn_shift(addr, size);
        uint32_t m = ((1u << (size * 8)) - 1) << sh;
        w->value = (w->value & ~m) | ((val << sh) & m);
    }
    w->written = 1;
    if (r->rearm) {
        w->reads = 0;
        w->seq_idx = 0;
    }
    /*
     * A trace-port write is the firmware logging a postcode, not progress:
     * stage 2 logs one per iteration of its poll on 0xE2402404, so
     * letting it reset the poll counters hid that stall from the detector.
     */
    if (!treg) {
        hpn_poll_write(s, addr);
    }
    if (s->exiting) {
        return;
    }
    hpn_get_pc(&pc, &lr);
    hpn_fmt_icount(ic, sizeof(ic));
    if (treg) {
        fprintf(hpn_log(s),
                "TRACE icount=%s pc=0x%08x lr=0x%08x reg=%s addr=0x%08x "
                "size=%u val=0x%0*x\n", ic, pc, lr, treg, addr, size,
                size * 2, val);
        hpn_log_line(s);
    } else {
        fprintf(hpn_log(s),
                "MMIO icount=%s pc=0x%08x lr=0x%08x op=W addr=0x%08x size=%u "
                "val=0x%0*x rule=%s\n", ic, pc, lr, addr, size, size * 2, val,
                hpn_rule_names[r->kind]);
        hpn_log_line(s);
    }
}

#define HPN_OPS(name, base)                                                 \
static uint64_t hpn_##name##_read(void *opaque, hwaddr off, unsigned size)  \
{                                                                           \
    return hpn_read(opaque, (uint32_t)((base) + off), size);                \
}                                                                           \
static void hpn_##name##_write(void *opaque, hwaddr off, uint64_t v,        \
                               unsigned size)                               \
{                                                                           \
    hpn_write(opaque, (uint32_t)((base) + off), v, size);                   \
}                                                                           \
static const MemoryRegionOps hpn_##name##_ops = {                           \
    .read = hpn_##name##_read,                                              \
    .write = hpn_##name##_write,                                            \
    .endianness = DEVICE_BIG_ENDIAN,                                        \
    .valid.min_access_size = 1,                                             \
    .valid.max_access_size = 8,                                             \
    .impl.min_access_size = 1,                                              \
    .impl.max_access_size = 4,                                              \
};

HPN_OPS(lo, HPN_IO_LO_BASE)
HPN_OPS(hi, HPN_IO_HI_BASE)
HPN_OPS(trace, HPN_IO_TRACE_BASE)

/* ------------------------------------------------------------------ */
/* QOM / vmstate                                                       */

static void hpn_rebuild_index(HPNeptuneIOState *s)
{
    g_hash_table_remove_all(s->index);
    for (int32_t i = 0; i < s->nwords; i++) {
        g_hash_table_insert(s->index, GUINT_TO_POINTER(s->words[i].addr),
                            GUINT_TO_POINTER((guint)(i + 1)));
    }
}

static int hpn_pre_load(void *opaque)
{
    HPNeptuneIOState *s = opaque;

    g_free(s->words);
    s->words = NULL;
    s->nwords = 0;
    s->words_cap = 0;
    return 0;
}

/* arm the heartbeat at the next multiple of its period after now */
static void hpn_heartbeat_arm(HPNeptuneIOState *s)
{
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    int64_t p = s->heartbeat_ns;

    timer_mod(s->heartbeat, (now / p + 1) * p);
}

static void hpn_heartbeat_cb(void *opaque)
{
    HPNeptuneIOState *s = opaque;

    hpn_log_flush(s);
    hpn_heartbeat_arm(s);
}

static int hpn_post_load(void *opaque, int version_id)
{
    HPNeptuneIOState *s = opaque;

    if (s->nwords < 0 || s->npolls > HPN_POLL_SLOTS) {
        return -EINVAL;
    }
    s->words_cap = s->nwords;
    hpn_rebuild_index(s);
    /* a stream without the heartbeat subsection (older snapshot) */
    if (s->heartbeat && !timer_pending(s->heartbeat)) {
        hpn_heartbeat_arm(s);
    }
    return 0;
}

static bool hpn_heartbeat_needed(void *opaque)
{
    HPNeptuneIOState *s = opaque;

    return s->heartbeat != NULL;
}

static const VMStateDescription vmstate_hpn_heartbeat = {
    .name = "hp-neptune-io/heartbeat",
    .version_id = 1,
    .minimum_version_id = 1,
    .needed = hpn_heartbeat_needed,
    .fields = (const VMStateField[]) {
        VMSTATE_TIMER_PTR(heartbeat, HPNeptuneIOState),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription vmstate_hpn_word = {
    .name = "hp-neptune-io/word",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(addr, HPNWord),
        VMSTATE_UINT32(value, HPNWord),
        VMSTATE_UINT32(reads, HPNWord),
        VMSTATE_UINT32(seq_idx, HPNWord),
        VMSTATE_UINT32(written, HPNWord),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription vmstate_hpn_poll = {
    .name = "hp-neptune-io/poll",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(pc, HPNPoll),
        VMSTATE_UINT32(addr, HPNPoll),
        VMSTATE_UINT32(count, HPNPoll),
        VMSTATE_UINT32(last_value, HPNPoll),
        VMSTATE_UINT32(reported, HPNPoll),
        VMSTATE_END_OF_LIST()
    }
};

static const VMStateDescription vmstate_hpn = {
    .name = TYPE_HP_NEPTUNE_IO,
    .version_id = 1,
    .minimum_version_id = 1,
    .pre_load = hpn_pre_load,
    .post_load = hpn_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_INT32(nwords, HPNeptuneIOState),
        VMSTATE_STRUCT_VARRAY_ALLOC(words, HPNeptuneIOState, nwords, 1,
                                    vmstate_hpn_word, HPNWord),
        VMSTATE_UINT32(npolls, HPNeptuneIOState),
        VMSTATE_STRUCT_ARRAY(polls, HPNeptuneIOState, HPN_POLL_SLOTS, 1,
                             vmstate_hpn_poll, HPNPoll),
        VMSTATE_UINT32(rmw_pc, HPNeptuneIOState),
        VMSTATE_UINT32(rmw_addr, HPNeptuneIOState),
        VMSTATE_UINT32(rmw_valid, HPNeptuneIOState),
        VMSTATE_END_OF_LIST()
    },
    .subsections = (const VMStateDescription * const []) {
        &vmstate_hpn_heartbeat,
        NULL
    }
};

static void hpn_reset(DeviceState *dev)
{
    HPNeptuneIOState *s = HP_NEPTUNE_IO(dev);

    s->nwords = 0;
    s->npolls = 0;
    s->rmw_valid = 0;
    g_hash_table_remove_all(s->index);
    if (s->heartbeat) {
        hpn_heartbeat_arm(s);
    }
}

static void hpn_realize(DeviceState *dev, Error **errp)
{
    HPNeptuneIOState *s = HP_NEPTUNE_IO(dev);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);

    if (s->log_path && *s->log_path) {
        s->log = fopen(s->log_path, "w");
        if (!s->log) {
            error_setg_errno(errp, errno, "hp-neptune-io: cannot open log '%s'",
                             s->log_path);
            return;
        }
        if (icount_enabled() && s->heartbeat_ns) {
            /* block-buffered, flushed at line ends: see hpn_log_line() */
            setvbuf(s->log, NULL, _IOFBF, HPN_LOG_BUF_SIZE);
            s->log_buffered = true;
            /*
             * Before any other handler on a stop (they run in decreasing
             * priority then), e.g. the gdbstub's, which reports the stop
             * to the debugger: a harness reading the log after the stop
             * reply must find it complete.
             */
            qemu_add_vm_change_state_handler_prio(hpn_log_vm_state, s,
                                                  INT_MAX);
        } else {
            /* line buffered: a reader tailing the log sees complete lines */
            setvbuf(s->log, NULL, _IOLBF, 1 << 16);
        }
    }
    s->default_rule = g_new0(HPNRule, 1);
    s->default_rule->kind = HPN_R_ECHO;
    if (s->rules_path && *s->rules_path &&
        !hpn_parse_rules(s, s->rules_path, errp)) {
        return;
    }
    s->index = g_hash_table_new(g_direct_hash, g_direct_equal);

    memory_region_init_io(&s->lo, OBJECT(s), &hpn_lo_ops, s,
                          "hp-neptune-io.lo", HPN_IO_LO_SIZE);
    memory_region_init_io(&s->hi, OBJECT(s), &hpn_hi_ops, s,
                          "hp-neptune-io.hi", HPN_IO_HI_SIZE);
    memory_region_init_io(&s->trace, OBJECT(s), &hpn_trace_ops, s,
                          "hp-neptune-io.trace", HPN_IO_TRACE_SIZE);
    sysbus_init_mmio(sbd, &s->lo);
    sysbus_init_mmio(sbd, &s->hi);
    sysbus_init_mmio(sbd, &s->trace);

    if (s->heartbeat_ns && icount_enabled()) {
        s->heartbeat = timer_new_ns(QEMU_CLOCK_VIRTUAL, hpn_heartbeat_cb, s);
    }

    hp_neptune_io_info(s, "hp-neptune-io rules=%s nrules=%u default=%s "
                       "stall-threshold=%u stall-exit=%d fault-exit=%d",
                       s->rules_path ? s->rules_path : "-", s->nrules,
                       hpn_rule_names[s->default_rule->kind],
                       s->stall_threshold, s->stall_exit, s->fault_exit);
}

static const Property hpn_properties[] = {
    DEFINE_PROP_STRING("log", HPNeptuneIOState, log_path),
    DEFINE_PROP_STRING("rules", HPNeptuneIOState, rules_path),
    DEFINE_PROP_UINT32("stall-threshold", HPNeptuneIOState, stall_threshold,
                       10000),
    DEFINE_PROP_BOOL("stall-exit", HPNeptuneIOState, stall_exit, false),
    DEFINE_PROP_BOOL("fault-exit", HPNeptuneIOState, fault_exit, false),
    DEFINE_PROP_UINT64("heartbeat-ns", HPNeptuneIOState, heartbeat_ns,
                       1000000),
};

static void hpn_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = hpn_realize;
    dc->vmsd = &vmstate_hpn;
    device_class_set_legacy_reset(dc, hpn_reset);
    device_class_set_props(dc, hpn_properties);
    dc->user_creatable = false;
}

static const TypeInfo hpn_info = {
    .name = TYPE_HP_NEPTUNE_IO,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(HPNeptuneIOState),
    .class_init = hpn_class_init,
};

static void hpn_register_types(void)
{
    type_register_static(&hpn_info);
}

type_init(hpn_register_types)
