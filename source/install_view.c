#include "install_view.h"
#include <stdio.h>
#include <string.h>

/* The progress row sits at index 0; log rows follow at indices 1..rows. */
enum { PM_PROGRESS_ID = 1, PM_RESULT_ID = 2, PM_FIRST_LOG_ID = 1000 };

int pm_install_next_line(const char *log, size_t *offset, char *out, size_t cap) {
    const char *start = log + *offset;
    const char *newline = strchr(start, '\n');
    if (!newline)                            /* no complete line yet */
        return 0;
    size_t length = (size_t)(newline - start);
    size_t copy = cap && length < cap - 1 ? length : (cap ? cap - 1 : 0);
    if (cap) {
        memcpy(out, start, copy);
        out[copy] = 0;
    }
    *offset += length + 1;                    /* consume the newline too */
    return 1;
}

int pm_install_open(PmInstall *v, BreadApp *app, uint32_t screen, const char *title) {
    memset(v, 0, sizeof *v);
    v->app = app;
    v->screen = screen;
    v->next_id = PM_FIRST_LOG_ID;
    v->last_percent = -1;
    v->focused = PM_PROGRESS_ID;            /* a pushed list shows its first row */
    if (bread_app_push(app, screen, 0) < 0)   /* auto-back: Exit closes it (BREAD_EVENT_CLOSED) */
        return -1;
    if (bread_app_add_progress(app, screen, PM_PROGRESS_ID, title ? title : "",
                               BRT_WAIT_PERCENT | BRT_WAIT_STEP) < 0) {
        bread_app_pop(app, screen);
        return -1;
    }
    v->open = 1;
    return 0;
}

static void drop_oldest(PmInstall *v) {
    /* The oldest log row is index 1, just under the pinned progress row. Removing
     * it keeps the reader on their row: the runtime preserves the focused item. */
    while (v->rows > PM_INSTALL_MAX_LOG) {
        if (bread_app_remove_row(v->app, v->screen, 1) < 0)
            break;
        v->rows--;
    }
}

void pm_install_sync(PmInstall *v, int percent, const char *message, const char *log, size_t written) {
    if (!v->open || v->done)   /* once finished, pm_install_done set the final state; do not let a
                                * late backend poll overwrite "completed" back to its last stage */
        return;
    if (log) {
        /* Positions are counted in bytes ever written, not offsets into LOG: once the backend's
         * tail is full, LOG stays the same length while new lines keep arriving at its end. */
        size_t length = strlen(log);
        size_t base = written > length ? written - length : 0;   /* where LOG[0] sits */
        size_t offset;
        if (v->shown > base + length) {      /* log reset under us: resync to its end */
            v->shown = base + length;
            offset = length;
        } else if (v->shown < base) {        /* lines dropped from the tail before we read them: */
            const char *newline = strchr(log, '\n');   /* resume at the first whole line */
            offset = newline ? (size_t)(newline + 1 - log) : 0;
        } else
            offset = v->shown - base;
        char line[256];
        while (pm_install_next_line(log, &offset, line, sizeof line)) {
            v->shown = base + offset;
            /* opkg output is terminal text: a carriage return overwrites the line, so show only
             * what follows the last one (and never an empty row from a bare progress update). */
            char *text = strrchr(line, '\r');
            text = text ? text + 1 : line;
            if (!*text)
                continue;
            if (bread_app_insert_row(v->app, v->screen, 1 + v->rows, v->next_id++, text) < 0)
                break;
            v->rows++;
        }
        drop_oldest(v);
    }
    if (percent < 0)
        percent = 0;
    else if (percent > 100)
        percent = 100;
    /* Update on a percentage change or whenever a stage message is present, so the
     * step text keeps up. The row is pinned above the log and usually not focused,
     * so this is silent for the reader. */
    if (percent != v->last_percent || message) {
        bread_app_update_progress(v->app, v->screen, PM_PROGRESS_ID,
                                  (unsigned)percent, 100, message);
        v->last_percent = percent;
    }
}

void pm_install_done(PmInstall *v, int success) {
    if (!v->open)
        return;
    v->done = 1;
    /* Replace the animated progress row (index 0) with a static result row. The firmware's
     * LoadingPrompt keeps its dots moving and never shows 100% ("none done = 1%" convention), so
     * left in place it reads "99% installing..." even when finished; removing it stops the animation.
     * The result goes in first, under the progress row, so removing a focused progress row lands
     * the cursor on the result rather than on the oldest log line; the log rows keep their places. */
    const char *result = success ? BREAD_TEXT_COMPLETED : BREAD_TEXT_FAILED;
    int on_progress = v->focused == PM_PROGRESS_ID;
    if (bread_app_insert_row(v->app, v->screen, 1, PM_RESULT_ID, result) >= 0 &&
        bread_app_remove_row(v->app, v->screen, 0) >= 0 && on_progress) {
        /* Removing the focused row shows the row the cursor lands on, the result, and
         * Container::displayCurrentItem(true) speaks it (Prompt::refreshDisplay plays its label). */
        v->focused = PM_RESULT_ID;
        return;
    }
    /* The reader is on a log line, or the progress row could not be replaced: say the result,
     * interrupting, without moving them. */
    char spoken[128];
    if (bread_app_translate(v->app, result, 1, spoken, sizeof spoken) < 0)
        snprintf(spoken, sizeof spoken, "%s", success ? "completed" : "failed");
    bread_app_speak(v->app, spoken);
}

void pm_install_close(PmInstall *v) {
    if (!v->open)
        return;
    bread_app_pop(v->app, v->screen);
    v->open = 0;
}

int pm_install_is_open(const PmInstall *v) {
    return v->open;
}

int pm_install_event(PmInstall *v, const BreadEvent *e) {
    if (!v->open || e->screen != v->screen)
        return 0;
    /* Exit on the screen: the firmware closes it (auto-back), so only our state is dropped.
     * There is nothing left to pop. */
    if (e->kind == BREAD_EVENT_CLOSED || e->kind == BREAD_EVENT_BACK) {
        v->open = 0;
        return 1;
    }
    if (e->kind == BREAD_EVENT_FOCUSED)
        v->focused = e->row;
    return 0;
}
