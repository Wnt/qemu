/*
 * HP "neptune" SoC (Color LaserJet MFP M477): the Conexant "Scorpio" fax
 * modem behind the fax serial interface (hw/misc/hp-neptune-faxspi.c) and
 * its phone line. See hw/misc/hp-neptune-scorpio.c for the model.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#ifndef HW_MISC_HP_NEPTUNE_SCORPIO_H
#define HW_MISC_HP_NEPTUNE_SCORPIO_H

#include "qemu/timer.h"
#include "hw/core/irq.h"
#include "migration/vmstate.h"

#define HPN_SCORPIO_NREGS       0x40    /* 0x00-0x1f DSP, 0x20-0x3f GCS */
#define HPN_SCORPIO_RAM_WORDS   0x2000
#define HPN_SCORPIO_CCODE_SIZE  0x10000 /* controller code/data, bytes */
#define HPN_SCORPIO_DCODE_SIZE  0x20000 /* DSP code, 2 bytes per half word */
#define HPN_SCORPIO_DAA_REGS    0x80    /* SSD and LSD register files */
#define HPN_SCORPIO_DIGITS      64
#define HPN_SCORPIO_EVQ         32
/* data pump*/
#define HPN_PUMP_TXFIFO         256     /* transmit FIFO, bytes (I) */
#define HPN_PUMP_RXFIFO         4096    /* receive FIFO, entries (I) */
#define HPN_PUMP_BURSTS         128     /* far-end transmissions queued */
#define HPN_PUMP_FRAME_MAX      512     /* HDLC frame being transmitted */
#define HPN_PUMP_ARENA_MAX      (16u << 20)
#define HPN_PUMP_TXCAP_MAX      (8u << 20)

/* DSP run state */
enum {
    HPN_SCORPIO_DSP_HELD = 0,   /* in reset: clocks off (GCS 0x2e) */
    HPN_SCORPIO_DSP_BOOTING,    /* until dsp_ready_at */
    HPN_SCORPIO_DSP_RUN,
};

/* what the far side puts on the line */
enum {
    HPN_SIG_SILENCE = 0,
    HPN_SIG_DIAL,
    HPN_SIG_BUSY,
    HPN_SIG_RINGBACK,
    HPN_SIG_REORDER,
    HPN_SIG_CED,                /* answering fax: 2100 Hz */
    HPN_SIG_CNG,                /* calling fax: 1100 Hz, 0.5 s on / 3 s off */
    HPN_SIG_CUSTOM,             /* host "tone" command */
    HPN_SIG_N,
};

/* line / exchange state */
enum {
    HPN_LINE_IDLE = 0,          /* on hook, no call */
    HPN_LINE_RINGING,           /* incoming call, ring cadence running */
    HPN_LINE_OFFHOOK,           /* off hook, exchange has not answered yet */
    HPN_LINE_DIALTONE,
    HPN_LINE_DIALLING,          /* first digit seen */
    HPN_LINE_BUSY,              /* outgoing call: busy tone */
    HPN_LINE_RINGBACK,          /* outgoing call: far end is being rung */
    HPN_LINE_CONNECTED,         /* answered (either direction) */
    HPN_LINE_DROPPED,           /* far end cleared: busy/reorder tone */
    HPN_LINE_DEAD,              /* off hook on a line without battery */
    HPN_LINE_N,
};

/* answer modes for outgoing calls (parameter "answer") */
enum {
    HPN_ANS_NOANSWER = 0,       /* ringback for ever */
    HPN_ANS_BUSY,
    HPN_ANS_CONNECT,            /* ringback answer-after-ms, then silence */
    HPN_ANS_CED,                /* same, then an answering fax's CED tone */
    HPN_ANS_REORDER,            /* number unobtainable */
    HPN_ANS_N,
};

/* line parameters, changed with the "set" line command */
enum {
    HPN_LP_DIAL_TONE = 0,
    HPN_LP_ANSWER,
    HPN_LP_NUMBER_LEN,
    HPN_LP_LINE_MV,
    HPN_LP_INUSE_MV,
    HPN_LP_OFFHOOK_MV,
    HPN_LP_LOOP_UA,
    HPN_LP_DIALTONE_DELAY_MS,
    HPN_LP_INTERDIGIT_MS,
    HPN_LP_ANSWER_AFTER_MS,
    HPN_LP_RING_ON_MS,
    HPN_LP_RING_OFF_MS,
    HPN_LP_N,
};

/* line parameters added by the data pump (kept apart: vmstate subsection) */
enum {
    HPN_PP_EQM = 0,             /* RAM 0x20c after training (eye quality) */
    HPN_PP_V21_CTS_MS,          /* RTS -> CTS, V.21 */
    HPN_PP_RLSD_MS,             /* far-end V.21 carrier -> RLSD */
    HPN_PP_N,
};

/* transmitter state */
enum {
    HPN_TX_OFF = 0,
    HPN_TX_TRAIN,               /* RTS on, training, CTS not yet on */
    HPN_TX_ON,                  /* CTS on: data from the FIFO, or idle */
};

/*
 * One transmission of the far end: carrier on at `at`, training until
 * `train_end`, then (HDLC) flags until `data_at`, then the payload, carrier
 * off at `end`.
 */
typedef struct HPNPumpBurst {
    int64_t at;
    int64_t train_end;
    int64_t data_at;
    int64_t end;
    uint32_t bps;
    uint32_t off, len;          /* payload in the arena */
    uint32_t pos;               /* next payload byte to deliver */
    uint64_t bits;              /* line bits from data_at up to `pos` */
    uint32_t delivered;         /* entries given to the receive FIFO */
    uint32_t dropped;           /* entries the receiver was not listening to */
    uint8_t conf;               /* CONF code of the modulation */
    uint8_t hdlc;
    uint8_t started;            /* logged, on the line */
    uint8_t lock_done;          /* training period over */
    uint8_t locked;             /* the receiver trained on it */
    uint8_t frame_ok;           /* HDLC: current frame is being received */
} HPNPumpBurst;

typedef struct HPNLineTone {
    uint32_t f1, f2;            /* Hz; 0 = none */
    uint32_t on_ms, off_ms;     /* off_ms 0 = continuous */
} HPNLineTone;

typedef struct HPNLineEvent {
    int64_t at;                 /* QEMU_CLOCK_VIRTUAL ns */
    uint32_t kind;
    uint32_t a[4];
} HPNLineEvent;

typedef struct HPNScorpio {
    /* ---- configuration (properties) ---- */
    bool present;
    bool auto_reset;            /* stand-in for the board's reset line */
    bool cord_prop;             /* power-on state of the phone cord */
    uint8_t gpio_in;            /* register 0x24 input pins (board straps), bits 2:1 */
    uint64_t boot_ns;           /* clock enable -> interface ready */
    uint64_t newc_ns;           /* NEWC set -> cleared */
    uint64_t mbox_ns;           /* SSD/LSD mailbox command time */
    uint64_t hook_ns;           /* hook command -> done flag */
    char *version;              /* device version, RAM 0x6c6..0x6c8 */
    char *tone_plan;            /* "eu" or "us" */
    char *trace_file;
    char *line_init;            /* line commands applied at power-on and */
    char *line_script;          /* after a snapshot load; script = a file */
    char *line_log;

    /* ---- chip state (migrated) ---- */
    uint8_t reg[HPN_SCORPIO_NREGS];
    uint8_t ssd[HPN_SCORPIO_DAA_REGS];
    uint8_t lsd[HPN_SCORPIO_DAA_REGS];
    uint16_t ram[HPN_SCORPIO_RAM_WORDS];
    uint16_t ext[HPN_SCORPIO_RAM_WORDS];
    uint8_t ccode[HPN_SCORPIO_CCODE_SIZE];
    uint8_t dcode[HPN_SCORPIO_DCODE_SIZE];
    uint8_t dsp_state;
    int64_t dsp_ready_at;
    int64_t newc_at;            /* 0 = no NEWC pending */
    int64_t mbox_at;            /* 0 = mailbox idle */
    int64_t hookflag_at;        /* 0 = no hook command in progress */
    int64_t pulse_done_at;      /* 0 = no pulse digit in progress */
    uint8_t pulse_digit;
    uint8_t dl_mode;            /* 0, 0x4f or 0x5f */
    uint8_t dl_sum;
    uint8_t dl_latched;
    uint32_t dl_addr;
    uint32_t dl_count;
    uint8_t pin_reset;          /* level of the reset input (1 = asserted) */
    uint8_t reset_seen;         /* auto-reset: done for this pulse */
    uint8_t irq_level;
    uint8_t tx_on;              /* tone transmitter keyed (RTS) */
    uint8_t tx_conf;
    uint32_t tx_f1, tx_f2;      /* Hz */
    int64_t tx_at;

    /* ---- line state (migrated) ---- */
    uint8_t cord;               /* plugged into a live line */
    uint8_t in_use;             /* another phone on the line is off hook */
    uint8_t hook;               /* 1 = off hook */
    uint8_t line_state;
    uint8_t line_sig;
    uint8_t ring_cng;           /* caller is a fax: CNG after the answer */
    int64_t state_at;           /* when line_state was entered */
    int64_t sig_at;             /* cadence origin of line_sig */
    int64_t sig_until;          /* 0 = no end */
    int64_t digit_at;           /* end of the last dialled digit */
    uint32_t rings_max;         /* caller gives up after this many; 0 = never */
    uint32_t rings_sent;
    uint32_t calls_out, calls_in;
    uint8_t digits[HPN_SCORPIO_DIGITS];
    uint32_t ndigits;
    uint64_t par[HPN_LP_N];
    HPNLineTone plan[HPN_SIG_N];
    HPNLineEvent evq[HPN_SCORPIO_EVQ];
    uint32_t ev_count;

    /* ---- data pump (migrated in a subsection when not idle) ---- */
    uint8_t tx_state;           /* HPN_TX_* */
    uint8_t tx_hdlc;
    uint8_t tx_mconf;           /* CONF of the transmission */
    uint8_t tx_inframe;
    uint8_t tx_ones;            /* run of 1 bits (bit stuffing) */
    uint8_t tx_frame_bad;       /* frame longer than the buffer */
    uint16_t tx_crc;
    uint32_t tx_bps;
    int64_t tx_start;           /* RTS on */
    int64_t tx_cts_at;
    int64_t tx_base;            /* serializer: time base ... */
    uint64_t tx_bits;           /* ... and bits sent since */
    int64_t tx_frame_end;       /* closing flag of the frame in tx_frame; 0 = none */
    uint32_t tx_frame_len;
    uint32_t tx_frames;         /* HDLC frames completed in this transmission */
    uint32_t tx_bytes;          /* bytes taken from the FIFO in this transmission */
    uint32_t tx_idle_bytes;     /* raw mode: byte times with an empty FIFO */
    uint32_t tx_overflow;       /* writes to a full FIFO */
    uint32_t tx_head, tx_count;
    uint8_t tx_fifo[HPN_PUMP_TXFIFO];
    uint8_t tx_eof[HPN_PUMP_TXFIFO];
    uint8_t tx_frame[HPN_PUMP_FRAME_MAX];
    uint32_t rx_head, rx_count;
    uint16_t rx_fifo[HPN_PUMP_RXFIFO];  /* status << 8 | byte */
    uint8_t rx_last;
    uint32_t nburst;
    HPNPumpBurst burst[HPN_PUMP_BURSTS];
    uint32_t arena_len;
    uint8_t *arena;             /* payloads of the queued bursts */
    uint32_t txcap_len;
    uint8_t *txcap;             /* raw bytes transmitted, until the host takes them */
    uint64_t ppar[HPN_PP_N];
    uint8_t pump_loaded;        /* load: the subsection was present */

    /* counters (migrated) */
    uint64_t n_access;
    uint64_t trace_hash;
    uint32_t n_boot, n_download, n_mbox, n_irq, n_reset;

    /* ---- not migrated ---- */
    QEMUTimer *timer;
    qemu_irq irq;
    FILE *tracef;
    FILE *linef;
    Object *owner;
    double det_peak[3];         /* cache: tone detector peak gain^2 */
    bool det_valid;
    uint32_t arena_cap, txcap_cap;
    QEMUTimer *kick_timer;      /* event-stop */
    GPtrArray *events;          /* lines for the host, not yet acknowledged */
    uint64_t ev_first;          /* sequence number of events[0] */
    bool event_stop;            /* stop the VM when an event is logged */
} HPNScorpio;

void hpn_scorpio_init(HPNScorpio *c, Object *owner);
void hpn_scorpio_realize(HPNScorpio *c, Error **errp);
void hpn_scorpio_reset(HPNScorpio *c);          /* power-on */
void hpn_scorpio_pin_reset(HPNScorpio *c, int level);
uint8_t hpn_scorpio_read(HPNScorpio *c, uint8_t reg);
void hpn_scorpio_write(HPNScorpio *c, uint8_t reg, uint8_t val);
void hpn_scorpio_post_load(HPNScorpio *c);
/* host line command(s), ';' or newline separated */
bool hpn_scorpio_line_cmd(HPNScorpio *c, const char *cmd, Error **errp);
char *hpn_scorpio_line_status(HPNScorpio *c);
char *hpn_scorpio_dialled(HPNScorpio *c);
/* line events for the host: "SEQ NS text" lines; ack drops up to SEQ */
char *hpn_scorpio_events(HPNScorpio *c);
bool hpn_scorpio_events_cmd(HPNScorpio *c, const char *cmd, Error **errp);
/* raw bytes transmitted (hex); "drop N" removes the first N */
char *hpn_scorpio_tx_data(HPNScorpio *c);
bool hpn_scorpio_tx_data_cmd(HPNScorpio *c, const char *cmd, Error **errp);

extern const VMStateDescription vmstate_hpn_scorpio;

/* qdev properties of the chip, for the device that embeds it */
#define HPN_SCORPIO_PROPS(_state, _f) \
    DEFINE_PROP_BOOL("auto-reset", _state, _f.auto_reset, true), \
    DEFINE_PROP_BOOL("cord", _state, _f.cord_prop, false), \
    DEFINE_PROP_UINT8("gpio-in", _state, _f.gpio_in, 0), \
    DEFINE_PROP_UINT64("boot-ns", _state, _f.boot_ns, 50 * 1000 * 1000), \
    DEFINE_PROP_UINT64("newc-ns", _state, _f.newc_ns, 200 * 1000), \
    DEFINE_PROP_UINT64("mbox-ns", _state, _f.mbox_ns, 100 * 1000), \
    DEFINE_PROP_UINT64("hook-ns", _state, _f.hook_ns, 20 * 1000 * 1000), \
    DEFINE_PROP_STRING("version", _state, _f.version), \
    DEFINE_PROP_STRING("tone-plan", _state, _f.tone_plan), \
    DEFINE_PROP_STRING("trace-file", _state, _f.trace_file), \
    DEFINE_PROP_STRING("line-init", _state, _f.line_init), \
    DEFINE_PROP_STRING("line-script", _state, _f.line_script), \
    DEFINE_PROP_STRING("line-log", _state, _f.line_log)

#endif
