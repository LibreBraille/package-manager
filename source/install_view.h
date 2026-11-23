#ifndef PACKAGE_MANAGER_INSTALL_VIEW_H
#define PACKAGE_MANAGER_INSTALL_VIEW_H
#include "app.h"
#include <stddef.h>

/* The install/log screen: a progress row pinned at the top of a list with the
 * installer's log appended below it, live, as an opkg transaction runs. The
 * reader moves through the log at their own pace; a live update (advancing the
 * progress, appending a line, dropping the oldest to bound the log) never moves
 * their cursor or interrupts, because the runtime draws only a focused row and
 * appends without re-announcing. See bread-uitest's sdk-installlog scenario. */
#define PM_INSTALL_MAX_LOG 200   /* keep a long run's log navigable and bounded */

typedef struct {
    BreadApp *app;
    uint32_t screen;
    int open, done;
    uint32_t next_id;      /* id for the next appended log row */
    size_t shown;          /* bytes written to the log (all time) already turned into rows */
    size_t rows;           /* log rows currently shown (progress row excluded) */
    int last_percent;      /* -1 until the first update */
    uint32_t focused;      /* id of the row the reader is on (the progress row at first) */
} PmInstall;

/* Push the screen and show the initial progress row (TITLE as its label, e.g.
 * "installing"). Returns 0, or -1 with bread_app_error() set. */
int pm_install_open(PmInstall *v, BreadApp *app, uint32_t screen, const char *title);
/* Feed a fresh backend snapshot: PERCENT (0-100) done, the current stage
 * MESSAGE (shown as the progress step), and the retained LOG, which is the last
 * strlen(LOG) of the WRITTEN bytes streamed so far (the backend keeps a bounded
 * tail). Appends each new complete line, advances the progress, and drops the
 * oldest lines past PM_INSTALL_MAX_LOG. A no-op unless the view is open. */
void pm_install_sync(PmInstall *v, int percent, const char *message, const char *log, size_t written);
/* The transaction finished. Replace the progress row with a static completed/failed row and
 * announce it once: a reader on the progress row lands on the result, which the runtime shows and
 * speaks; a reader on a log line stays there and hears the result, interrupting. */
void pm_install_done(PmInstall *v, int success);
/* Pop the screen (safe if already closed). */
void pm_install_close(PmInstall *v);
int pm_install_is_open(const PmInstall *v);
/* Handle one drained SDK event. Returns 1 if it closed this view (the reader
 * exited the screen, so the firmware already closed it), else 0. */
int pm_install_event(PmInstall *v, const BreadEvent *e);

/* Pure helper, exposed for host testing: copy the next complete '\n'-terminated
 * line of LOG starting at *offset into OUT (capacity CAP, truncated and NUL-
 * terminated), advancing *offset past the newline. Returns 1 if a complete line
 * was taken, 0 if only a partial line (no newline yet) remains. */
int pm_install_next_line(const char *log, size_t *offset, char *out, size_t cap);
#endif
