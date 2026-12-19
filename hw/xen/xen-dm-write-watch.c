/*
 * Watching device model writes to guest frames
 *
 * QEMU writes guest memory through its own mappings of the domain's frames.
 * A tool that shows the guest other frames in place of some of its own
 * (an altp2m view used for introspection) does not see such a write: the
 * guest keeps running on the substitute while the frame behind it has new
 * content.
 *
 * Such a tool registers a bitmap of the frames it watches and the altp2m
 * view that the guest runs in. After a write to a watched frame QEMU
 * revokes all access to the frame in that view. A vCPU that gets to the
 * frame stops with a mem_access event for the tool; the tool brings its
 * substitute up to date and sets the access again. QEMU does not tell the
 * tool or wait for it and the domain is not paused. A second bitmap tells
 * the tool which frames QEMU has revoked the access to, so that it knows
 * such a mem_access event from any other. The watch ends with the monitor
 * connection that registered it.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "qemu/atomic.h"
#include "qemu/error-report.h"
#include "qemu/main-loop.h"
#include "qapi/error.h"
#include "qapi/qapi-commands-misc.h"
#include "monitor/monitor.h"
#include "system/xen.h"
#include "hw/xen/xen_native.h"
#include "hw/xen/xen-dm-write-watch.h"
#include "trace.h"

/* Protected by the BQL */
static struct {
    bool active;            /* also read without the BQL (atomically) */
    uint8_t *bitmap;        /* shared with the tool: the watched frames */
    uint8_t *revoked;       /* follows it: frames we revoked the access to */
    uint64_t nr_frames;
    uint16_t view;          /* the tool's altp2m view */
    Monitor *mon;           /* registered the watch */
    unsigned generation;    /* of the watch; also read without the BQL */
} watch;

typedef struct XenDmWriteClosed {
    Monitor *mon;
    unsigned generation;
} XenDmWriteClosed;

static void xen_dm_write_reset(void)
{
    qatomic_set(&watch.active, false);
    if (watch.bitmap) {
        munmap(watch.bitmap, 2 * DIV_ROUND_UP(watch.nr_frames, 8));
    }
    watch.bitmap = NULL;
    watch.revoked = NULL;
    watch.nr_frames = 0;
    watch.mon = NULL;
}

static void xen_dm_write_monitor_closed_bh(void *opaque)
{
    g_autofree XenDmWriteClosed *closed = opaque;

    /* Not a watch registered since, by a client that connected after */
    if (watch.active && watch.mon == closed->mon &&
        watch.generation == closed->generation) {
        trace_xen_dm_write_monitor_closed();
        xen_dm_write_reset();
    }
}

/*
 * Called in the monitor's thread when its connection is closed, and in the
 * main loop when the monitor is deleted. A tool that is gone, or that can no
 * longer reach us, no longer handles the frames whose access we would revoke:
 * end its watch, in the main loop.
 */
void xen_dm_write_monitor_closed(Monitor *mon)
{
    XenDmWriteClosed *closed;

    if (!qatomic_read(&watch.active)) {
        return;
    }

    closed = g_new(XenDmWriteClosed, 1);
    closed->mon = mon;
    closed->generation = qatomic_read(&watch.generation);
    aio_bh_schedule_oneshot(qemu_get_aio_context(),
                            xen_dm_write_monitor_closed_bh, closed);
}

bool xen_dm_write_watch_active(void)
{
    return qatomic_read(&watch.active);
}

void xen_dm_write_notify(uint64_t first_gfn, uint64_t nr_frames)
{
    uint64_t gfn;

    /* The common case: no tool watches */
    if (!qatomic_read(&watch.active)) {
        return;
    }

    /* Device emulation holds the BQL; a write from an iothread may not */
    BQL_LOCK_GUARD();

    if (!watch.active) {
        return;
    }

    /*
     * The tool sets the bit of a frame before it takes its copy of it, we
     * look at the bit after the write: one of the two sees the other, as
     * long as the write is visible to the tool before we read the bit.
     */
    smp_mb();

    for (gfn = first_gfn; nr_frames && gfn < watch.nr_frames;
         gfn++, nr_frames--) {
        if (!(qatomic_read(&watch.bitmap[gfn / 8]) & (1u << (gfn % 8)))) {
            continue;
        }

        /*
         * Set before the access is revoked, for the vCPU that gets to the
         * frame right away. The tool clears the bit before it sets the
         * access again, which may be now, on behalf of an earlier write:
         * set once more afterwards, so that a frame is never left with its
         * access revoked and its bit clear.
         */
        qatomic_or(&watch.revoked[gfn / 8], 1u << (gfn % 8));

        if (xc_altp2m_set_mem_access(xen_xc, xen_domid, watch.view, gfn,
                                     XENMEM_access_n)) {
            /* Most likely the tool is gone, and its view with it */
            error_report("xen-dm-write: revoking the access to gfn 0x%"
                         PRIx64 " in altp2m view %u failed: %s, "
                         "dropping the watch", gfn, watch.view,
                         strerror(errno));
            xen_dm_write_reset();
            return;
        }

        qatomic_or(&watch.revoked[gfn / 8], 1u << (gfn % 8));

        trace_xen_dm_write_revoke(gfn, watch.view);
    }
}

void qmp_xen_dm_write_watch(const char *fdname, uint64_t nr_frames,
                            uint16_t altp2m_view, Error **errp)
{
    struct stat st;
    uint8_t *bitmap;
    size_t size;
    int fd;

    if (!xen_enabled()) {
        error_setg(errp, "xen-dm-write-watch requires the Xen accelerator");
        return;
    }
    if (xen_domid_restrict) {
        error_setg(errp, "xen-dm-write-watch cannot change the access to "
                   "guest frames with -xen-domid-restrict");
        return;
    }
    if (!nr_frames) {
        error_setg(errp, "Parameter 'nr-frames' must not be 0");
        return;
    }
    if (!altp2m_view) {
        error_setg(errp, "Parameter 'altp2m-view' must not be 0");
        return;
    }

    fd = monitor_get_fd(monitor_cur(), fdname, errp);
    if (fd < 0) {
        return;
    }

    /* Two bitmaps, one after the other: the watched and the revoked frames */
    size = 2 * DIV_ROUND_UP(nr_frames, 8);
    if (fstat(fd, &st) || st.st_size < size) {
        error_setg(errp, "The bitmaps are smaller than %zu bytes", size);
        close(fd);
        return;
    }

    bitmap = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (bitmap == MAP_FAILED) {
        error_setg_errno(errp, errno, "Mapping the bitmaps failed");
        return;
    }

    xen_dm_write_reset();
    watch.bitmap = bitmap;
    watch.revoked = bitmap + size / 2;
    watch.nr_frames = nr_frames;
    watch.view = altp2m_view;
    watch.mon = monitor_cur();
    qatomic_set(&watch.generation, watch.generation + 1);
    qatomic_set(&watch.active, true);

    trace_xen_dm_write_watch(nr_frames, altp2m_view);
}

void qmp_xen_dm_write_unwatch(Error **errp)
{
    trace_xen_dm_write_unwatch();
    xen_dm_write_reset();
}
