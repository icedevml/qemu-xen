===================================
Watching device model writes on Xen
===================================

..
   SPDX-License-Identifier: GPL-2.0-or-later

Under Xen, QEMU as the device model writes guest memory through its own
mappings of the domain's frames (the DMA of emulated devices). Such a
write is not subject to the access permissions or to the altp2m views
that an introspection tool has set up for the guest's vCPUs. A tool that
shows the guest a substitute frame in place of one of its own, for
instance a copy with breakpoints in it, is not told about the write, and
the guest keeps executing the old content.

The QMP commands described here let such a tool follow
these writes. They need a monitor that the tool can stay connected to;
libxl connects to its own monitor for its operations, so the tool should
be given a separate one::

  -chardev socket,id=tool,path=/run/xen/qmp-tool.sock,server=on,wait=off
  -mon chardev=tool,mode=control

Use
===

#. The tool creates a file, for example with ``memfd_create()``, that
   holds two bitmaps with one bit per guest frame each (bit ``gfn % 8``
   of byte ``gfn / 8``), the second right after the first: the frames
   that the tool watches, and the frames that QEMU has revoked the access
   to. Both take ``(nr-frames + 7) / 8`` bytes. The tool keeps a writable
   shared mapping of the file and changes the bits with atomic
   operations, as QEMU does.

#. It passes the file descriptor with ``getfd`` and registers it with
   ``xen-dm-write-watch``, together with the altp2m view in which it
   shows the guest its substitute frames. QEMU only reads the first
   bitmap and only sets bits in the second.

#. The tool sets the bit of a frame **before** it takes its copy of the
   frame and clears it when it no longer needs to know. No command is
   needed for either.

#. After a write to a watched frame, QEMU sets the bit of the frame in
   the second bitmap and revokes all access to the frame in the tool's
   view. It then goes on: the device completes the request and raises its
   interrupt. The tool is not told and the domain is not paused; only a
   vCPU that gets to the frame stops, with a mem_access event for the
   tool. Until then the copy of the tool is out of date, but out of the
   guest's reach.

#. The tool, on a mem_access event for a frame whose bit in the second
   bitmap is set: clears that bit, sets the access of the frame in its
   view again, then brings its copy up to date, with the guest kept away
   from the frame in between (paused, for instance).

#. The tool does the same when it sets the access of a watched frame for
   a reason of its own and finds the bit set afterwards: it has undone
   what QEMU did, and no mem_access event will come.

#. ``xen-dm-write-unwatch`` ends the watch. So does closing the monitor
   connection that registered it, and deleting that monitor with
   ``object-del``: a tool that is gone cannot handle the frames.

Notes for the tool
==================

* QEMU reads the bit of a frame after the write, the tool takes its copy
  after it has set the bit. Either QEMU sees the bit and revokes the
  access, or the copy was taken after the write.

* Access first, copy second: a write of QEMU while the tool is handling
  an earlier one is then either in the copy or still has its access
  revoked.

* The bit in the second bitmap is cleared before the access is set
  again. QEMU sets it before and after it revokes the access, so a frame
  whose access is revoked has its bit set, except for a moment if the
  tool is handling an earlier write to the same frame just then. A vCPU
  that gets to the frame in that moment retries the access once the tool
  has resumed it and stops again, with the bit set.

* The bit of a frame may be set although its access is not revoked, for
  instance when the tool has changed the access in between for a reason
  of its own. Handling the frame once more does no harm.

* The access to a frame may be revoked that the tool stopped watching in
  the meantime. It is to be set again all the same.

* Frames whose access was revoked stay so after ``xen-dm-write-unwatch``
  until the tool sets it again or destroys its view.

* If revoking the access fails, QEMU drops the watch and reports the
  error in its log. The usual reason is that the view no longer exists
  because the tool is gone.

* ``xen-dm-write-watch`` fails with ``-xen-domid-restrict``, which takes
  away the right to change the access to the domain's frames.
