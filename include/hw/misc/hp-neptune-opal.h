/*
 * HP "neptune" SoC: Opal print-pipeline register block at 0xE4000000.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */
#ifndef HW_MISC_HP_NEPTUNE_OPAL_H
#define HW_MISC_HP_NEPTUNE_OPAL_H

#include "hw/arm/hp-neptune-io.h"

#define TYPE_HP_NEPTUNE_OPAL "hp-neptune-opal"
#define HPN_OPAL_BASE        0xE4000000u
#define HPN_OPAL_NWIN        4

/* the catch-all whose word state a pre-device snapshot holds for these windows */
void hpn_opal_set_io(DeviceState *dev, HPNeptuneIOState *io);
/* bus address of MMIO window w (0..HPN_OPAL_NWIN-1) */
uint32_t hpn_opal_window_base(int w);

/*
 * For the print-video model (screening): the stored words of `nwords`
 * registers from bus address `addr` (host order, no bus access, no side
 * effect), or NULL when the range is not inside one window.
 */
const uint32_t *hpn_opal_words(DeviceState *dev, uint32_t addr,
                               uint32_t nwords);
/*
 * Writes to the AHT table RAMs (LinescreenEven/Odd, Hitone, Position:
 * 0xE4008000..0xE400E3FF) counted since the device was created (not
 * migrated): tells a reader whether the tables were reloaded.
 */
uint32_t hpn_opal_aht_writes(DeviceState *dev);
/*
 * Writes of 1 to bit 31 of AHTConfig0 (0xE400E800) counted since the device
 * was created (not migrated). The firmware writes 0x80005000 there as
 * the first AHT access of the first strip of every run of strips it starts
 * (three bands at a time), where the other strips restore the saved
 * RoundingSeed and Linescreen VertState instead: the block's state reset.
 */
uint32_t hpn_opal_aht_resets(DeviceState *dev);

#endif
