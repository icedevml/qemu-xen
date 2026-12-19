/*
 * Copyright (C) 2014       Citrix Systems UK Ltd.
 *
 * This work is licensed under the terms of the GNU GPL, version 2 or later.
 * See the COPYING file in the top-level directory.
 */

#include "qemu/osdep.h"
#include "system/xen.h"
#include "qapi/error.h"
#include "qapi/qapi-commands-migration.h"
#include "qapi/qapi-commands-misc.h"

bool xen_allowed;

void qmp_xen_set_global_dirty_log(bool enable, Error **errp)
{
}

void qmp_xen_dm_write_watch(const char *fdname, uint64_t nr_frames,
                            uint16_t altp2m_view, Error **errp)
{
    error_setg(errp, "xen-dm-write-watch requires the Xen accelerator");
}

void qmp_xen_dm_write_unwatch(Error **errp)
{
}
