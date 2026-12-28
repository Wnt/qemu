/*
 * Load snapshots written by the QEMU of Proxmox VE
 *
 * That QEMU puts a section "pbs-state" into every snapshot, with the dirty
 * bitmaps of its backup library. There is no such library here, and the guest
 * does not know of them: read the section and drop it. Nothing is written.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/error-report.h"
#include "migration/misc.h"
#include "migration/register.h"
#include "migration/vmstate.h"
#include "qemu-file.h"

static int pbs_state_load(QEMUFile *f, void *opaque, int version_id)
{
    uint64_t left = qemu_get_be64(f);
    uint8_t buf[4096];

    while (left) {
        size_t want = MIN(left, sizeof(buf));

        if (qemu_get_buffer(f, buf, want) != want) {
            error_report("pbs-state: the snapshot ends too early");
            return -EIO;
        }
        left -= want;
    }
    return 0;
}

static const SaveVMHandlers pbs_state_handlers = {
    .load_state = pbs_state_load,
};

void pbs_state_compat_init(void)
{
    register_savevm_live("pbs-state", 0, 1, &pbs_state_handlers, NULL);
}
