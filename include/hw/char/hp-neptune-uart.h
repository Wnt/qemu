/*
 * HP "neptune" SoC (Color LaserJet MFP M477) UART.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#ifndef HW_CHAR_HP_NEPTUNE_UART_H
#define HW_CHAR_HP_NEPTUNE_UART_H

#include "hw/core/sysbus.h"
#include "chardev/char-fe.h"
#include "qom/object.h"

#define TYPE_HP_NEPTUNE_UART "hp-neptune-uart"
OBJECT_DECLARE_SIMPLE_TYPE(HPNeptuneUARTState, HP_NEPTUNE_UART)

#define HPN_UART_MMIO_SIZE  0x100
#define HPN_UART_FIFO       16      /* RX FIFO depth */
#define HPN_UART_TXFIFO     16      /* TX FIFO + shifter depth */
#define HPN_UART_TXBUF      256     /* bridge: request bytes per exchange */
#define HPN_UART_RXQ        4096    /* bridge: reply bytes waiting for the wire */

struct HPNeptuneUARTState {
    SysBusDevice parent_obj;

    MemoryRegion iomem;
    CharFrontend chr;
    qemu_irq irq;
    QEMUTimer *tx_timer;
    QEMUTimer *rx_timer;

    /* properties */
    bool bridge;
    bool bridge_timed;
    uint8_t bridge_eof;
    uint32_t clock_hz;

    uint32_t lcr;           /* +0x00 */
    uint32_t div;           /* +0x08 */
    uint32_t istat;         /* +0x0c latched bits */
    uint32_t ien;           /* +0x10 */
    uint32_t enable;        /* +0x1c */
    uint32_t reg20;         /* +0x20 */
    uint8_t rx_fifo[HPN_UART_FIFO];
    uint32_t rx_head;
    uint32_t rx_count;

    /* TX line: bytes in FIFO + shifter, next byte-complete time (-1 idle) */
    uint32_t tx_count;
    int64_t tx_due;

    /* bridge mode */
    uint8_t tx_buf[HPN_UART_TXBUF];
    uint32_t tx_len;
    uint8_t rxq[HPN_UART_RXQ];
    uint32_t rxq_head;
    uint32_t rxq_count;
    int64_t rx_due;         /* next reply byte lands in the FIFO (-1 none) */
    uint32_t exchanges;
    bool dead;

    /* timed bridge: the peer's next poll (absolute virtual ns, 0 = none) */
    QEMUTimer *poll_timer;
    int64_t poll_at;
    uint32_t polls;
    Object *video;          /* cached hp-neptune-video, for the header */
};

#endif
