/*
 * HP "neptune" SoC board (Color LaserJet MFP M477), phase-1 skeleton.
 *
 * - one Cortex-A9, BE8 (SCTLR.EE via cfgend=on, CPSR.E set at reset);
 * - RAM (-m, default 256 MiB) at 0 and an alias of all of it at 0x40000000;
 * - optional 16 MiB flash image (property "flash", raw file, payload offset =
 *   flash offset) as ROM at 0xF0000000, unused bytes 0xFF;
 * - hp-neptune-io: trace port, unknown-MMIO logger, stall detector;
 * - vectored interrupt controller at 0xE0200000, wired straight to the
 *   CPU's IRQ and FIQ inputs (main never touches the A9 GIC, which is not
 *   modelled); timer block at 0xE0220000; UARTs at 0xE02C0000/0xE02C0100
 *   (serial0/serial1; uart1-bridge=on: lockstep engine bridge on serial1,
 *   see hw/char/hp-neptune-uart.c). These overlay the MMIO logger for their ranges.
 *   Device IRQ sources map to controller lines through the board's list
 *   (property "board", default 0xf), as the firmware does;
 * - hp-neptune-nand: NAND controller at 0xE0600000 and the bootloader's ECC
 *   block at 0xE0601000; the NAND array is served over a chardev by
 *   a separate program (-chardev socket,id=nand,path=SOCK
 *   -global hp-neptune-nand.chardev=nand); without one the chip is absent;
 * - hp-neptune-i2c: I2C controller at 0xE0250000 (IRQ source 0x25) with
 *   the 24-series EEPROM at bus address 0xA0 (property "eeprom": raw image
 *   file, else blank = all 0xFF; "eeprom-persist=on" writes changes back),
 *   and the RF430CL330H NFC tag at 0x2f (rf430cl330h, M477fdw touch-to-print;
 *   sysapp reports "Wireless hardware ... missing" without it);
 * - hp-neptune-umac: Ethernet MAC + MDIO + internal PHY at 0xE1D00000
 *   (IRQ source 0x58, line 7 on board 0xf), always present; its backend is
 *   the first -nic/-net nic without a model or with model=hp-neptune-umac
 *   (none: TX frames are dropped, the link still reads up);
 * - hp-neptune-panel: control-panel link at 0xE1B00000 with an idle 4.3-inch
 *   touch panel (project id 0x1c -> panel type 0x75; -global
 *   hp-neptune-panel.panel-id/sw-rev/project-id to change what it reports);
 * - hp-neptune-ehci: USB 2.0 host (EHCI, big-endian registers and data
 *   structures, 3 root ports) at 0xE0E00000 with its vendor/PHY block at
 *   0xE0E01000 (IRQ source 0x57, line 15 on board 0xf). The root ports are
 *   empty (no Wi-Fi module); -device usb-...,bus=usb-bus.0 attaches one;
 * - hp-neptune-udc: USB 2.0 device controller (the printer's USB-B port,
 *   Synopsys UDC20) at 0xE0F00000 with its PHY/glue block at 0xE0F0F000
 *   (BSP devices 0x2c and 0x5b, IRQ sources 0x3a and 0x39, lines 40 and 13
 *   on board 0xf); the cable is a lockstep USB host bridge
 *   (-global hp-neptune-udc.bridge=<chardev>), unplugged without one;
 * - hp-neptune-lcd: LCD controller, timing generator at 0xE0D00000 and
 *   display DMA at 0xE0D0E000 (no IRQ), with a graphic console showing the
 *   panel (QMP screendump works with -display none);
 * - hp-neptune-move: memory fill/copy DMA engine ("/dev/move", device 0x62)
 *   at 0xE0900000 (IRQ source 0x40, line 12 on board 0xf);
 * - hp-neptune-delta: delta-row compression engine /dev/delta at 0xE1680000
 *   (IRQ source 0x41, line 14 on board 0xf), DMA from/to RAM;
 * - hp-neptune-sysctl: OTP fuses and thermal sensor at 0xE1302000 (fuse
 *   word 0x1f = product id, -global hp-neptune-sysctl.fuse-1f/temp-c);
 * - hp-neptune-faxspi: fax modem + line-side device interface at
 *   0xE2900000 (Scorpio line-side device present, idle, no phone line);
 * - hp-neptune-gpio: GPIO bank at 0xE02D0000 with the fax card's detect
 *   line (pin 0; -global hp-neptune-gpio.ext-pullup=0 = no fax card);
 * - hp-neptune-fx: the image pipeline's FX strip decompressor at
 *   0xE2C00000 and its input DMA at 0xE2C10000 (idle: initialises and
 *   reports ready, decompresses nothing);
 * - hp-neptune-flate: hardware Flate (zlib) decompressor /dev/flate/ at
 *   0xE2A00000 (PCLm FlateDecode strips);
 * - hp-neptune-grafit: contone image compression engine /dev/grafit/0 at
 *   0xE1700000 (IRQ source 0x3d, line 26 on board 0xf), DMA from/to RAM;
 * - hp-neptune-tdmp: the print-video register-program sequencer at
 *   0xE0800000 (IRQ source 0x87, line 36 on board 0xf);
 * - hp-neptune-video: the video top level at 0xE0500000 and the 8 video
 *   channels at 0xE0A00000 (IRQ source 0x44, line 19 on board 0xf), with
 *   the decompress front end the TDMP programs drive (DataDMA 0xE1810000,
 *   GrafitD 0xE1800000, DeltaD 0xE1988000, SCU 0xE1000000, BM/OpalDMA
 *   0xE1A00000, CSC tables 0xE4100000);
 * - hp-neptune-micci2 (micci=on, the default): the MICCI2 serial register
 *   bus, ch0 at 0xE2402400 (IRQ source 0xa2, line 47) and ch1 at
 *   0xE2402800 (source 0xa3, line 48), with its chips: "device 5"
 *   (hp-neptune-dev5: chip id 0x8016, the board's battery-backed RTC on a
 *   virtual-time clock from -global hp-neptune-dev5.time-s, beeper amp,
 *   boot config, debug jumper absent, motor-driver registers) on ch1 cs0,
 *   and the two Bolt CIS analog front ends (hp-neptune-bolt, id 0x800D) on
 *   ch0 cs0/cs1. micci=off leaves the range to the MMIO logger (the
 *   pre-track-BH machine, for A/B runs);
 * - hp-neptune-scanmotor (scanservo=on, with micci=on; off by default until
 *   the scan data path is modelled, see hpn_instance_init): the
 *   scanner servo block, sensors at 0xE2400040 and the two motor channels
 *   at 0xE2402180 / 0xE2402200 (sample timers, encoder counters; BSP
 *   device 0xb3, IRQ source 0xa1, line 46), with a DC-motor model of the
 *   flatbed carriage and the ADF feed behind it; device 5's bridge
 *   registers 0x45 / 0x41 drive it (hw/misc/hp-neptune-scanmotor.c);
 * - hp-neptune-scanpipe (scandata=on, the default, with micci=on and
 *   scanservo=on): the
 *   scanner's pixel control blocks at 0xE2800000 / 0xE2800100 (BSP
 *   devices 0xa0 / 0x90, IRQ sources 0xa7 / 0x9a) and the scan pipe's DMA
 *   channels at 0xE2500000 / 0xE2510000 / 0xE2550000 (device 0xb2, source
 *   0xa0), with the CIS sensor and the original on the glass behind them
 *   (hw/misc/hp-neptune-scanpipe.c);
 * - reset state = what stage 1 leaves for stage 2:
 *   CPSR = 0x13 | E (SVC, I/F/A clear); banked SPs; r0 = RAM size, r1 = 0;
 *   [0x1F800] = RAM size (BE); MMU on with TTBR0 0x3C001, DACR 0x55555555,
 *   TTBCR 0, SCTLR |= M|C|I|Z|AFE|EE; PC = "entry".
 * The L1 table at 0x3C000 and the RAM images are loaded by the harness
 * with -device loader (bytes as-is).
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "qemu/target-info.h"
#include "qemu/units.h"
#include "qemu/bswap.h"
#include "qemu/error-report.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "hw/core/boards.h"
#include "hw/core/sysbus.h"
#include "hw/core/qdev-properties.h"
#include "hw/arm/hp-neptune-io.h"
#include "hw/misc/hp-neptune-l2c.h"
#include "hw/misc/hp-neptune-memprot.h"
#include "hw/arm/hp-neptune-cache.h"
#include "hw/misc/hp-neptune-opal.h"
#include "hw/intc/hp-neptune-intc.h"
#include "hw/timer/hp-neptune-timer.h"
#include "hw/arm/hp-neptune-spin.h"
#include "hw/char/hp-neptune-uart.h"
#include "hw/core/irq.h"
#include "system/system.h"
#include "exec/icount.h"
#include "qemu/timer.h"
#include "hw/block/hp-neptune-nand.h"
#include "hw/i2c/hp-neptune-i2c.h"
#include "hw/net/hp-neptune-umac.h"
#include "hw/usb/hp-neptune-ehci.h"
#include "hw/usb/hp-neptune-udc.h"
#include "hw/dma/hp-neptune-move.h"
#include "hw/misc/hp-neptune-micci.h"
#include "hw/misc/hp-neptune-scanmotor.h"
#include "hw/misc/hp-neptune-scanpipe.h"
#include "hw/misc/hp-neptune-scaler.h"
#include "hw/misc/hp-neptune-pd.h"
#include "hw/misc/hp-neptune-m3x3.h"
#include "net/net.h"
#include "system/address-spaces.h"
#include "system/memory.h"
#include "system/reset.h"
#include "exec/cputlb.h"
#include "target/arm/cpu.h"
#include "target/arm/internals.h"
#include "target/arm/cpregs.h"
#include "system/runstate.h"

#define TYPE_HP_NEPTUNE_MACHINE MACHINE_TYPE_NAME("hp-neptune")
OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneMachineState, HP_NEPTUNE_MACHINE)

#define HPN_RAM_ALIAS_BASE   0x40000000u
#define HPN_FLASH_BASE       0xF0000000u
#define HPN_FLASH_SIZE       (16 * MiB)
#define HPN_A9_PERIPH_BASE   0xE8000000u
#define HPN_BOOTARG_ADDR     0x1F800u
#define HPN_INTC_BASE        0xE0200000u
#define HPN_TIMER_BASE       0xE0220000u
#define HPN_UART0_BASE       0xE02C0000u
#define HPN_UART1_BASE       0xE02C0100u
#define HPN_I2C_BASE         0xE0250000u
#define HPN_UMAC_BASE        0xE1D00000u
#define HPN_PANEL_BASE       0xE1B00000u   /* device 0x12; IRQ via device 0x30 */
#define HPN_USBH_BASE        0xE0E00000u   /* device 0x2d */
#define HPN_UDC_BASE         0xE0F00000u   /* devices 0x2c, 0x5b */
#define HPN_LCD_TG_BASE      0xE0D00000u   /* LCD timing generator */
#define HPN_LCD_DMA_BASE     0xE0D0E000u   /* LCD display DMA, plane, LUT */
#define HPN_MOVE_BASE        0xE0900000u   /* device 0x62 */
#define HPN_DELTA_BASE       0xE1680000u   /* device 0x67, /dev/delta */
#define HPN_GRAFIT_BASE      0xE1700000u   /* device 0x5f, /dev/grafit */
#define HPN_FLATE_BASE       0xE2A00000u   /* /dev/flate/ (IRQ source 0xb9) */

#define HPN_SYSCTL_BASE      0xE1302000u   /* OTP fuses + thermal sensor */
#define HPN_FAXSPI_BASE      0xE2900000u   /* fax modem + LSD, polled */
#define HPN_GPIO_D_BASE      0xE02D0000u   /* GPIO bank: fax-card detect */
#define HPN_EXTINT_BASE      0xE02B00B0u   /* external-interrupt latch */
#define HPN_EXTINT_LINE      31            /* its controller line (board 0xf) */
#define HPN_EXTINT_FAX       11            /* fax modem: "GPIO pin" 0xc */
#define HPN_FX_BASE          0xE2C00000u   /* FX decompressor, idle */
#define HPN_FX_DMA_BASE      0xE2C10000u
#define HPN_TDMP_BASE        0xE0800000u   /* device 0x64 */
#define HPN_VIDEO_TOP_BASE   0xE0500000u   /* device 0x4d */
#define HPN_VIDEO_CH_BASE    0xE0A00000u
#define HPN_VID_DATADMA_BASE 0xE1810000u   /* video decompress front end */
#define HPN_VID_GRAFITD_BASE 0xE1800000u
#define HPN_VID_DELTAD_BASE  0xE1988000u
#define HPN_VID_SCU_BASE     0xE1000000u
#define HPN_VID_BM_BASE      0xE1A00000u   /* BM + OpalDMA0-3 */
#define HPN_VID_CSC_BASE     0xE4100000u
#define HPN_VID_JPEGD_CSC_BASE 0xE1854000u /* JpegDCSCK11..*/
#define HPN_VID_JPEGD_BASE   0xE1860000u   /* JpegDControl1..3 */

/* IRQ sources*/
#define HPN_SRC_TIMER0       0x009   /* timers 0..5: 0x009..0x00e */
#define HPN_SRC_UART1        0x01f   /* device 0x7c */
#define HPN_SRC_I2C          0x025   /* device 0x04 */
#define HPN_SRC_UMAC         0x058   /* device 0x42 */
#define HPN_SRC_USBH         0x057   /* device 0x2d */
#define HPN_SRC_UDC          0x03a   /* device 0x2c (UDC core) */
#define HPN_SRC_UDC_GLUE     0x039   /* device 0x5b (PHY/glue) */
#define HPN_SRC_MOVE         0x040   /* device 0x62 */
#define HPN_SRC_DELTA        0x041   /* device 0x67 */
#define HPN_SRC_GRAFIT       0x03d   /* device 0x5f */
#define HPN_SRC_FLATE        0x0b9   /* /dev/flate/ (line 55 on board 0xf) */
#define HPN_SRC_PANEL        0x073   /* device 0x30: panel attention */
#define HPN_SRC_VIDEO        0x044   /* device 0x4d*/
#define HPN_SRC_TDMP         0x087   /* device 0x64 */
#define HPN_SRC_MICCI2_CH0   0x0a2   /* device 0x84 */
#define HPN_SRC_MICCI2_CH1   0x0a3   /* device 0x85 */
#define HPN_SRC_SCANMOTOR    0x0a1   /* device 0xb3 (servo + ADF sensors) */
#define HPN_SRC_SCANPIPE     0x0a0   /* device 0xb2 (scan pipe DMA) */
#define HPN_SRC_SPC1         0x0a7   /* device 0xa0 (pixel control S1) */
#define HPN_SRC_SPC2         0x09a   /* device 0x90 (pixel control S2) */
#define HPN_SRC_SCALER0      0x012   /* device 0x21 (/dev/scale 0) */
#define HPN_SRC_SCALER1      0x013   /* device 0x22 (/dev/scale 1) */
#define HPN_SRC_PD           0x0b8   /* device 0x98 (/dev/pd) */
#define HPN_SRC_M3X3         0x02b   /* device 0x3d (/dev/mult3x3_2) */

/* stage-1 hand-off values (A-boot REPORT section 2.1 step 5) */
#define HPN_SP_SVC           0x1F800u
#define HPN_SP_IRQ           0x20000u
#define HPN_SP_FIQ           0x1FC00u
#define HPN_SP_ABT           0x20000u
#define HPN_SP_UND           0x20000u
#define HPN_RESET_CPSR       (ARM_CPU_MODE_SVC | CPSR_E)

/*
 * Board IRQ-source lists, index = controller line (:
 * 0xd, 0xe, 0xf; selected by
 * (*(u32 *)0xe0001000 >> 16) & 0xff, the firmware). 0 = no entry.
 */
static const uint16_t hpn_lines_d[HPN_INTC_LINES] = {
    0x001, 0x002, 0x009, 0x00a, 0x00b, 0x008, 0x01f, 0x058, 0x00c,
    0x086, 0x03f, 0x01a, 0x040, 0x039, 0x041, 0x057, 0x011, 0x02e, 0x043,
    0x044, 0x042, 0x073, 0x032, 0x074, 0x070, 0x071, 0x03d, 0x025, 0x03e,
    0x06d, 0x072, 0x022, 0x075, 0x054, 0x051, 0x076, 0x087, 0x088, 0x02b,
    0x067, 0x03a, 0x089,
};
static const uint16_t hpn_lines_e[HPN_INTC_LINES] = {
    0x001, 0x002, 0x009, 0x00a, 0x00b, 0x008, 0x01f, 0x058, 0x00c,
    0x086, 0x03f, 0x097, 0x040, 0x039, 0x041, 0x057, 0x011, 0x02e, 0x043,
    0x044, 0x06c, 0x073, 0x098, 0x00d, 0x070, 0x071, 0x03d, 0x025, 0x03e,
    0x0ad, 0x072, 0x022, 0x09a, 0x099, 0x051, 0x09b, 0x087, 0x09c, 0x02b,
    0x067, 0x03a, 0x09d, 0x09e, 0x012, 0x03b, 0x0a0, 0x0a1, 0x0a2, 0x0a3,
    0x08a, 0x0a4, 0x0a5, 0x0a6, 0x0a7, 0x0a8, 0x0ae, 0x033, 0x034, 0x035,
    0x036, 0x0a9, 0x0aa, 0x0ab, 0x0ac,
};
static const uint16_t hpn_lines_f[HPN_INTC_LINES] = {
    0x001, 0x002, 0x009, 0x00a, 0x00b, 0x00e, 0x013, 0x058, 0x00c,
    0x0bb, 0x0af, 0x0b0, 0x040, 0x039, 0x041, 0x057, 0x011, 0x02e, 0x0b1,
    0x044, 0x06c, 0x073, 0x0b2, 0x00d, 0x070, 0x071, 0x03d, 0x025, 0x0b3,
    0x0ad, 0x072, 0x0b4, 0x09a, 0x0b5, 0x0b6, 0x09b, 0x087, 0x09c, 0x02b,
    0x01f, 0x03a, 0x0b7, 0x09e, 0x012, 0x0b8, 0x0a0, 0x0a1, 0x0a2, 0x0a3,
    0x08a, 0x0a4, 0x0a5, 0x0a6, 0x0a7, 0x0a8, 0x0b9, 0x033, 0x034, 0x035,
    0x036, 0x0a9, 0x0ba, 0x0bc, 0x0ac,
};

struct HPNeptuneMachineState {
    MachineState parent_obj;

    ARMCPU *cpu;
    MemoryRegion ram_alias;
    MemoryRegion flash;
    HPNeptuneIOState *io;
    HPNeptuneCache *cache;
    DeviceState *intc;
    HPNeptuneTimerState *timer;
    DeviceState *uart[2];
    uint32_t board;

    /* properties */
    char *flash_path;
    char *spin_table;
    char *log_path;
    char *rules_path;
    char *eeprom_path;
    bool eeprom_persist;
    uint32_t entry;
    uint32_t ttbr0;
    uint32_t stall_threshold;
    bool stall_exit;
    bool fault_exit;
    bool fault_stop;
    uint32_t fault_stops;
    char *last_fault;
    bool uart1_bridge;
    bool spin_skip;
    bool micci2;
    bool scanmotor;
    bool scanpipe;
    bool rtc;
};

/*
 * fault-stop=on (debugging; off by default): instead of letting the
 * firmware's abort handler run (it prints the task and the watchdog resets
 * the SoC) or exiting (fault-exit=on, status 4: a gdb client sees "W04"),
 * report the fault and stop the VM with the exception taken, i.e. at the
 * vector, exactly like a gdbstub breakpoint there: the vCPU is marked
 * stopped and the main loop does vm_stop(RUN_STATE_DEBUG). An attached gdb
 * gets a T05 stop reply, QMP a STOP event (query-status: "debug"). The
 * report goes to the machine log (a FAULT line as with fault-exit, then a
 * FAULT-STOP line) and to the read-only QOM property last-fault (JSON;
 * HMP: qom-get /machine last-fault). 'cont' runs the firmware's handler.
 * Settable at run time (qom-set /machine fault-stop true).
 *   kind      UNDEF, PABT, DABT or BKPT
 *   pc        the faulting instruction (pre-exception PC; Thumb: thumb=1)
 *   vector    address of the vector the CPU enters (VBAR / high vectors)
 *   cpsr      pre-exception CPSR (= SPSR of the abort/undef mode)
 *   lr        pre-exception r14 (the mode's own LR becomes the return
 *             address: pc+8 for DABT, pc+4 for PABT/UNDEF in ARM state)
 *   sp        pre-exception r13
 *   dfsr/dfar (DABT) or ifsr/ifar (PABT, BKPT): the values the exception
 *             writes; insn: the 4 bytes at pc as read through the MMU
 *             (memory order; "-" if unreadable)
 */
static void hpn_fault_stop(HPNeptuneMachineState *ms, ARMCPU *cpu,
                           const char *kind)
{
    CPUState *cs = CPU(cpu);
    CPUARMState *env = &cpu->env;
    int excp = cs->exception_index;
    uint32_t pc = env->regs[15], cpsr = cpsr_read(env);
    uint32_t off = excp == EXCP_UDEF ? 0x04 : excp == EXCP_DATA_ABORT ? 0x10
                                                                      : 0x0c;
    uint32_t vector, far = (uint32_t)env->exception.vaddress;
    uint32_t fsr = env->exception.fsr;
    const char *fsrn = excp == EXCP_DATA_ABORT ? "dfsr" : "ifsr";
    const char *farn = excp == EXCP_DATA_ABORT ? "dfar" : "ifar";
    uint8_t insn[4];
    char ib[16], ic[32];
    g_autofree char *line = NULL;

    if (A32_BANKED_CURRENT_REG_GET(env, sctlr) & SCTLR_V) {
        vector = 0xffff0000 + off;
    } else {
        vector = (uint32_t)A32_BANKED_CURRENT_REG_GET(env, vbar) + off;
    }
    if (cpu_memory_rw_debug(cs, pc, insn, sizeof(insn), false) == 0) {
        snprintf(ib, sizeof(ib), "%02x%02x%02x%02x",
                 insn[0], insn[1], insn[2], insn[3]);
    } else {
        snprintf(ib, sizeof(ib), "-");
    }
    if (icount_enabled()) {
        snprintf(ic, sizeof(ic), "%" PRId64, icount_get_raw());
    } else {
        snprintf(ic, sizeof(ic), "-");
    }
    ms->fault_stops++;
    if (excp == EXCP_UDEF) {
        fsr = far = 0;
    }
    line = g_strdup_printf(
        "FAULT icount=%s pc=0x%08x lr=0x%08x type=%s far=0x%08x "
        "fsr=0x%08x cpsr=0x%08x\n"
        "FAULT-STOP n=%u type=%s vector=0x%08x pc=0x%08x thumb=%d "
        "insn=%s cpsr=0x%08x mode=0x%02x lr=0x%08x sp=0x%08x %s=0x%08x "
        "%s=0x%08x icount=%s: VM stopped at the vector (gdb T05; "
        "'cont' runs the firmware handler)",
        ic, pc, env->regs[14], kind, far, fsr, cpsr,
        ms->fault_stops, kind, vector, pc, env->thumb, ib, cpsr,
        cpsr & CPSR_M, env->regs[14], env->regs[13], fsrn, fsr, farn, far,
        ic);
    hp_neptune_io_log_line(ms->io, line);
    g_free(ms->last_fault);
    ms->last_fault = g_strdup_printf(
        "{\"n\": %u, \"type\": \"%s\", \"vector\": \"0x%08x\", "
        "\"pc\": \"0x%08x\", \"thumb\": %d, \"insn\": \"%s\", "
        "\"cpsr\": \"0x%08x\", \"mode\": \"0x%02x\", \"lr\": \"0x%08x\", "
        "\"sp\": \"0x%08x\", \"%s\": \"0x%08x\", \"%s\": \"0x%08x\", "
        "\"icount\": \"%s\"}",
        ms->fault_stops, kind, vector, pc, env->thumb, ib, cpsr,
        cpsr & CPSR_M, env->regs[14], env->regs[13], fsrn, fsr, farn, far,
        ic);
    /*
     * As cpu_handle_guest_debug(), minus gdb_set_stop_cpu(): it needs a
     * gdbserver (none may exist) and this board has one CPU, which an
     * attached gdb already has as its stop CPU. The exception is still
     * taken (arm_cpu_do_interrupt continues); cpu_exit() makes cpu_exec()
     * return before the first instruction of the vector.
     */
    qemu_system_debug_request();
    cs->stopped = true;
    cpu_exit(cs);
}

static void hpn_exception_hook(ARMCPU *cpu, void *opaque)
{
    HPNeptuneMachineState *ms = opaque;
    CPUARMState *env = &cpu->env;
    const char *kind;

    switch (CPU(cpu)->exception_index) {
    case EXCP_UDEF:
        kind = "UNDEF";
        break;
    case EXCP_PREFETCH_ABORT:
        kind = "PABT";
        break;
    case EXCP_DATA_ABORT:
        kind = "DABT";
        break;
    case EXCP_BKPT:
        kind = "BKPT";
        break;
    default:
        return;
    }
    if (ms->fault_stop) {
        hpn_fault_stop(ms, cpu, kind);
        return;
    }
    hp_neptune_io_log_fault(ms->io, kind, env->regs[15], env->regs[14],
                            (uint32_t)env->exception.vaddress,
                            env->exception.fsr, cpsr_read(env));
}

/* controller line of an IRQ source on this board, -1 if not listed */
static int hpn_src_line(HPNeptuneMachineState *ms, uint16_t src)
{
    const uint16_t *l = ms->board == 0xd ? hpn_lines_d :
                        ms->board == 0xe ? hpn_lines_e : hpn_lines_f;

    for (int n = 0; n < HPN_INTC_LINES; n++) {
        if (l[n] == src) {
            return n;
        }
    }
    return -1;
}

static qemu_irq hpn_src_irq(HPNeptuneMachineState *ms, uint16_t src)
{
    int n = hpn_src_line(ms, src);

    return n < 0 ? NULL : qdev_get_gpio_in(ms->intc, n);
}

static void hpn_timer_reset_hook(void *opaque, int timer, uint32_t load,
                                 uint32_t ctrl, uint32_t count)
{
    HPNeptuneMachineState *ms = opaque;
    char ic[32];

    if (icount_enabled()) {
        snprintf(ic, sizeof(ic), "%" PRId64, icount_get_raw());
    } else {
        snprintf(ic, sizeof(ic), "-");
    }
    hp_neptune_io_info(ms->io, "RESET-REQUEST timer=%d load=0x%x ctrl=0x%x "
                       "icount=%s vtime_ns=%" PRId64 " (not reset)", timer,
                       load, ctrl, ic, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
}

/* MICCI2 bus + device 5 + the two Bolt AFEs*/
static void hpn_micci2_chip(HPNeptuneMachineState *ms, DeviceState *bus,
                            const char *type, const char *name,
                            int channel, int cs, int addr, Object *mech)
{
    DeviceState *d = qdev_new(type);

    object_property_add_child(OBJECT(bus), name, OBJECT(d));
    if (mech) {
        object_property_set_link(OBJECT(d), "scanmotor", mech, &error_fatal);
    }
    qdev_prop_set_uint8(d, "channel", channel);
    qdev_prop_set_uint8(d, "cs", cs);
    qdev_prop_set_uint8(d, "addr", addr);
    qdev_realize_and_unref(d, NULL, &error_fatal);
    hpn_micci2_attach(HP_NEPTUNE_MICCI2(bus), HP_NEPTUNE_MICCI_DEV(d));
}

static void hpn_init_micci2(HPNeptuneMachineState *ms)
{
    DeviceState *dev = qdev_new(TYPE_HP_NEPTUNE_MICCI2);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);
    static const uint16_t src[HPN_MICCI2_NCH] = {
        HPN_SRC_MICCI2_CH0, HPN_SRC_MICCI2_CH1
    };
    Object *mech = NULL;

    object_property_add_child(OBJECT(ms), "micci2", OBJECT(dev));
    /*
     * The scanner servo block (sample timers, encoder counters, ADF
     * sensors; BSP device 0xb3, source 0xa1 = line 46 on board 0xf) and
     * the mechanism; device 5 holds the motor bridges and drives it.
     */
    if (ms->scanmotor) {
        DeviceState *sm = qdev_new(TYPE_HP_NEPTUNE_SCANMOTOR);
        SysBusDevice *smb = SYS_BUS_DEVICE(sm);
        qemu_irq irq = hpn_src_irq(ms, HPN_SRC_SCANMOTOR);

        object_property_add_child(OBJECT(ms), "scanmotor", OBJECT(sm));
        sysbus_realize_and_unref(smb, &error_fatal);
        sysbus_mmio_map(smb, 0, HPN_SCANMOTOR_SENS_BASE);
        sysbus_mmio_map(smb, 1, HPN_SCANMOTOR_MOT_BASE);
        if (irq) {
            sysbus_connect_irq(smb, 0, irq);
        }
        mech = OBJECT(sm);
    }
    /* firmware MICCI device table main: {channel, cs, addr} */
    hpn_micci2_chip(ms, dev, TYPE_HP_NEPTUNE_BOLT, "bolt0", 0, 0, 3, NULL);
    hpn_micci2_chip(ms, dev, TYPE_HP_NEPTUNE_BOLT, "bolt1", 0, 1, 3, NULL);
    hpn_micci2_chip(ms, dev, TYPE_HP_NEPTUNE_DEV5, "dev5", 1, 0, 3, mech);
    sysbus_realize_and_unref(sbd, &error_fatal);
    sysbus_mmio_map(sbd, 0, HPN_MICCI2_CH0_BASE);
    sysbus_mmio_map(sbd, 1, HPN_MICCI2_CH1_BASE);
    for (int ch = 0; ch < HPN_MICCI2_NCH; ch++) {
        qemu_irq irq = hpn_src_irq(ms, src[ch]);

        if (irq) {
            sysbus_connect_irq(sbd, ch, irq);
        }
    }
    /*
     * Pixel control + scan pipe DMA + the sensor; it reads the side-1 Bolt
     * AFE's settings and the carriage position. Only with the
     * servo model: without it the boot never starts a calibration scan,
     * and the default machine stays the one of patches 0001-0092.
     */
    if (ms->scanpipe && mech) {
        DeviceState *sp = qdev_new(TYPE_HP_NEPTUNE_SCANPIPE);
        SysBusDevice *spb = SYS_BUS_DEVICE(sp);
        static const uint16_t spsrc[3] = {
            [HPN_SCANPIPE_IRQ_PIPE] = HPN_SRC_SCANPIPE,
            [HPN_SCANPIPE_IRQ_SPC1] = HPN_SRC_SPC1,
            [HPN_SCANPIPE_IRQ_SPC2] = HPN_SRC_SPC2,
        };

        object_property_add_child(OBJECT(ms), "scanpipe", OBJECT(sp));
        object_property_set_link(OBJECT(sp), "bolt",
                                 object_resolve_path_component(OBJECT(dev),
                                                               "bolt0"),
                                 &error_fatal);
        object_property_set_link(OBJECT(sp), "bolt2",
                                 object_resolve_path_component(OBJECT(dev),
                                                               "bolt1"),
                                 &error_fatal);
        if (mech) {
            object_property_set_link(OBJECT(sp), "scanmotor", mech,
                                     &error_fatal);
        }
        sysbus_realize_and_unref(spb, &error_fatal);
        sysbus_mmio_map(spb, 0, HPN_SCANPIPE_SPC_BASE);
        sysbus_mmio_map(spb, 1, HPN_SCANPIPE_IN_BASE);
        sysbus_mmio_map(spb, 2, HPN_SCANPIPE_COEF_BASE);
        sysbus_mmio_map(spb, 3, HPN_SCANPIPE_OUT_BASE);
        sysbus_mmio_map(spb, 4, HPN_SCANPIPE_LUTIN_BASE);
        sysbus_mmio_map(spb, 5, HPN_SCANPIPE_CSC_BASE);
        sysbus_mmio_map(spb, 6, HPN_SCANPIPE_LUTOUT_BASE);
        for (int i = 0; i < 3; i++) {
            qemu_irq irq = hpn_src_irq(ms, spsrc[i]);

            if (irq) {
                sysbus_connect_irq(spb, i, irq);
            }
        }
    }
    /*
     * The BSP image scaler: a copy scales the scan
     * through it. Created with the scan data path only, so the default
     * machine keeps its instruction counts.
     */
    if (ms->scanpipe && mech) {
        DeviceState *sc = qdev_new(TYPE_HP_NEPTUNE_SCALER);
        SysBusDevice *scb = SYS_BUS_DEVICE(sc);
        static const uint16_t scsrc[HPN_SCALER_NINST] = {
            HPN_SRC_SCALER0, HPN_SRC_SCALER1
        };

        object_property_add_child(OBJECT(ms), "scaler", OBJECT(sc));
        sysbus_realize_and_unref(scb, &error_fatal);
        sysbus_mmio_map(scb, 0, HPN_SCALER0_BASE);
        sysbus_mmio_map(scb, 1, HPN_SCALER1_BASE);
        for (int i = 0; i < HPN_SCALER_NINST; i++) {
            qemu_irq irq = hpn_src_irq(ms, scsrc[i]);

            if (irq) {
                sysbus_connect_irq(scb, i, irq);
            }
        }
    }
    /* the copy image processor behind /dev/pd, same condition */
    if (ms->scanpipe && mech) {
        DeviceState *pd = qdev_new(TYPE_HP_NEPTUNE_PD);
        SysBusDevice *pdb = SYS_BUS_DEVICE(pd);
        qemu_irq irq = hpn_src_irq(ms, HPN_SRC_PD);

        object_property_add_child(OBJECT(ms), "pd", OBJECT(pd));
        sysbus_realize_and_unref(pdb, &error_fatal);
        sysbus_mmio_map(pdb, 0, HPN_PD_BASE);
        if (irq) {
            sysbus_connect_irq(pdb, 0, irq);
        }
    }
    /* the colour copy's 3x3 matrix engine /dev/mult3x3_2*/
    if (ms->scanpipe && mech) {
        DeviceState *m3 = qdev_new(TYPE_HP_NEPTUNE_M3X3);
        SysBusDevice *m3b = SYS_BUS_DEVICE(m3);
        qemu_irq irq = hpn_src_irq(ms, HPN_SRC_M3X3);

        object_property_add_child(OBJECT(ms), "m3x3", OBJECT(m3));
        sysbus_realize_and_unref(m3b, &error_fatal);
        sysbus_mmio_map(m3b, 0, HPN_M3X3_BASE);
        if (irq) {
            sysbus_connect_irq(m3b, 0, irq);
        }
    }
}

static void hpn_init_devices(HPNeptuneMachineState *ms)
{
    DeviceState *dev;
    SysBusDevice *sbd;
    int i;

    /* interrupt controller -> CPU IRQ/FIQ (no GIC, see NOTES) */
    dev = qdev_new(TYPE_HP_NEPTUNE_INTC);
    object_property_add_child(OBJECT(ms), "intc", OBJECT(dev));
    /*
     * The memory controller's write monitor arrives as FIQ on the printer
     * (hw/intc/hp-neptune-intc.c, "FIQ"); its line never fires in a healthy
     * run, so this changes no existing behaviour.
     */
    if (hpn_src_line(ms, HPN_SRC_MEMPROT) >= 0 &&
        !object_property_get_uint(OBJECT(dev), "fiq-lines", &error_abort)) {
        qdev_prop_set_uint64(dev, "fiq-lines",
                             1ull << hpn_src_line(ms, HPN_SRC_MEMPROT));
    }
    sbd = SYS_BUS_DEVICE(dev);
    sysbus_realize_and_unref(sbd, &error_fatal);
    sysbus_mmio_map(sbd, 0, HPN_INTC_BASE);
    sysbus_connect_irq(sbd, HPN_INTC_OUT_IRQ,
                       qdev_get_gpio_in(DEVICE(ms->cpu), ARM_CPU_IRQ));
    sysbus_connect_irq(sbd, HPN_INTC_OUT_FIQ,
                       qdev_get_gpio_in(DEVICE(ms->cpu), ARM_CPU_FIQ));
    ms->intc = dev;

    /* timers: IRQ sources 0x009..0x00e */
    dev = qdev_new(TYPE_HP_NEPTUNE_TIMER);
    object_property_add_child(OBJECT(ms), "timer", OBJECT(dev));
    sbd = SYS_BUS_DEVICE(dev);
    sysbus_realize_and_unref(sbd, &error_fatal);
    sysbus_mmio_map(sbd, 0, HPN_TIMER_BASE);
    for (i = 0; i < HPN_TIMER_NUM_V1; i++) {    /* timer 6 has no IRQ */
        qemu_irq irq = hpn_src_irq(ms, HPN_SRC_TIMER0 + i);

        if (irq) {
            sysbus_connect_irq(sbd, i, irq);
        }
    }
    ms->timer = HP_NEPTUNE_TIMER(dev);
    hp_neptune_timer_set_reset_hook(ms->timer, hpn_timer_reset_hook, ms);

    /*
     * UARTs: serial0 -> UART0, serial1 -> UART1. UART1 is IRQ source 0x1f;
     * UART0 has no BSP entry (main never opens it), so no line.
     */
    for (i = 0; i < 2; i++) {
        static const char *const names[2] = { "uart0", "uart1" };

        dev = qdev_new(TYPE_HP_NEPTUNE_UART);
        object_property_add_child(OBJECT(ms), names[i], OBJECT(dev));
        qdev_prop_set_chr(dev, "chardev", serial_hd(i));
        qdev_prop_set_bit(dev, "bridge", i == 1 && ms->uart1_bridge);
        sbd = SYS_BUS_DEVICE(dev);
        sysbus_realize_and_unref(sbd, &error_fatal);
        sysbus_mmio_map(sbd, 0, i ? HPN_UART1_BASE : HPN_UART0_BASE);
        ms->uart[i] = dev;
    }
    {
        qemu_irq irq = hpn_src_irq(ms, HPN_SRC_UART1);

        if (irq) {
            sysbus_connect_irq(SYS_BUS_DEVICE(ms->uart[1]), 0, irq);
        }
    }

    /* I2C controller (source 0x25, line 27 on board 0xf) + EEPROM 0xA0, NFC */
    dev = qdev_new(TYPE_HP_NEPTUNE_I2C);
    object_property_add_child(OBJECT(ms), "i2c", OBJECT(dev));
    sbd = SYS_BUS_DEVICE(dev);
    sysbus_realize_and_unref(sbd, &error_fatal);
    sysbus_mmio_map(sbd, 0, HPN_I2C_BASE);
    {
        qemu_irq irq = hpn_src_irq(ms, HPN_SRC_I2C);

        if (irq) {
            sysbus_connect_irq(sbd, 0, irq);
        }
    }
    {
        I2CBus *bus = I2C_BUS(qdev_get_child_bus(dev, "i2c"));
        I2CSlave *ee = i2c_slave_new(TYPE_HP_NEPTUNE_EEPROM,
                                     HPN_EEPROM_ADDR);

        object_property_add_child(OBJECT(ms), "i2c-eeprom", OBJECT(ee));
        if (ms->eeprom_path && *ms->eeprom_path) {
            qdev_prop_set_string(DEVICE(ee), "image", ms->eeprom_path);
        } else {
            warn_report("hp-neptune: no eeprom= image, the EEPROM is blank "
                        "(stage 2 then takes its first-boot path, which "
                        "erases NAND above 0x2700000)");
        }
        qdev_prop_set_bit(DEVICE(ee), "persist", ms->eeprom_persist);
        i2c_slave_realize_and_unref(ee, bus, &error_fatal);

        /* M477fdw touch-to-print NFC tag on the same bus */
        ee = i2c_slave_new("rf430cl330h", HPN_NFC_ADDR);
        object_property_add_child(OBJECT(ms), "i2c-nfc", OBJECT(ee));
        i2c_slave_realize_and_unref(ee, bus, &error_fatal);
    }

    /* Ethernet MAC (source 0x58, line 7 on board 0xf) */
    dev = qdev_new(TYPE_HP_NEPTUNE_UMAC);
    object_property_add_child(OBJECT(ms), "umac", OBJECT(dev));
    qemu_configure_nic_device(dev, true, NULL);
    sbd = SYS_BUS_DEVICE(dev);
    sysbus_realize_and_unref(sbd, &error_fatal);
    sysbus_mmio_map(sbd, 0, HPN_UMAC_BASE);
    {
        qemu_irq irq = hpn_src_irq(ms, HPN_SRC_UMAC);

        if (irq) {
            sysbus_connect_irq(sbd, 0, irq);
        }
    }

    /* control-panel link + idle 4.3-inch touch panel (type 0x75) */
    dev = qdev_new("hp-neptune-panel");
    object_property_add_child(OBJECT(ms), "panel", OBJECT(dev));
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, HPN_PANEL_BASE);
    {
        /* attention interrupt: source 0x73, line 21 on board 0xf */
        qemu_irq irq = hpn_src_irq(ms, HPN_SRC_PANEL);

        if (irq) {
            sysbus_connect_irq(SYS_BUS_DEVICE(dev), 0, irq);
        }
    }

    /* USB 2.0 host (source 0x57, line 15 on board 0xf), empty root ports */
    dev = qdev_new(TYPE_HP_NEPTUNE_EHCI);
    object_property_add_child(OBJECT(ms), "usb-host", OBJECT(dev));
    sbd = SYS_BUS_DEVICE(dev);
    sysbus_realize_and_unref(sbd, &error_fatal);
    sysbus_mmio_map(sbd, 0, HPN_USBH_BASE);
    sysbus_mmio_map(sbd, 1, HPN_USBH_BASE + HPN_EHCI_VENDOR_OFFSET);
    {
        qemu_irq irq = hpn_src_irq(ms, HPN_SRC_USBH);

        if (irq) {
            sysbus_connect_irq(sbd, 0, irq);
        }
    }

    /* USB 2.0 device controller (sources 0x3a / 0x39), cable via bridge */
    dev = qdev_new(TYPE_HP_NEPTUNE_UDC);
    object_property_add_child(OBJECT(ms), "udc", OBJECT(dev));
    sbd = SYS_BUS_DEVICE(dev);
    sysbus_realize_and_unref(sbd, &error_fatal);
    sysbus_mmio_map(sbd, 0, HPN_UDC_BASE);
    {
        qemu_irq irq = hpn_src_irq(ms, HPN_SRC_UDC);

        if (irq) {
            sysbus_connect_irq(sbd, 0, irq);
        }
        irq = hpn_src_irq(ms, HPN_SRC_UDC_GLUE);
        if (irq) {
            sysbus_connect_irq(sbd, 1, irq);
        }
    }

    /* LCD controller for that panel (480x272), no IRQ */
    dev = qdev_new("hp-neptune-lcd");
    object_property_add_child(OBJECT(ms), "lcd", OBJECT(dev));
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, HPN_LCD_TG_BASE);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 1, HPN_LCD_DMA_BASE);
    /* move DMA engine (source 0x40, line 12 on board 0xf) */
    dev = qdev_new(TYPE_HP_NEPTUNE_MOVE);
    object_property_add_child(OBJECT(ms), "move", OBJECT(dev));
    sbd = SYS_BUS_DEVICE(dev);
    sysbus_realize_and_unref(sbd, &error_fatal);
    sysbus_mmio_map(sbd, 0, HPN_MOVE_BASE);
    {
        qemu_irq irq = hpn_src_irq(ms, HPN_SRC_MOVE);

        if (irq) {
            sysbus_connect_irq(sbd, 0, irq);
        }
    }

    /* delta-row compression engine /dev/delta (source 0x41, line 14) */
    dev = qdev_new("hp-neptune-delta");
    object_property_add_child(OBJECT(ms), "delta", OBJECT(dev));
    sbd = SYS_BUS_DEVICE(dev);
    sysbus_realize_and_unref(sbd, &error_fatal);
    sysbus_mmio_map(sbd, 0, HPN_DELTA_BASE);
    {
        qemu_irq irq = hpn_src_irq(ms, HPN_SRC_DELTA);

        if (irq) {
            sysbus_connect_irq(sbd, 0, irq);
        }
    }

    /* system controller: OTP fuses (product id) + thermal sensor */
    dev = qdev_new("hp-neptune-sysctl");
    object_property_add_child(OBJECT(ms), "sysctl", OBJECT(dev));
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, HPN_SYSCTL_BASE);

    /* fax serial interface + Scorpio fax modem and its phone line */
    dev = qdev_new("hp-neptune-faxspi");
    object_property_add_child(OBJECT(ms), "faxspi", OBJECT(dev));
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, HPN_FAXSPI_BASE);
    /*
     * External-interrupt latch: the modem's interrupt is its input 11
     * (BSP resource 0x13); the summary line is as the BSP of board 0xf
     * programs it (seen in a run), so other boards get the latch only.
     * The modem's reset pin (qdev GPIO "reset") is driven by the MICCI2
     * companion chip, which is not on this machine yet: see auto-reset.
     */
    {
        DeviceState *xi = qdev_new("hp-neptune-extint");

        object_property_add_child(OBJECT(ms), "extint", OBJECT(xi));
        sysbus_realize_and_unref(SYS_BUS_DEVICE(xi), &error_fatal);
        sysbus_mmio_map(SYS_BUS_DEVICE(xi), 0, HPN_EXTINT_BASE);
        if (ms->board == 0xf) {
            sysbus_connect_irq(SYS_BUS_DEVICE(xi), 0,
                               qdev_get_gpio_in(ms->intc, HPN_EXTINT_LINE));
        }
        sysbus_connect_irq(SYS_BUS_DEVICE(dev), 0,
                           qdev_get_gpio_in(xi, HPN_EXTINT_FAX));
    }

    /* GPIO bank 0xE02D0000: the fax card's detect line (pin 0) */
    dev = qdev_new("hp-neptune-gpio");
    object_property_add_child(OBJECT(ms), "gpio-d", OBJECT(dev));
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, HPN_GPIO_D_BASE);

    /* image pipeline FX strip decompressor + input DMA (idle) */
    dev = qdev_new("hp-neptune-fx");
    object_property_add_child(OBJECT(ms), "fx", OBJECT(dev));
    sysbus_realize_and_unref(SYS_BUS_DEVICE(dev), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 0, HPN_FX_BASE);
    sysbus_mmio_map(SYS_BUS_DEVICE(dev), 1, HPN_FX_DMA_BASE);

    /* print-video TDMP sequencer (source 0x87, line 36) */
    dev = qdev_new("hp-neptune-tdmp");
    object_property_add_child(OBJECT(ms), "tdmp", OBJECT(dev));
    sbd = SYS_BUS_DEVICE(dev);
    sysbus_realize_and_unref(sbd, &error_fatal);
    sysbus_mmio_map(sbd, 0, HPN_TDMP_BASE);
    {
        qemu_irq irq = hpn_src_irq(ms, HPN_SRC_TDMP);

        if (irq) {
            sysbus_connect_irq(sbd, 0, irq);
        }
    }

    /* print-video top level + 8 video channels (source 0x44, line 19) */
    dev = qdev_new("hp-neptune-video");
    object_property_add_child(OBJECT(ms), "video", OBJECT(dev));
    sbd = SYS_BUS_DEVICE(dev);
    sysbus_realize_and_unref(sbd, &error_fatal);
    sysbus_mmio_map(sbd, 0, HPN_VIDEO_TOP_BASE);
    sysbus_mmio_map(sbd, 1, HPN_VIDEO_CH_BASE);
    sysbus_mmio_map(sbd, 2, HPN_VID_DATADMA_BASE);
    sysbus_mmio_map(sbd, 3, HPN_VID_GRAFITD_BASE);
    sysbus_mmio_map(sbd, 4, HPN_VID_DELTAD_BASE);
    sysbus_mmio_map(sbd, 5, HPN_VID_SCU_BASE);
    sysbus_mmio_map(sbd, 6, HPN_VID_BM_BASE);
    sysbus_mmio_map(sbd, 7, HPN_VID_CSC_BASE);
    /*
     * JpegD colour transform and control: mapped only with the
     * scanner (a colour copy is its only user); otherwise the ranges stay
     * with the MMIO logger, as before.
     */
    if (ms->scanmotor && ms->scanpipe) {
        sysbus_mmio_map(sbd, 8, HPN_VID_JPEGD_CSC_BASE);
        sysbus_mmio_map(sbd, 9, HPN_VID_JPEGD_BASE);
    }
    {
        qemu_irq irq = hpn_src_irq(ms, HPN_SRC_VIDEO);

        if (irq) {
            sysbus_connect_irq(sbd, 0, irq);
        }
    }

    if (ms->micci2) {
        hpn_init_micci2(ms);
    }

    /* Grafit image compression engine /dev/grafit/0 (source 0x3d, line 26) */
    dev = qdev_new("hp-neptune-grafit");
    object_property_add_child(OBJECT(ms), "grafit", OBJECT(dev));
    sbd = SYS_BUS_DEVICE(dev);
    sysbus_realize_and_unref(sbd, &error_fatal);
    sysbus_mmio_map(sbd, 0, HPN_GRAFIT_BASE);
    {
        qemu_irq irq = hpn_src_irq(ms, HPN_SRC_GRAFIT);

        if (irq) {
            sysbus_connect_irq(sbd, 0, irq);
        }
    }

    /* hardware Flate decompressor /dev/flate/ (source 0xb9, line 55) */
    dev = qdev_new("hp-neptune-flate");
    object_property_add_child(OBJECT(ms), "flate", OBJECT(dev));
    sbd = SYS_BUS_DEVICE(dev);
    sysbus_realize_and_unref(sbd, &error_fatal);
    sysbus_mmio_map(sbd, 0, HPN_FLATE_BASE);
    {
        qemu_irq irq = hpn_src_irq(ms, HPN_SRC_FLATE);

        if (irq) {
            sysbus_connect_irq(sbd, 0, irq);
        }
    }
}

static void hpn_cpu_reset(void *opaque)
{
    HPNeptuneMachineState *ms = opaque;
    MachineState *m = MACHINE(ms);
    ARMCPU *cpu = ms->cpu;
    CPUState *cs = CPU(cpu);
    CPUARMState *env = &cpu->env;
    uint32_t ramsize = m->ram_size;
    uint8_t buf[4];

    cpu_reset(cs);

    /*
     * MMU/cache state stage 1 leaves. EE is already in reset_sctlr via
     * cfgend=on; set it again for clarity. AFE: stage 1 sets it
     * (stage1 0x7430 "|= 0x20000000", B-isa REPORT section 2) and no stage
     * clears it.
     */
    env->cp15.sctlr_el[1] |= SCTLR_M | SCTLR_C | SCTLR_I | SCTLR_Z |
                             SCTLR_AFE | SCTLR_EE;
    env->cp15.sctlr_el[1] &= ~(SCTLR_B | SCTLR_V);
    env->cp15.ttbr0_el[1] = ms->ttbr0;
    env->cp15.tcr_el[1] = 0;
    env->cp15.dacr_ns = 0x55555555;

    /* banked stack pointers */
    env->banked_r13[BANK_IRQ] = HPN_SP_IRQ;
    env->banked_r13[BANK_FIQ] = HPN_SP_FIQ;
    env->banked_r13[BANK_ABT] = HPN_SP_ABT;
    env->banked_r13[BANK_UND] = HPN_SP_UND;
    env->banked_r13[BANK_SVC] = HPN_SP_SVC;

    /*
     * SVC with IRQ/FIQ unmasked, as stage 1 leaves it ("msr cpsr_c, #0x13"
     * at 0xF00403EC); A clear (see HPN_RESET_CPSR); E (big-endian data) set.
     */
    cpsr_write(env, HPN_RESET_CPSR, 0xffffffff, CPSRWriteRaw);
    env->regs[13] = HPN_SP_SVC;
    env->regs[0] = ramsize;
    env->regs[1] = 0;
    cpu_set_pc(cs, ms->entry);

    arm_rebuild_hflags(env);
    tlb_flush(cs);

    /* stage 1 stores the firmware RAM size at [0x1F800] (BE word) */
    stl_be_p(buf, ramsize);
    address_space_write(&address_space_memory, HPN_BOOTARG_ADDR,
                        MEMTXATTRS_UNSPECIFIED, buf, sizeof(buf));
}

static void hpn_load_flash(HPNeptuneMachineState *ms)
{
    uint8_t *p = memory_region_get_ram_ptr(&ms->flash);
    g_autofree char *data = NULL;
    g_autoptr(GError) gerr = NULL;
    gsize len;

    memset(p, 0xff, HPN_FLASH_SIZE);    /* erased flash */
    if (!ms->flash_path || !*ms->flash_path) {
        warn_report("hp-neptune: no flash= image, 0xF0000000 reads 0xFF");
        return;
    }
    if (!g_file_get_contents(ms->flash_path, &data, &len, &gerr)) {
        error_report("hp-neptune: cannot read flash '%s': %s",
                     ms->flash_path, gerr->message);
        exit(1);
    }
    if (len > HPN_FLASH_SIZE) {
        error_report("hp-neptune: flash image '%s' is %zu bytes, max %u",
                     ms->flash_path, (size_t)len, (unsigned)HPN_FLASH_SIZE);
        exit(1);
    }
    memcpy(p, data, len);
}

static void hpn_init(MachineState *machine)
{
    HPNeptuneMachineState *ms = HP_NEPTUNE_MACHINE(machine);
    MemoryRegion *sysmem = get_system_memory();
    Object *cpuobj;
    DeviceState *dev;
    SysBusDevice *sbd;

    if (machine->ram_size > 1 * GiB) {
        error_report("hp-neptune: RAM size must be at most 1 GiB "
                     "(alias at 0x40000000)");
        exit(1);
    }

    cpuobj = object_new(machine->cpu_type);
    object_property_set_bool(cpuobj, "cfgend", true, &error_fatal);
    if (object_property_find(cpuobj, "has_el3")) {
        object_property_set_bool(cpuobj, "has_el3", false, &error_fatal);
    }
    if (object_property_find(cpuobj, "reset-cbar")) {
        object_property_set_int(cpuobj, "reset-cbar", HPN_A9_PERIPH_BASE,
                                &error_fatal);
    }
    qdev_realize(DEVICE(cpuobj), NULL, &error_fatal);
    ms->cpu = ARM_CPU(cpuobj);
    object_unref(cpuobj);

    /* DRAM at 0 and its (uncached on hardware) alias at 0x40000000 */
    memory_region_add_subregion(sysmem, 0, machine->ram);
    memory_region_init_alias(&ms->ram_alias, OBJECT(ms), "hp-neptune.ram-alias",
                             machine->ram, 0, machine->ram_size);
    memory_region_add_subregion(sysmem, HPN_RAM_ALIAS_BASE, &ms->ram_alias);

    /* SPI flash window */
    /*
     * Owner NULL: memory_region_init_rom casts the owner with DEVICE for
     * migration naming (system/memory.c memory_region_register_ram), and a
     * machine is not a device. The RAM block is registered under its name.
     */
    memory_region_init_rom(&ms->flash, NULL, "hp-neptune.flash",
                           HPN_FLASH_SIZE, &error_fatal);
    memory_region_add_subregion(sysmem, HPN_FLASH_BASE, &ms->flash);
    hpn_load_flash(ms);

    /* bring-up I/O: catch-all logger (low priority) + trace port */
    dev = qdev_new(TYPE_HP_NEPTUNE_IO);
    if (ms->log_path) {
        qdev_prop_set_string(dev, "log", ms->log_path);
    }
    if (ms->rules_path) {
        qdev_prop_set_string(dev, "rules", ms->rules_path);
    }
    qdev_prop_set_uint32(dev, "stall-threshold", ms->stall_threshold);
    qdev_prop_set_bit(dev, "stall-exit", ms->stall_exit);
    qdev_prop_set_bit(dev, "fault-exit", ms->fault_exit);
    object_property_add_child(OBJECT(ms), "io", OBJECT(dev));
    sbd = SYS_BUS_DEVICE(dev);
    sysbus_realize_and_unref(sbd, &error_fatal);
    sysbus_mmio_map_overlap(sbd, HPN_IO_MMIO_LO, HPN_IO_LO_BASE, -1000);
    sysbus_mmio_map_overlap(sbd, HPN_IO_MMIO_HI, HPN_IO_HI_BASE, -1000);
    sysbus_mmio_map_overlap(sbd, HPN_IO_MMIO_TRACE, HPN_IO_TRACE_BASE, 0);
    ms->io = HP_NEPTUNE_IO(dev);

    if (ms->board < 0xd || ms->board > 0xf) {
        error_report("hp-neptune: board must be 0xd, 0xe or 0xf");
        exit(1);
    }
    hpn_init_devices(ms);

    /*
     * L2 cache controller (PL310 layout) at A9 private base + 0x2000, over
     * the catch-all: same answers as the bring-up rules, no per-access log
     *
     */
    dev = qdev_new(TYPE_HP_NEPTUNE_L2C);
    object_property_add_child(OBJECT(ms), "l2c", OBJECT(dev));
    hpn_l2c_set_io(dev, ms->io);
    sbd = SYS_BUS_DEVICE(dev);
    sysbus_realize_and_unref(sbd, &error_fatal);
    sysbus_mmio_map(sbd, 0, HPN_A9_PERIPH_BASE + 0x2000);

    /*
     * What software can see of the caches: where a store goes, the cache
     * maintenance operations (CP15 c7 and the L2 controller), and the
     * opt-in strict instruction-fetch model (hw/arm/hp-neptune-cache.c)
     */
    ms->cache = hpn_cache_new(OBJECT(ms), ms->cpu, machine->ram, ms->io);
    hpn_cache_set_l2c(ms->cache, dev);
    hpn_l2c_set_cache(dev, ms->cache);

    /*
     * Memory controller region write monitor ("TEXT WRITE"), over the
     * trace-port page of the catch-all (hw/misc/hp-neptune-memprot.c)
     */
    dev = qdev_new(TYPE_HP_NEPTUNE_MEMPROT);
    object_property_add_child(OBJECT(ms), "memprot", OBJECT(dev));
    hpn_memprot_setup(dev, ms->io, ms->cache, machine->ram);
    sbd = SYS_BUS_DEVICE(dev);
    sysbus_realize_and_unref(sbd, &error_fatal);
    sysbus_mmio_map_overlap(sbd, HPN_MEMPROT_MMIO_SUMMARY,
                            HPN_MEMPROT_SUMMARY_BASE, 1);
    sysbus_mmio_map_overlap(sbd, HPN_MEMPROT_MMIO_PORTS,
                            HPN_MEMPROT_PORTS_BASE, 1);
    {
        qemu_irq irq = hpn_src_irq(ms, HPN_SRC_MEMPROT);

        if (irq) {
            sysbus_connect_irq(sbd, 0, irq);
        }
    }

    /* print-video line buffers (TDMP op 0x14 target): quiet word store */
    dev = qdev_new(TYPE_HP_NEPTUNE_L2C);
    object_property_add_child(OBJECT(ms), "linebuf", OBJECT(dev));
    qdev_prop_set_uint32(dev, "base", HPN_LINEBUF_BASE);
    qdev_prop_set_uint32(dev, "words", HPN_LINEBUF_SIZE / 4);
    qdev_prop_set_bit(dev, "l2c", false);
    hpn_l2c_set_io(dev, ms->io);
    sbd = SYS_BUS_DEVICE(dev);
    sysbus_realize_and_unref(sbd, &error_fatal);
    sysbus_mmio_map(sbd, 0, HPN_LINEBUF_BASE);

    /*
     * Opal print-pipeline registers 0xE4000000.. (toner accumulators, AHT
     * screens, JD, scaler, trap, interpolator) that the TDMP programs load
     * and save per strip: quiet word store (hw/misc/hp-neptune-opal.c, BN)
     */
    dev = qdev_new(TYPE_HP_NEPTUNE_OPAL);
    object_property_add_child(OBJECT(ms), "opal", OBJECT(dev));
    hpn_opal_set_io(dev, ms->io);
    sbd = SYS_BUS_DEVICE(dev);
    sysbus_realize_and_unref(sbd, &error_fatal);
    for (int w = 0; w < HPN_OPAL_NWIN; w++) {
        sysbus_mmio_map(sbd, w, hpn_opal_window_base(w));
    }

    /* NAND controller + bootloader HW-ECC block, above the catch-all */
    dev = qdev_new(TYPE_HP_NEPTUNE_NAND);
    object_property_add_child(OBJECT(ms), "nand", OBJECT(dev));
    sbd = SYS_BUS_DEVICE(dev);
    sysbus_realize_and_unref(sbd, &error_fatal);
    sysbus_mmio_map(sbd, HPN_NAND_MMIO_CTRL, HPN_NAND_CTRL_BASE);
    sysbus_mmio_map(sbd, HPN_NAND_MMIO_ECC, HPN_NAND_ECC_BASE);

    /* busy-wait loops: fast-forward under -icount (hp-neptune-spin.c) */
    if (ms->spin_skip && ms->spin_table && *ms->spin_table) {
        hp_neptune_spin_register(ms->timer, machine->ram_size, ms->spin_table,
                                 &error_fatal);
    }

    arm_set_exception_hook(ms->cpu, hpn_exception_hook, ms);
    qemu_register_reset(hpn_cpu_reset, ms);

    hp_neptune_io_info(ms->io, "hp-neptune ram=0x%" PRIx64 " entry=0x%08x "
                       "ttbr0=0x%08x flash=%s cpu=%s",
                       (uint64_t)machine->ram_size, ms->entry, ms->ttbr0,
                       ms->flash_path ? ms->flash_path : "-",
                       machine->cpu_type);
}

/* ---- properties ---- */

#define HPN_STR_PROP(field)                                                 \
static char *hpn_get_##field(Object *obj, Error **errp)                     \
{                                                                           \
    return g_strdup(HP_NEPTUNE_MACHINE(obj)->field);                        \
}                                                                           \
static void hpn_set_##field(Object *obj, const char *v, Error **errp)       \
{                                                                           \
    HPNeptuneMachineState *ms = HP_NEPTUNE_MACHINE(obj);                    \
    g_free(ms->field);                                                      \
    ms->field = g_strdup(v);                                                \
}

HPN_STR_PROP(flash_path)
HPN_STR_PROP(spin_table)
HPN_STR_PROP(log_path)
HPN_STR_PROP(rules_path)
HPN_STR_PROP(eeprom_path)

#define HPN_BOOL_PROP(field)                                                \
static bool hpn_get_##field(Object *obj, Error **errp)                      \
{                                                                           \
    return HP_NEPTUNE_MACHINE(obj)->field;                                  \
}                                                                           \
static void hpn_set_##field(Object *obj, bool v, Error **errp)              \
{                                                                           \
    HP_NEPTUNE_MACHINE(obj)->field = v;                                     \
}

HPN_BOOL_PROP(stall_exit)
HPN_BOOL_PROP(fault_exit)
HPN_BOOL_PROP(fault_stop)

static char *hpn_get_last_fault(Object *obj, Error **errp)
{
    HPNeptuneMachineState *ms = HP_NEPTUNE_MACHINE(obj);

    return g_strdup(ms->last_fault ? ms->last_fault : "");
}
HPN_BOOL_PROP(eeprom_persist)
HPN_BOOL_PROP(uart1_bridge)
HPN_BOOL_PROP(spin_skip)
HPN_BOOL_PROP(micci2)
HPN_BOOL_PROP(scanmotor)
HPN_BOOL_PROP(scanpipe)
HPN_BOOL_PROP(rtc)

/*
 * nand-boot-map: the 256 sections from 0xF0000000 as a NAND-booted unit has
 * them.
 * Written to the table TTBR0 points at, big-endian
 * as the firmware's tables are, then the TLB is dropped as the firmware's
 * section writer does (TLBIALL).
 */
static bool hpn_get_nand_boot_map(Object *obj, Error **errp)
{
    HPNeptuneMachineState *ms = HP_NEPTUNE_MACHINE(obj);
    uint32_t table;

    if (!ms->cpu) {
        return false;
    }
    table = ms->cpu->env.cp15.ttbr0_el[1] & ~0x3fffu;
    for (uint32_t i = 0xf00; i < 0x1000; i++) {
        uint8_t buf[4];

        address_space_read(&address_space_memory, table + i * 4,
                           MEMTXATTRS_UNSPECIFIED, buf, 4);
        if (ldl_be_p(buf) != ((i << 20) | 2)) {
            return false;
        }
    }
    return true;
}

static void hpn_set_nand_boot_map(Object *obj, bool value, Error **errp)
{
    HPNeptuneMachineState *ms = HP_NEPTUNE_MACHINE(obj);
    uint32_t table;

    if (!value) {
        return;
    }
    if (!ms->cpu || !(ms->cpu->env.cp15.sctlr_el[1] & SCTLR_M) ||
        !(ms->cpu->env.cp15.ttbr0_el[1] & ~0x3fffu)) {
        error_setg(errp, "nand-boot-map: no translation table yet; set it "
                   "with qom-set once the main firmware runs");
        return;
    }
    table = ms->cpu->env.cp15.ttbr0_el[1] & ~0x3fffu;
    for (uint32_t i = 0xf00; i < 0x1000; i++) {
        uint8_t buf[4];

        stl_be_p(buf, (i << 20) | 2);
        address_space_write(&address_space_memory, table + i * 4,
                            MEMTXATTRS_UNSPECIFIED, buf, 4);
    }
    /* from the monitor's thread: queued for the CPU */
    tlb_flush_all_cpus_synced(CPU(ms->cpu));
    hp_neptune_io_info(ms->io, "NAND-BOOT-MAP 0xF0000000-0xFFFFFFFF made "
                       "no-access in the table at 0x%08x", table);
}

/*
 * mmu-state: the CPU's translation and fault registers, for the proofs and
 * the debugger (read only; the firmware has no shell command that prints
 * them, so on the printer they are known from its code alone).
 */
static char *hpn_get_mmu_state(Object *obj, Error **errp)
{
    HPNeptuneMachineState *ms = HP_NEPTUNE_MACHINE(obj);
    CPUARMState *env;

    if (!ms->cpu) {
        return g_strdup("");
    }
    env = &ms->cpu->env;
    return g_strdup_printf("sctlr=0x%08x ttbr0=0x%08x ttbr1=0x%08x "
                           "ttbcr=0x%08x dacr=0x%08x prrr=0x%08x nmrr=0x%08x "
                           "vbar=0x%08x dfsr=0x%08x dfar=0x%08x ifsr=0x%08x "
                           "ifar=0x%08x cpsr=0x%08x",
                           (uint32_t)env->cp15.sctlr_el[1],
                           (uint32_t)env->cp15.ttbr0_el[1],
                           (uint32_t)env->cp15.ttbr1_el[1],
                           (uint32_t)env->cp15.tcr_el[1],
                           (uint32_t)env->cp15.dacr_ns,
                           (uint32_t)env->cp15.mair_el[1],
                           (uint32_t)(env->cp15.mair_el[1] >> 32),
                           (uint32_t)env->cp15.vbar_el[1],
                           (uint32_t)env->cp15.dfsr_ns,
                           (uint32_t)env->cp15.dfar_ns,
                           (uint32_t)env->cp15.ifsr_ns,
                           (uint32_t)env->cp15.ifar_ns,
                           cpsr_read(env));
}

static void hpn_instance_init(Object *obj)
{
    HPNeptuneMachineState *ms = HP_NEPTUNE_MACHINE(obj);

    ms->entry = 0x509C4;
    ms->ttbr0 = 0x3C001;
    ms->stall_threshold = 10000;
    ms->board = 0xf;
    ms->spin_skip = true;
    ms->micci2 = true;
    /*
     * On by default, with the scan data path (scandata) and device 5's
     * motor supply on: the boot's home moves complete, the boot
     * calibration gets its lines and the scanner reaches idle. Measured:
 * 0.772 M
     * instructions per virtual second against 0.777 with scanservo=off
     * (baseline NAND), 3.809 against 3.825 (configured unit, cord in).
     * The cost main 59dfe0918 saw with the model on and the supply off is
     * not the model's: the servo then never ticks (supply off, no move),
     * and the extra instructions of that run are a one-off burst of RSA
     * key generation whose length
     * depends on the random state, which any device timing change moves.
     * Re-measured on series (scaler, copy pipeline, ADF): idle
     * 0.768 M instructions per virtual second (100..220 s); against main
     * 3d02cbfe5, boot-ready moves by -4,613 / -4,610
     * instructions and job-ready by +389,757 / +389,950.
     * scanservo=off gives the machine from before this change (the
     * scaler, pd, mult3x3 and JpegD blocks need scanservo=on too).
     */
    ms->scanmotor = true;
    ms->scanpipe = true;

    object_property_add_uint32_ptr(obj, "entry", &ms->entry,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_set_description(obj, "entry",
                                    "Reset PC (default 0x509C4, stage 2)");
    object_property_add_uint32_ptr(obj, "ttbr0", &ms->ttbr0,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_set_description(obj, "ttbr0",
                                    "Reset TTBR0 (default 0x3C001)");
    object_property_add_uint32_ptr(obj, "stall-threshold",
                                   &ms->stall_threshold,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_add_uint32_ptr(obj, "board", &ms->board,
                                   OBJ_PROP_FLAG_READWRITE);
    object_property_set_description(obj, "board",
                                    "Board id selecting the IRQ line map: "
                                    "0xd, 0xe or 0xf (default)");
    object_property_set_description(obj, "stall-threshold",
                                    "Reads of one address by one PC "
                                    "before STALL (0 = off, default 10000)");
}

static void hpn_class_init(ObjectClass *oc, const void *data)
{
    MachineClass *mc = MACHINE_CLASS(oc);
    static const char * const valid_cpu_types[] = {
        ARM_CPU_TYPE_NAME("cortex-a9"),
        NULL
    };

    mc->desc = "HP neptune SoC (Color LaserJet MFP M477), bring-up model";
    mc->init = hpn_init;
    mc->max_cpus = 1;
    mc->default_cpu_type = ARM_CPU_TYPE_NAME("cortex-a9");
    mc->valid_cpu_types = valid_cpu_types;
    mc->default_ram_size = 256 * MiB;
    mc->default_ram_id = "hp-neptune.ram";
    mc->no_parallel = 1;
    mc->no_floppy = 1;
    mc->no_cdrom = 1;

    object_class_property_add_str(oc, "flash", hpn_get_flash_path,
                                  hpn_set_flash_path);
    object_class_property_set_description(oc, "flash",
        "Raw flash image (<= 16 MiB) mapped read-only at 0xF0000000");
    object_class_property_add_str(oc, "log", hpn_get_log_path,
                                  hpn_set_log_path);
    object_class_property_set_description(oc, "log",
        "Log file for TRACE/MMIO/STALL/FAULT/INFO lines (default stderr)");
    object_class_property_add_str(oc, "mmio-rules", hpn_get_rules_path,
                                  hpn_set_rules_path);
    object_class_property_set_description(oc, "mmio-rules",
        "Rule file for the unknown-MMIO logger");
    object_class_property_add_bool(oc, "stall-exit", hpn_get_stall_exit,
                                   hpn_set_stall_exit);
    object_class_property_set_description(oc, "stall-exit",
        "Exit QEMU with status 3 at the first STALL");
    object_class_property_add_bool(oc, "fault-exit", hpn_get_fault_exit,
                                   hpn_set_fault_exit);
    object_class_property_set_description(oc, "fault-exit",
        "Exit QEMU with status 4 at the first FAULT");
    object_class_property_add_bool(oc, "fault-stop", hpn_get_fault_stop,
                                   hpn_set_fault_stop);
    object_class_property_set_description(oc, "fault-stop",
        "Debugging: at an undefined instruction, prefetch or data abort or "
        "BKPT, log FAULT + FAULT-STOP lines and stop the VM at the vector "
        "(as a gdb breakpoint: T05, runstate debug) instead of exiting or "
        "running the firmware handler; overrides fault-exit (default off)");
    object_class_property_add_str(oc, "last-fault", hpn_get_last_fault, NULL);
    object_class_property_set_description(oc, "last-fault",
        "JSON report of the last fault-stop (empty: none)");
    object_class_property_add_str(oc, "eeprom", hpn_get_eeprom_path,
                                  hpn_set_eeprom_path);
    object_class_property_set_description(oc, "eeprom",
        "Raw image of the I2C EEPROM at 0xA0 (24C128, 16 KiB; shorter files "
        "are padded with 0xFF). Default: blank");
    object_class_property_add_bool(oc, "eeprom-persist",
                                   hpn_get_eeprom_persist,
                                   hpn_set_eeprom_persist);
    object_class_property_set_description(oc, "eeprom-persist",
        "Write EEPROM changes back to the eeprom= file (default off: changes "
        "live in RAM and in snapshots only)");
    object_class_property_add_bool(oc, "uart1-bridge", hpn_get_uart1_bridge,
                                   hpn_set_uart1_bridge);
    object_class_property_set_description(oc, "uart1-bridge",
        "Run UART1 (serial1) as a lockstep bridge (framed, "
        "lockstep) instead of a byte stream; see hp-neptune-uart.c");
    object_class_property_add_str(oc, "spin-table", hpn_get_spin_table,
                                  hpn_set_spin_table);
    object_class_property_set_description(oc, "spin-table",
        "Text file that lists the firmware's busy-wait loops for spin-skip "
        "(default none; format in hp-neptune-spin.c)");
    object_class_property_add_bool(oc, "spin-skip", hpn_get_spin_skip,
                                   hpn_set_spin_skip);
    object_class_property_set_description(oc, "spin-skip",
        "With -icount: account the busy-wait loops of spin-table (idle, "
        "timer delay polls) arithmetically instead of executing every "
        "iteration; guest execution is identical (default on)");
    object_class_property_add_bool(oc, "micci", hpn_get_micci2,
                                   hpn_set_micci2);
    object_class_property_set_description(oc, "micci",
        "MICCI2 serial bus with device 5 (RTC, amp, boot config, motor "
        "drivers) and the two Bolt scanner AFEs (default on; off = the "
        "range is left to the MMIO logger)");
    object_class_property_add_bool(oc, "scanservo", hpn_get_scanmotor,
                                   hpn_set_scanmotor);
    object_class_property_set_description(oc, "scanservo",
        "Scanner servo block (sample timers, encoder counters, ADF paper "
        "sensors at 0xE2400040 / 0xE2402180) with the flatbed and ADF "
        "motors behind it, /machine/scanmotor, driven by device 5 (needs "
        "micci=on; default on; "
        "off = the ranges are left to the MMIO logger)");
    object_class_property_add_bool(oc, "scandata", hpn_get_scanpipe,
                                   hpn_set_scanpipe);
    object_class_property_set_description(oc, "scandata",
        "Scanner pixel control (0xE2800000), scan pipe DMA (0xE2500000, "
        "0xE2510000, 0xE2550000) and the CIS sensor with the original on "
        "the glass, /machine/scanpipe (needs micci=on and scanservo=on; "
        "default on; off = the ranges are left to the MMIO logger)");
    object_class_property_add_bool(oc, "nand-boot-map", hpn_get_nand_boot_map,
                                   hpn_set_nand_boot_map);
    object_class_property_set_description(oc, "nand-boot-map",
        "Run-time action (qom-set on a machine whose main firmware runs): "
        "make the first-level table's 0xF0000000-0xFFFFFFFF sections "
        "no-access, as on a printer that booted from NAND. The emulator's "
        "stage 2 takes the SPI-flash path and leaves 0xF00xxxxx (flash "
        "window) and 0xF80xxxxx mapped; a NAND-booted unit faults there "
        "(seen in a real table dump). Reads back "
        "whether those sections are no-access now");
    object_class_property_add_str(oc, "mmu-state", hpn_get_mmu_state, NULL);
    object_class_property_set_description(oc, "mmu-state",
        "Read only: SCTLR, TTBR0/1, TTBCR, DACR, PRRR, NMRR, VBAR, the "
        "data and instruction fault status and address registers, CPSR");
    object_class_property_add_bool(oc, "rtc", hpn_get_rtc, hpn_set_rtc);
    object_class_property_set_description(oc, "rtc",
        "Accepted for old command lines; no effect: the board's RTC is device 5 on "
        "MICCI2 (micci=on), always running from -global "
        "hp-neptune-dev5.time-s (seconds since 2000-01-01, default 0) in "
        "virtual time, never host time; -global hp-neptune-dev5.regs=HEX "
        "restores its control registers 0x60..0x73");
}

static const TypeInfo hpn_machine_types[] = {
    {
        .name = TYPE_HP_NEPTUNE_MACHINE,
        .parent = TYPE_MACHINE,
        .instance_size = sizeof(HPNeptuneMachineState),
        .instance_init = hpn_instance_init,
        .class_init = hpn_class_init,
        .is_available = target_base_arm,
    },
};

DEFINE_TYPES(hpn_machine_types)
