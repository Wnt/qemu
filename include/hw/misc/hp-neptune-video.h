/*
 * HP "neptune" SoC (Color LaserJet MFP M477) print-video path: what other
 * devices may ask of it.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#ifndef HW_MISC_HP_NEPTUNE_VIDEO_H
#define HW_MISC_HP_NEPTUNE_VIDEO_H

#include "qom/object.h"

/*
 * Pages whose video has ended on every colour (the line-count interrupt,
 * bit 6, of the last plane of each colour), counted since reset. The timed
 * engine bridge of hp-neptune-uart reports it to the engine peer.
 */
uint32_t hpn_video_pages_done(Object *obj);

/*
 * engine-top=on: the engine's /TOP, at virtual time `at` (ns); every
 * channel armed then raises its /TOP interrupt. Ignored otherwise.
 */
void hpn_video_engine_top(Object *obj, int64_t at);

/*
 * A video channel's Control has bit 24 set: the page is set up for a Madrid
 * engine (field 24:21 = 8, engine id 0x1E; Epic engines write 6). The TDMP
 * turns its band lock on for such pages.
 */
bool hpn_video_madrid(Object *obj);

#endif
