#include "widget_ui.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

enum { PM_ROOT = 0, PM_DOC_SCREEN = 800, PM_WAIT_SCREEN = 802, PM_ASK_SCREEN = 803, PM_NOTE_SCREEN = 804 };
/* Stable widget ids for the inline text fields, one per model buffer, above any action-row id. */
enum { PM_FIELD_QUERY = 0x1000, PM_FIELD_NAME, PM_FIELD_ADDRESS };

static uint32_t field_id(const PmUi *u, const char *buffer);

/* The overlay a page wants over the root list. PK_LIST means none (the page is the root list). */
typedef enum { PK_LIST, PK_DOC, PK_ASK, PK_WAIT } PageKind;

static PageKind page_kind(const PmUi *u) {
    if (u->page == PM_UI_WAIT || (u->page == PM_UI_CHECK && u->check_running)) return PK_WAIT;
    if (u->page == PM_UI_REMOVE_REPO || u->page == PM_UI_REBOOT_CONFIRM) return PK_ASK;
    if (pm_ui_text_page(u)) return PK_DOC;
    return PK_LIST;
}

static uint32_t overlay_screen(int kind) {
    return kind == PK_DOC ? PM_DOC_SCREEN : kind == PK_ASK ? PM_ASK_SCREEN : PM_WAIT_SCREEN;
}

/* Hash of the model state that determines the root list's rows, so the list is updated only when
 * its content actually changes. ui->row is excluded: the firmware owns the cursor within a shown
 * list. */
static uint64_t list_identity(PmUi *u) {
    uint64_t h = 1469598103934665603ULL;
#define MIX(value) do { uint64_t x = (uint64_t)(value); \
        for (int i = 0; i < 8; i++) { h ^= (unsigned char)x; h *= 1099511628211ULL; x >>= 8; } } while (0)
    MIX(u->page);
    /* A text-field page owns its widgets' live values, and a rebuild would reset them and discard
     * typing in progress. Its rows depend only on the page and the (save) error, so everything else
     * is ignored. In particular, a background catalog refresh must not rebuild the page under the
     * user. */
    if (u->page == PM_UI_SEARCH || u->page == PM_UI_ADD_REPO || u->page == PM_UI_EDIT_ADDRESS) {
        for (const unsigned char *p = (const unsigned char *)u->error; *p; p++) MIX(*p);
        return h;
    }
    MIX(u->repo_index);
    MIX(u->show_all);
    MIX(u->check_running);
    MIX(u->data.catalog ? u->data.catalog->revision : 0);
    MIX(u->data.catalog ? u->data.catalog->stale : 0);
    MIX(u->data.repos ? u->data.repos->count : 0);
    MIX(u->data.plan ? (unsigned)u->data.plan->ready : 0u);
    MIX(u->data.plan ? (unsigned)u->data.plan->reboot : 0u);
    MIX((unsigned)u->requested_action);
    MIX(u->data.reboot_pending);
    for (const unsigned char *p = (const unsigned char *)u->package_name; *p; p++) MIX(*p);
    for (const unsigned char *p = (const unsigned char *)u->error; *p; p++) MIX(*p);
    /* The pages whose rows show the backend's busy state, stage message or log (the menu's
     * working/status row, the status page and its log lines, a finished check's result) are
     * hashed by what they display, so a change there always updates them. The status page's log
     * lines (its last detail_rows rows) can be many and this runs every tick, so they count by
     * their number, the log they come from (each backend update is a new string) and the last
     * line, rather than line by line. */
    if (u->page == PM_UI_MENU || u->page == PM_UI_STATUS || u->page == PM_UI_CHECK) {
        size_t n = pm_ui_rows(u), details = u->page == PM_UI_STATUS ? u->detail_rows : 0;
        MIX(n);
        MIX(details);
        MIX((uintptr_t)(details ? u->detail_text : NULL));
        for (size_t i = 0; i < n; i++) {
            if (i >= n - details && i + 1 < n)
                continue;
            int computer;
            const char *text = pm_ui_render_row(u, i, &computer);
            for (const unsigned char *p = (const unsigned char *)(text ? text : ""); *p; p++) MIX(*p);
            MIX(0);
        }
    }
#undef MIX
    return h;
}

/* Whether the page has any inline text-field rows. */
static int has_fields(PmUi *u, size_t n) {
    for (size_t i = 0; i < n; i++) {
        size_t cap;
        if (pm_ui_field_at(u, i, &cap))
            return 1;
    }
    return 0;
}

/* Build a page that mixes inline edit fields with action rows, item by item in page order. An edit
 * field shows its own label and value and is edited in place; an action row is a plain row. Both a
 * new field widget and an inserted row land at the container's growing end, so order is preserved. */
static void build_fields(PmWidgetUi *w, size_t n) {
    PmUi *u = w->ui;
    bread_app_rows(w->app, PM_ROOT, NULL, 0);   /* clear to empty */
    for (size_t i = 0; i < n; i++) {
        size_t cap;
        char *field = pm_ui_field_at(u, i, &cap);
        int computer;
        const char *label = pm_ui_render_row(u, i, &computer);
        char copy[128];
        snprintf(copy, sizeof copy, "%s", label ? label : "");   /* render_row may alias scratch */
        if (field)
            bread_app_add_text(w->app, PM_ROOT, field_id(u, field), copy, field, 0);
        else
            bread_app_insert_row(w->app, PM_ROOT, i, (uint32_t)i, copy);
    }
    bread_app_cursor(w->app, PM_ROOT, u->row < n ? u->row : 0);
}

static void forget_shown(PmWidgetUi *w) {
    for (size_t i = 0; i < w->shown_n; i++) free(w->shown[i]);
    free(w->shown); free(w->ids);
    w->shown = NULL; w->ids = NULL; w->shown_n = 0;
}

/* The current page's labels, copied: pm_ui_render_row may alias ui->scratch. NULL if out of memory. */
static char **render_labels(PmUi *u, size_t n) {
    char **labels = calloc(n ? n : 1, sizeof *labels);
    for (size_t i = 0; labels && i < n; i++) {
        int computer;
        const char *text = pm_ui_render_row(u, i, &computer);
        if (!(labels[i] = strdup(text ? text : ""))) {
            while (i--) free(labels[i]);
            free(labels); labels = NULL;
        }
    }
    return labels;
}

/* Replace the root list with LABELS (taken over) as rows 0..n-1 with ids 0..n-1. CURSOR puts the
 * reader on ui->row (a new page); otherwise the cursor keeps its index, clamped. */
static void set_rows(PmWidgetUi *w, char **labels, size_t n, int cursor) {
    PmUi *u = w->ui;
    BrtRow empty = { 0, "" };
    BrtRow *rows = n ? calloc(n, sizeof *rows) : NULL;
    uint32_t *ids = calloc(n ? n : 1, sizeof *ids);
    forget_shown(w);
    if ((n && !rows) || !ids) {
        for (size_t i = 0; i < n; i++) free(labels[i]);
        free(labels); free(rows); free(ids);
        return;
    }
    for (size_t i = 0; i < n; i++) { rows[i].id = ids[i] = (uint32_t)i; rows[i].label = labels[i]; }
    bread_app_rows(w->app, PM_ROOT, n ? rows : &empty, n ? n : 1);
    if (cursor)
        bread_app_cursor(w->app, PM_ROOT, u->row < n ? u->row : 0);
    free(rows);
    if (!n) { free(labels); labels = NULL; free(ids); ids = NULL; }
    w->shown = labels; w->ids = ids; w->shown_n = n; w->next_id = (uint32_t)n;
}

/* Build the root list for a page newly shown, with the cursor on its model row. */
static void build_list(PmWidgetUi *w) {
    PmUi *u = w->ui;
    size_t n = pm_ui_rows(u);
    if (n && has_fields(u, n)) {
        forget_shown(w);
        build_fields(w, n);
        return;
    }
    char **labels = render_labels(u, n);
    if (labels)
        set_rows(w, labels, n, 1);
}

/* The shortest edit turning OLD (A rows) into NEW (N rows) as a string of 'M' (keep), 'D' (delete
 * an old row) and 'I' (insert a new row), or NULL if it needs more than MAX deletes and inserts (or
 * memory). Myers' greedy algorithm, which keeps the D-th frontier of each step for the way back. */
static char *edit_script(char **old, size_t a, char **now, size_t n, int max, size_t *length) {
    size_t width = 2 * (size_t)max + 3;
    long *v = calloc(width, sizeof *v), *trace = malloc((size_t)(max + 1) * width * sizeof *trace);
    char *ops = malloc(a + n + 1);
    int found = -1;
    if (!v || !trace || !ops) goto done;
    for (int d = 0; d <= max && found < 0; d++) {
        for (int k = -d; k <= d; k += 2) {
            long *at = v + max + 1 + k;
            long x = k == -d || (k != d && at[-1] < at[1]) ? at[1] : at[-1] + 1, y = x - k;
            while ((size_t)x < a && (size_t)y < n && !strcmp(old[x], now[y])) x++, y++;
            *at = x;
            if ((size_t)x >= a && (size_t)y >= n) { found = d; break; }
        }
        memcpy(trace + (size_t)d * width, v, width * sizeof *v);
    }
    if (found >= 0) {
        size_t count = 0;
        long x = (long)a, y = (long)n;
        for (int d = found; d > 0; d--) {
            long *prev = trace + (size_t)(d - 1) * width + max + 1;
            long k = x - y;
            long pk = k == -d || (k != d && prev[k - 1] < prev[k + 1]) ? k + 1 : k - 1;
            long px = prev[pk], py = px - pk;
            while (x > px && y > py) { ops[count++] = 'M'; x--; y--; }
            ops[count++] = x == px ? 'I' : 'D';
            x = px; y = py;
        }
        while (x > 0 && y > 0) { ops[count++] = 'M'; x--; y--; }
        for (size_t i = 0; i < count / 2; i++) { char c = ops[i]; ops[i] = ops[count - 1 - i]; ops[count - 1 - i] = c; }
        *length = count;
    }
done:
    free(v); free(trace);
    if (found < 0) { free(ops); ops = NULL; }
    return ops;
}

/* The same page with new content: change only the rows that changed, so the firmware keeps the
 * reader on the row they are on and does not read the list again. Rows dropped are removed and
 * rows added are inserted where they belong (the firmware's cursor stays on its prompt: older log
 * lines dropped from the top leave the reader on the same line); a row replaced by another in the
 * same place is relabelled. Many changes (a refreshed package list) replace the rows instead,
 * which keeps the cursor's index. */
static void update_list(PmWidgetUi *w) {
    PmUi *u = w->ui;
    size_t n = pm_ui_rows(u);
    if (!w->shown || !n || has_fields(u, n)) {
        build_list(w);
        return;
    }
    char **labels = render_labels(u, n);
    if (!labels)
        return;
    size_t old = w->shown_n, length = 0;
    char *ops = edit_script(w->shown, old, labels, n, 64, &length);
    char **shown = ops ? malloc(n * sizeof *shown) : NULL;
    uint32_t *ids = shown ? malloc(n * sizeof *ids) : NULL;
    if (!ids) {                /* too many changes, or no memory: replace the rows */
        free(ops); free(shown);
        set_rows(w, labels, n, 0);
        return;
    }
    /* Walk the script top down. Y is both the next new row and its display index, since every row
     * above it is already in its new state. A run of deletes and inserts pairs up as relabels. */
    int failed = 0;
    size_t x = 0, y = 0;
    for (size_t i = 0; i < length;) {
        if (ops[i] == 'M') {
            shown[y] = w->shown[x]; ids[y] = w->ids[x]; free(labels[y]);
            x++; y++; i++;
            continue;
        }
        size_t dels = 0, ins = 0;
        for (; i < length && ops[i] != 'M'; i++) { if (ops[i] == 'D') dels++; else ins++; }
        size_t pairs = dels < ins ? dels : ins;
        for (size_t j = 0; j < pairs; j++, x++, y++) {
            if (bread_app_label(w->app, PM_ROOT, y, labels[y]) < 0) failed = 1;
            free(w->shown[x]); shown[y] = labels[y]; ids[y] = w->ids[x];
        }
        for (size_t j = pairs; j < dels; j++, x++) {
            if (bread_app_remove_row(w->app, PM_ROOT, y) < 0) failed = 1;
            free(w->shown[x]);
        }
        for (size_t j = pairs; j < ins; j++, y++) {
            shown[y] = labels[y]; ids[y] = w->next_id++;
            if (bread_app_insert_row(w->app, PM_ROOT, y, ids[y], labels[y]) < 0) failed = 1;
        }
    }
    free(ops); free(labels); free(w->shown); free(w->ids);
    w->shown = shown; w->ids = ids; w->shown_n = n;
    if (failed) {              /* the list no longer matches what was asked: set it whole */
        char **again = render_labels(u, n);
        if (again) set_rows(w, again, n, 0);
        else forget_shown(w);  /* no memory: claim nothing, so the next update rebuilds it */
    }
}

/* The display index of root row ID, or -1. */
static long shown_index(const PmWidgetUi *w, uint32_t id) {
    for (size_t i = 0; i < w->shown_n; i++) if (w->ids[i] == id) return (long)i;
    return -1;
}

/* The widget id for an inline text field, by which model buffer it edits. */
static uint32_t field_id(const PmUi *u, const char *buffer) {
    if (buffer == u->query) return PM_FIELD_QUERY;
    if (buffer == u->name) return PM_FIELD_NAME;
    return PM_FIELD_ADDRESS;
}

/* Read each inline field's current value from the firmware back into its model buffer. Called when
 * an action row on a text-field page is activated, so search / save see the text that was typed
 * (the firmware does not report field edits; it holds the committed value until asked). A value
 * that does not fit its buffer is refused whole rather than cut short, possibly inside a UTF-8
 * sequence. In that case this returns -1 and leaves every buffer unchanged. */
static int sync_fields(PmWidgetUi *w) {
    PmUi *u = w->ui;
    size_t n = pm_ui_rows(u);
    for (int pass = 0; pass < 2; pass++) {    /* check every field first, then copy */
        for (size_t i = 0; i < n; i++) {
            size_t cap;
            char *field = pm_ui_field_at(u, i, &cap);
            if (!field || !cap)
                continue;
            char text[2048];
            int length = bread_app_text_value(w->app, PM_ROOT, field_id(u, field), text, sizeof text);
            if (length < 0)
                continue;
            if ((size_t)length >= cap || (size_t)length >= sizeof text)
                return -1;
            if (pass)
                memcpy(field, text, (size_t)length + 1);
        }
    }
    return 0;
}

/* A yes/no confirm (remove a repository, reboot) as the firmware's ask dialog: its last row is the
 * confirm action, row 0 is cancel. */
static int push_ask(PmWidgetUi *w) {
    PmUi *u = w->ui;
    size_t n = pm_ui_rows(u);
    int computer;
    char confirm[128];
    const char *last = pm_ui_render_row(u, n ? n - 1 : 0, &computer);
    snprintf(confirm, sizeof confirm, "%s", last ? last : "");     /* copy: it may alias scratch */
    char question[256];
    if (u->page == PM_UI_REMOVE_REPO) {
        const char *name = (u->data.repos && u->repo_index < u->data.repos->count)
                           ? u->data.repos->items[u->repo_index].name : "this repository";
        snprintf(question, sizeof question, "remove %s?", name);
    } else {
        snprintf(question, sizeof question, "reboot the device now?");
    }
    return bread_app_ask(w->app, PM_ASK_SCREEN, question, confirm, BREAD_TEXT_CANCEL, 0) == 0;
}

/* The wait screen's message: the page's first row (the progress/stage label). */
static void wait_message(PmWidgetUi *w, char *out, size_t size) {
    int computer;
    const char *text = pm_ui_render_row(w->ui, 0, &computer);
    snprintf(out, size, "%s", text ? text : "");
}

int pm_widget_render(PmWidgetUi *w) {
    PmUi *u = w->ui;
    int kind = page_kind(u);

    /* Drop an overlay that no longer matches the page. */
    if (w->overlay != PK_LIST && (kind != w->overlay || w->overlay_page != u->page)) {
        bread_app_pop(w->app, overlay_screen(w->overlay));
        w->overlay = PK_LIST;
    }

    if (kind == PK_LIST) {
        uint64_t id = list_identity(u);
        if (w->list_page == u->page && w->list_id == id)
            return 0;                        /* rows unchanged: leave the firmware's cursor alone */
        if (w->list_page == u->page)
            update_list(w);
        else
            build_list(w);
        /* On a sub-page Exit goes up a level (the app handles BACK and stays open); on the MENU it
         * leaves the app to the device menu. */
        bread_app_can_back(w->app, PM_ROOT, u->page != PM_UI_MENU);
        w->list_page = u->page;
        w->list_id = id;
        return 0;
    }

    if (w->overlay != kind || w->overlay_page != u->page) {   /* bring the overlay up for this page */
        int ok = 0;
        if (kind == PK_DOC) {
            ok = bread_app_document(w->app, PM_DOC_SCREEN, pm_ui_reading_body(u)) == 0;
        } else if (kind == PK_ASK) {
            ok = push_ask(w);
        } else {    /* PK_WAIT */
            wait_message(w, w->wait_msg, sizeof w->wait_msg);
            ok = bread_app_wait(w->app, PM_WAIT_SCREEN, w->wait_msg, 0) == 0;
        }
        if (!ok) {
            /* The root list still shows the previous page, but the model has moved on, so its rows
             * would dispatch this page's actions. Say so once and have the caller step back to the
             * page those rows belong to, instead of retrying every tick. */
            fprintf(stderr, "Package Manager: screen unavailable: %s\n", bread_app_error());
            bread_app_toast(w->app, "screen unavailable", 6, 0);
            return -1;
        }
        w->overlay = kind;
        w->overlay_page = u->page;
    } else if (kind == PK_WAIT) {            /* already up: refresh its message if the stage moved */
        char now[128];
        wait_message(w, now, sizeof now);
        if (strcmp(now, w->wait_msg)) {
            bread_app_set_wait(w->app, PM_WAIT_SCREEN, now);
            snprintf(w->wait_msg, sizeof w->wait_msg, "%s", now);
        }
    }
    return 0;
}

PmWidgetAction pm_widget_event(PmWidgetUi *w, const BreadEvent *e) {
    PmWidgetAction none = { PMW_NONE, 0 };
    PmUi *u = w->ui;

    /* Ask dialog: its answer is the confirm (last) row or cancel. */
    if (w->overlay == PK_ASK && e->screen == PM_ASK_SCREEN && e->kind == BREAD_EVENT_ANSWERED) {
        w->overlay = PK_LIST;                /* the firmware pops an answered dialog */
        if (e->value == 1) {
            size_t n = pm_ui_rows(u);
            return (PmWidgetAction){ PMW_ACTIVATE, n ? n - 1 : 0 };
        }
        return (PmWidgetAction){ PMW_BACK, 0 };
    }

    /* A document or wait screen closed with Exit. */
    if (e->kind == BREAD_EVENT_CLOSED &&
        ((w->overlay == PK_DOC && e->screen == PM_DOC_SCREEN) ||
         (w->overlay == PK_WAIT && e->screen == PM_WAIT_SCREEN))) {
        w->overlay = PK_LIST;
        return (PmWidgetAction){ PMW_BACK, 0 };
    }

    if (e->screen == PM_ROOT) {
        /* A row means what the root list showed. If the model has moved to another page since the
         * list was built (an overlay that is not up yet, or failed), its rows are not this page's. */
        if ((e->kind == BREAD_EVENT_ACTIVATED || e->kind == BREAD_EVENT_FOCUSED) && w->list_page != u->page)
            return none;
        /* The firmware moves the cursor; the model follows it, so a page update and the next
         * page built from this one start from the reader's row. */
        if (e->kind == BREAD_EVENT_FOCUSED && e->value >= 0 && (size_t)e->value < pm_ui_rows(u)) {
            u->row = (size_t)e->value;
            return none;
        }
        if (e->kind == BREAD_EVENT_ACTIVATED) {
            /* An inline text field edits in place, so the firmware never reports it activated and
             * only action rows arrive here. Their ids are display indices on a page built whole
             * (and on text-field pages); rows inserted by an update have their own ids, so map the
             * id to the row it is now. On a text-field page, read the fields' current values into
             * the model buffers first so the action (search, save) sees them. */
            long row = w->shown ? shown_index(w, e->row) : (long)e->row;
            if (row < 0)
                return none;
            if (sync_fields(w) < 0) {
                /* Show a message over the page. The fields keep what was typed so the reader can
                 * shorten it, and the action does not run. */
                bread_app_message(w->app, PM_NOTE_SCREEN, "text too long", 0, 6);
                return none;
            }
            return (PmWidgetAction){ PMW_ACTIVATE, (size_t)row };
        }
        if (e->kind == BREAD_EVENT_BACK)
            return (PmWidgetAction){ PMW_BACK, 0 };
    }
    return none;
}

void pm_widget_close(PmWidgetUi *w) {
    forget_shown(w);
}

int pm_widget_open(PmWidgetUi *w, BreadApp *app, PmUi *ui) {
    memset(w, 0, sizeof *w);
    w->app = app;
    w->ui = ui;
    w->list_page = PMW_NO_PAGE;
    w->overlay = PK_LIST;
    w->overlay_page = PMW_NO_PAGE;
    return pm_widget_render(w);
}
