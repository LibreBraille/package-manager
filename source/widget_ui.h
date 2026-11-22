#ifndef PACKAGE_MANAGER_WIDGET_UI_H
#define PACKAGE_MANAGER_WIDGET_UI_H
#include "app.h"
#include "ui.h"
#include <stdint.h>

/* Drives the Package Manager with runtime widgets instead of the braille surface. The app runs as
 * a widget-root app: the root list (screen 0) holds the current page's rows; a reading page (a long
 * description, the plan, a log) pushes a document; a text field opens a value dialog. ui.c's
 * page/row model is reused unchanged -- the driver builds each page from pm_ui_rows/pm_ui_render_row
 * and reports activations and Back so the caller applies them with pm_ui_key, exactly as the surface
 * dispatch() did. The install progress/log screen (install_view) is a separate pushed screen. */

#define PMW_NO_PAGE ((uint32_t)-1)

typedef enum { PMW_NONE, PMW_ACTIVATE, PMW_BACK } PmWidgetKind;
typedef struct { PmWidgetKind kind; size_t row; } PmWidgetAction;

typedef struct {
    BreadApp *app;
    PmUi *ui;
    uint32_t list_page;     /* page the root list currently reflects, or PMW_NO_PAGE */
    uint32_t doc_page;      /* reading page shown as a document, or PMW_NO_PAGE */
    int dialog_open;        /* a value dialog is up */
    size_t dialog_row;      /* the field row it edits */
    uint64_t list_id;       /* identity of the root list's content, to rebuild only on change */
} PmWidgetUi;

/* Build the root list for the current page. Returns 0, or -1 with bread_app_error() set. */
int pm_widget_open(PmWidgetUi *w, BreadApp *app, PmUi *ui);
/* Reconcile the widget tree with ui->page and its rows (after navigation or a backend update):
 * rebuild the root list when its content changed, and push or pop the document for a reading page.
 * A no-op while a value dialog is open (it is modal). */
void pm_widget_render(PmWidgetUi *w);
/* Interpret one drained SDK event. A field activation opens a value dialog and a dialog answer
 * writes the field buffer (both handled internally, returning {PMW_NONE}); a plain row activation
 * returns {PMW_ACTIVATE,row} and Exit / document-close returns {PMW_BACK}, which the caller applies
 * with pm_ui_key and then calls pm_widget_render. */
PmWidgetAction pm_widget_event(PmWidgetUi *w, const BreadEvent *e);
#endif
