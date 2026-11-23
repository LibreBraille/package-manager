#ifndef PACKAGE_MANAGER_BACKEND_H
#define PACKAGE_MANAGER_BACKEND_H
#include "pm.h"
typedef struct PmBackend PmBackend;
/* root is an optional disposable chroot (empty in production). opkg defaults
 * to /opt/bin/opkg and is resolved inside root. Snapshots last until poll
 * reports completion. close waits for an active transaction; it never kills it. */
PmBackend *pm_backend_open(const char *root, const char *opkg);
int pm_backend_start(PmBackend *, PmAction, const char *package);
int pm_backend_poll(PmBackend *); /* 0 pending, 1 completed, -1 internal error */
/* Drain live worker stages/output without waiting. Returns 1 when message/log/
 * percentage changed, 0 otherwise; never consumes completion. Call before poll.
 * Message/log pointers may change here; catalog and plan remain immutable. */
int pm_backend_progress(PmBackend *);
/* Percentage of completed transaction steps (never elapsed time or bytes).
 * LOAD: target/catalog; REFRESH: target/refresh/catalog; PLAN: target/catalog/
 * state/dry-run/state/review; APPLY: target/state/dry-run/state/mutation/catalog.
 * Starts at 0, reaches 100 on success, retains successful steps on failure. */
int pm_backend_percent(const PmBackend *);
int pm_backend_busy(const PmBackend *);
const PmCatalog *pm_backend_catalog(const PmBackend *);
const PmPlan *pm_backend_plan(const PmBackend *);
const char *pm_backend_message(const PmBackend *);
const char *pm_backend_log(const PmBackend *);
/* The live log keeps only the last 64 KiB of a transaction's output: the number of output bytes
 * (NULs dropped) before its first byte, which starts a line unless the tail holds no line break. */
size_t pm_backend_log_base(const PmBackend *);
int pm_backend_error(const PmBackend *); /* last completed operation failed */
int pm_backend_reboot_pending(const PmBackend *);
void pm_backend_cancel_plan(PmBackend *);
void pm_backend_close(PmBackend *);
#endif
