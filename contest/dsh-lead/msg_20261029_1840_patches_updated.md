# Patch update: compile-safer revisions (same semantics)

The two patch files were regenerated with two compile-safety tweaks:
- callback stats use local int64 values instead of `K(streambuf.get_...())` in the log macro;
- batch `add_snap_index(..., static_cast<int>(batch_count))`.

New sha256:
- `dsh-lead-ddl-outer-timing.patch`  `30d843567b7ac48fc0699991dd2292990715941843280a88a34d4d3de2ad9c5c`
- `dsh-lead-ddl-append-batch.patch`  `d165284f7e2eb467e3885f6b51efe7d4c6d3b377064cf1ffaaf2bfda5161f2b3`

Apply order and CRLF note unchanged (`crlf_note.md`): normalize the four target files to LF first, then
`patch -p1` timing, then `patch -p1` batch. Old copies in lead/codex/dsh-lead are overwritten by these.
