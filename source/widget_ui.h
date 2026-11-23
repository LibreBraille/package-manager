#ifndef PACKAGE_MANAGER_WIDGET_UI_H
#define PACKAGE_MANAGER_WIDGET_UI_H
#include "app.h"
#include "ui.h"
#include <stdint.h>

/* Drives the Package Manager with runtime widgets instead of the braille surface. The app runs as
 * a widget-root app: the root list (screen 0) holds the current page's rows; over it the driver
 * pushes one overlay when the page calls for it -- a document for a reading page (long description,
 * plan, log), an ask dialog for a yes/no confirm (remove a repository, reboot), a wait screen while
 * the backend plans or refreshes. A text field (search text, a repository name or address) is an
 * inline edit-field widget in the list itself, not a separate screen; its value is read back from
 * the firmware when the page's action row (search, save) is activated. ui.c's page/row model is
 * reused unchanged: the driver builds each page from pm_ui_rows/pm_ui_render_row and reports
 * activations and Back so the caller applies them with pm_ui_key, exactly as the surface dispatch()
 * did. The install progress/log screen (install_view) is a separate pushed screen. */

#define PMW_NO_PAGE ((uint32_t)-1)

typedef enum { PMW_NONE, PMW_ACTIVATE, PMW_BACK } PmWidgetKind;
typedef struct { PmWidgetKind kind; size_t row; } PmWidgetAction;

typedef struct {
    BreadApp *app;
    PmUi *ui;
    uint32_t list_page;     /* page the root list reflects, or PMW_NO_PAGE */
    uint64_t list_id;       /* identity of the root list's content, to rebuild only on change */
    int overlay;            /* the overlay kind currently up (PK_LIST = none; see widget_ui.c) */
    uint32_t overlay_page;  /* the page that overlay belongs to */
    char wait_msg[128];     /* the message last set on the wait screen */
} PmWidgetUi;

/* Build the root list for the current page. Returns 0, or -1 with bread_app_error() set. */
int pm_widget_open(PmWidgetUi *w, BreadApp *app, PmUi *ui);
/* Reconcile the widget tree with ui->page and its rows (after navigation or a backend update):
 * rebuild the root list when its content changed, and push/pop/update the document, ask dialog or
 * wait screen the page calls for. Returns 0, or -1 when the page's overlay could not be shown (an
 * error is shown): the caller then steps back with pm_ui_key(PM_UI_BACK) and renders again, so the
 * page matches the root list still showing. */
int pm_widget_render(PmWidgetUi *w);
/* Interpret one drained SDK event. An ask dialog's answer maps to its confirm or cancel row. A row
 * activation returns {PMW_ACTIVATE,row}; when that row is an action on a text-field page, the inline
 * fields' current values are first read back into the model buffers so the action sees them. Exit /
 * document / wait close returns {PMW_BACK}, which the caller applies with pm_ui_key then calls
 * pm_widget_render. */
PmWidgetAction pm_widget_event(PmWidgetUi *w, const BreadEvent *e);
#endif
