# SAND128 visible crop and coded rows

PIN_FMT_NV12_SAND128 stores Y and interleaved CbCr in 128-byte columns.
The plane pitch is the total column height in rows, not a linear byte stride.
Legacy planes place CbCr at BO base + bo_offset + align8(src_h) * 128.
Extra column padding in pitch does not move this legacy chroma origin.

A decoder may allocate more coded luma rows than are visible: e.g.1088 coded
rows for1080 visible, or736 for720. Set PIN_PLANE_SAND_CODED_ROWS (bit2) and
pin_plane._pad to the aligned coded luma row count. Keep src_h at the visible
height. CbCr then starts at BO base + bo_offset + _pad *128. This avoids
reading padded luma as chroma while retaining the visible crop/aspect ratio.

The coded row count must be a nonzero multiple of8, at least align8(src_h)
and at most4096. pitch must accommodate coded rows + coded rows/2, and every
column must fit in the BO. Invalid geometry/unknown flags are rejected.
The existing56-byte pin_plane structure and ABI table layout are unchanged.
Bit-clear descriptors retain their old interpretation, including padded pitch.
The other YUV flags still select BT709/BT601 and full/limited range.

Old kernels reject this new flag with PIN_E_INVAL. An app can require an updated
kernel or retry with the flag clear, _pad=0 and src_h equal to the allocated
coded row count. That fallback may show padding or slightly change aspect;
it safely locates chroma without copying or modifying decoder reference frames.
Do not silently derive coded rows from pitch: valid legacy layouts may pad
columns independently of the luma/chroma boundary.
