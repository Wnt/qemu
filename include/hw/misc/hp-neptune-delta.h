/*
 * HP "neptune" SoC (Color LaserJet MFP M477) delta-row codec: what other
 * devices may ask of it.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#ifndef HW_MISC_HP_NEPTUNE_DELTA_H
#define HW_MISC_HP_NEPTUNE_DELTA_H

/*
 * Decode one delta-row stream (one column: own seed row, all-zero before
 * the first row) of up to `rows` rows of `w` bytes into out (rows * w
 * bytes). The print pipeline's DeltaD front end (hp-neptune-video) reads
 * the 2-bit object tag strips with it. Returns false on a malformed
 * stream; *rows_done = complete rows decoded.
 */
bool hpn_delta_unpack(const uint8_t *in, size_t len, uint8_t *out,
                      uint32_t w, uint32_t rows, uint32_t *rows_done);

#endif
