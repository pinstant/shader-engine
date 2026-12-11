# Confirmed single-SD migration (rc13)

`<pinstant/pin_storage.h>` exposes three guarded calls; libpinshell forwards
these as `pin_shell_migration_plan/start/status`. Both `storage.all` and
`system` privileges are required. Older kernels return `PIN_E_NOSYS`.

1. Explain that background apps and music will stop, and ask the user to
   choose **Stop apps and scan**. Then call plan once with `PIN_MIGRATION_INCLUDE_SUSPEND` and/or
   `PIN_MIGRATION_COPY_GAMES`. Scanning is sliced and non-destructive.
2. Poll status until READY. Display mandatory saves, selected optional data,
   omitted data and required/free backup space. Progress is 0..1000. Cancel
   by passing `PIN_MIGRATION_CANCEL` alone to plan; this invalidates the
   token and releases background suppression during SCANNING/READY. Once
   BACKUP starts, cancellation returns `PIN_E_BUSY`.
3. Ask the user to confirm this concrete plan before calling start with its
   exact `confirm_token` and `selected_flags`. The token is single-use and
   bound to the card/key identities and current capacity; start rechecks them.
4. Poll status through verified backup, format, restore and publish. Errors
   must remain visible. After a power cut, require fresh confirmation to
   resume; never silently erase or discard data.

This SDK contract does not imply that a kernel implements migration or that
physical-card recovery has passed. The kernel must separately validate its
backend and keep unvalidated asynchronous SD writes disabled.

Validation: `python tests/host/run_storage_migration.py` exercises the real
wrappers and bridge against rc12, truncated and null table entries, checks
216-byte status layout and entry146 offset, and verifies argument/error
forwarding. It performs no disk operations.
