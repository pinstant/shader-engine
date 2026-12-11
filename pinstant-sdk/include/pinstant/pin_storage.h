/* Privileged migration helpers. SPDX-License-Identifier: MIT */
#ifndef PINSTANT_PIN_STORAGE_H
#define PINSTANT_PIN_STORAGE_H
#include <pinstant/pin.h>
/* After explicit user review, plan stops background apps and suppresses their
 * autoload before a sliced, non-destructive scan. Poll status until READY.
 * Display the selected/discarded data before asking the user to confirm.
 * Start consumes READY's exact one-use token and selected flags; card/key
 * identity and space are checked again. Saves are always included.
 * PIN_MIGRATION_CANCEL alone cancels SCANNING/READY and releases suppression.
 * Cancellation after BACKUP starts returns PIN_E_BUSY.
 * No automatic resume or erase after restart: request fresh confirmation.
 * Kernels before rc13 return PIN_E_NOSYS without reading past their table.
 */
static inline int pin_storage_migration_plan(uint32_t options, struct pin_storage_migration *out)
{
    const struct pin_abi *a = pin_abi();
    if (!out) return PIN_E_INVAL;
    return a && PIN_ABI_HAS(a, storage_migration_plan) && a->storage_migration_plan
        ? a->storage_migration_plan(options, out) : PIN_E_NOSYS;
}
static inline int pin_storage_migration_start(uint64_t token, uint32_t selected_flags)
{
    const struct pin_abi *a = pin_abi();
    return a && PIN_ABI_HAS(a, storage_migration_start) && a->storage_migration_start
        ? a->storage_migration_start(token, selected_flags) : PIN_E_NOSYS;
}
static inline int pin_storage_migration_status(struct pin_storage_migration *out)
{
    const struct pin_abi *a = pin_abi();
    if (!out) return PIN_E_INVAL;
    return a && PIN_ABI_HAS(a, storage_migration_status) && a->storage_migration_status
        ? a->storage_migration_status(out) : PIN_E_NOSYS;
}
#endif
