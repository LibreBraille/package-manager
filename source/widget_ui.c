#include "widget_ui.h"
#include <stdlib.h>
#include <string.h>

enum { PM_ROOT = 0, PM_DOC_SCREEN = 800, PM_DIALOG_SCREEN = 801 };

/* Hash of the model state that determines the root list's rows, so the list is rebuilt only when
 * its content actually changes (a rebuild re-announces the focused row). ui->row is excluded: the
 * firmware owns the cursor within a shown list. */
static uint64_t list_identity(const PmUi *u) {
    uint64_t h = 1469598103934665603ULL;
#define MIX(value) do { uint64_t x = (uint64_t)(value); \
        for (int i = 0; i < 8; i++) { h ^= (unsigned char)x; h *= 1099511628211ULL; x >>= 8; } } while (0)
    MIX(u->page);
    MIX(u->repo_index);
    MIX(u->show_all);
    MIX(u->data.catalog ? u->data.catalog->revision : 0);
    MIX(u->data.catalog ? u->data.catalog->stale : 0);
    MIX(u->data.repos ? u->data.repos->count : 0);
    MIX(u->data.plan ? (unsigned)u->data.plan->ready : 0u);
    MIX(u->data.plan ? (unsigned)u->data.plan->reboot : 0u);
    MIX((unsigned)u->requested_action);
    MIX(u->data.reboot_pending);
    for (const unsigned char *p = (const unsigned char *)u->package_name; *p; p++) MIX(*p);
    for (const unsigned char *p = (const unsigned char *)u->error; *p; p++) MIX(*p);
#undef MIX
    return h;
}

/* Build (replace) the root list from the current page's rows. Each row's full text comes from
 * pm_ui_render_row, which may alias ui->scratch, so every label is copied before the next call;
 * brt_set_rows copies them into the firmware, so the copies are freed straight after. */
static void build_list(PmWidgetUi *w) {
    PmUi *u = w->ui;
    size_t n = pm_ui_rows(u);
    if (n == 0) {
        BrtRow empty = { 0, "" };
        bread_app_rows(w->app, PM_ROOT, &empty, 1);
        return;
    }
    BrtRow *rows = calloc(n, sizeof *rows);
    char **labels = calloc(n, sizeof *labels);
    if (!rows || !labels) { free(rows); free(labels); return; }
    for (size_t i = 0; i < n; i++) {
        int computer;
        const char *text = pm_ui_render_row(u, i, &computer);
        labels[i] = strdup(text ? text : "");
        rows[i].id = (uint32_t)i;                  /* id == row index: ACTIVATED reports it back */
        rows[i].label = labels[i] ? labels[i] : "";
    }
    bread_app_rows(w->app, PM_ROOT, rows, n);
    bread_app_cursor(w->app, PM_ROOT, u->row < n ? u->row : 0);
    for (size_t i = 0; i < n; i++) free(labels[i]);
    free(rows);
    free(labels);
}

/* The prompt for a field's value dialog, from which buffer it edits. */
static const char *field_label(const PmUi *u, const char *buffer) {
    if (buffer == u->query) return "search text";
    if (buffer == u->name) return "name";
    return "address";
}

static void open_dialog(PmWidgetUi *w, size_t row, char *buffer) {
    if (bread_app_value(w->app, PM_DIALOG_SCREEN, field_label(w->ui, buffer),
                        buffer, BREAD_TEXT_OK, BREAD_TEXT_CANCEL, 0) == 0) {
        w->dialog_open = 1;
        w->dialog_row = row;
    }
}

void pm_widget_render(PmWidgetUi *w) {
    PmUi *u = w->ui;
    if (w->dialog_open)                     /* modal: do not disturb the list beneath it */
        return;
    if (pm_ui_text_page(u)) {               /* a reading page -> a pushed document */
        if (w->doc_page != u->page) {
            if (w->doc_page != PMW_NO_PAGE) bread_app_pop(w->app, PM_DOC_SCREEN);
            w->doc_page = bread_app_document(w->app, PM_DOC_SCREEN, pm_ui_reading_body(u)) == 0
                          ? u->page : PMW_NO_PAGE;
        }
        return;
    }
    if (w->doc_page != PMW_NO_PAGE) {        /* left a reading page other than by closing it */
        bread_app_pop(w->app, PM_DOC_SCREEN);
        w->doc_page = PMW_NO_PAGE;
    }
    uint64_t id = list_identity(u);
    if (w->list_page == u->page && w->list_id == id)
        return;                             /* rows unchanged: leave the firmware's cursor alone */
    build_list(w);
    w->list_page = u->page;
    w->list_id = id;
}

PmWidgetAction pm_widget_event(PmWidgetUi *w, const BreadEvent *e) {
    PmWidgetAction none = { PMW_NONE, 0 };
    PmUi *u = w->ui;

    if (w->dialog_open && e->screen == PM_DIALOG_SCREEN) {
        if (e->kind == BREAD_EVENT_ANSWERED) {
            if (e->value == 1) {            /* confirmed: copy the typed text into the field buffer */
                size_t cap;
                char *buffer = pm_ui_field_at(u, w->dialog_row, &cap);
                char text[2048];
                if (buffer && bread_app_value_text(w->app, PM_DIALOG_SCREEN, text, sizeof text) >= 0) {
                    size_t limit = cap ? cap - 1 : 0;
                    strncpy(buffer, text, limit);
                    buffer[limit] = 0;
                }
            }
            w->dialog_open = 0;             /* the firmware pops an answered value dialog */
            w->list_id = 0;                 /* force a rebuild so the field's new value shows */
        }
        return none;
    }

    if (e->kind == BREAD_EVENT_CLOSED && e->screen == PM_DOC_SCREEN) {
        w->doc_page = PMW_NO_PAGE;
        return (PmWidgetAction){ PMW_BACK, 0 };
    }

    if (e->screen == PM_ROOT) {
        if (e->kind == BREAD_EVENT_ACTIVATED) {
            size_t row = e->row;            /* id == row index */
            size_t cap;
            char *buffer = pm_ui_field_at(u, row, &cap);
            if (buffer) {                   /* a text field: edit it in a value dialog */
                open_dialog(w, row, buffer);
                return none;
            }
            return (PmWidgetAction){ PMW_ACTIVATE, row };
        }
        if (e->kind == BREAD_EVENT_BACK)
            return (PmWidgetAction){ PMW_BACK, 0 };
    }
    return none;
}

int pm_widget_open(PmWidgetUi *w, BreadApp *app, PmUi *ui) {
    memset(w, 0, sizeof *w);
    w->app = app;
    w->ui = ui;
    w->list_page = PMW_NO_PAGE;
    w->doc_page = PMW_NO_PAGE;
    build_list(w);
    w->list_page = ui->page;
    w->list_id = list_identity(ui);
    return 0;
}
