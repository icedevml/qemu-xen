/*
 * Watching device model writes to guest frames
 *
 * See docs/interop/xen-dm-write-watch.rst.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef HW_XEN_DM_WRITE_WATCH_H
#define HW_XEN_DM_WRITE_WATCH_H

/*
 * Report a finished write of the device model to guest frames. Does nothing
 * unless a tool watches one of the frames; then the access to that frame is
 * revoked in the tool's altp2m view and the frame marked in the bitmap that
 * the tool reads.
 */
void xen_dm_write_notify(uint64_t first_gfn, uint64_t nr_frames);

/* The connection of a QMP monitor was closed: ends the watch it registered */
void xen_dm_write_monitor_closed(Monitor *mon);

/* Whether a tool watches frames, for callers that have work to do first */
bool xen_dm_write_watch_active(void);

#endif
