#ifndef PACKAGE_MANAGER_UI_H
#define PACKAGE_MANAGER_UI_H
#include "pm.h"
#define PM_UI_PACKAGE_NAME_CAPACITY 128

typedef enum { PM_UI_PREVIOUS, PM_UI_NEXT, PM_UI_LEFT, PM_UI_RIGHT, PM_UI_ENTER, PM_UI_BACK, PM_UI_HOME } PmUiKey;
typedef enum { PM_UI_NONE, PM_UI_INTENT_HOME, PM_UI_REFRESH, PM_UI_PLAN_INSTALL, PM_UI_PLAN_REMOVE, PM_UI_PLAN_UPDATE, PM_UI_PLAN_ALL, PM_UI_APPLY, PM_UI_REPO_ADD, PM_UI_REPO_TOGGLE, PM_UI_REPO_REMOVE, PM_UI_REPO_REFRESH, PM_UI_REPO_ADDRESS, PM_UI_REBOOT } PmUiIntent;
typedef struct { const PmCatalog *catalog; const PmRepos *repos; const PmPlan *plan; int busy, reboot_pending; const char *message, *log; } PmUiData;
typedef enum { PM_UI_MENU, PM_UI_BROWSE, PM_UI_INSTALLED, PM_UI_SEARCH, PM_UI_RESULTS, PM_UI_UPDATES, PM_UI_PACKAGE, PM_UI_REPOS, PM_UI_REPO, PM_UI_ADD_REPO, PM_UI_EDIT_ADDRESS, PM_UI_REMOVE_REPO, PM_UI_WAIT, PM_UI_CONFIRM, PM_UI_REVIEW, PM_UI_STATUS, PM_UI_LOG, PM_UI_REBOOT_MENU, PM_UI_REBOOT_CONFIRM, PM_UI_HELP, PM_UI_DESCRIPTION, PM_UI_CHECK, PM_UI_ADVANCED } PmUiPage;
typedef struct {
    PmUiData data;
    PmUiPage page, parent, return_page, help_parent, status_parent;
    size_t row, parent_row, return_row, help_row, list_rows[4], repo_index, pan, extent, width;
    size_t text_length;
    unsigned long requested_revision;
    unsigned long long reviewed_fingerprint;
    PmAction requested_action;
    const PmPlan *previous_plan;
    int awaiting_plan, plan_wait_busy, submitted, editing, search_submitted;
    int check_running, check_result;
    /* Advanced: list every Entware package, not only Bread packages for this unit. */
    int show_all;
    unsigned int prefix[PM_UI_PACKAGE_NAME_CAPACITY], prefix_length;
    unsigned long long prefix_time_ms;
    unsigned int menu_action;
    size_t menu_row;
    int menu_focus_valid;
    size_t status_row;
    unsigned int status_menu_action;
    int status_origin_valid;
    char status_repo_name[128];
    size_t check_updates;
    /* Sparse byte offsets keep direct plan/log rows bounded without allocation. */
    const char *detail_text;
    size_t detail_rows, detail_stride, detail_offsets[128];
    int detail_split;
    char list_names[4][128];
    char package_name[PM_UI_PACKAGE_NAME_CAPACITY], query[256], submitted_query[256], name[128], address[2048], error[160];
    char scratch[4096];
} PmUi;
void pm_ui_init(PmUi *ui, size_t width, const PmUiData *data);
void pm_ui_sync(PmUi *ui, const PmUiData *data);
/* The runtime calls this after refreshing and syncing the new catalog. */
void pm_ui_check_complete(PmUi *ui, int success);
void pm_ui_show_help(PmUi *ui);
/* Open/reset the result. Repository changes and reboot confirmation return to
 * safe parent menus, never a stale destructive confirmation. */
void pm_ui_show_status(PmUi *ui);
PmUiIntent pm_ui_key(PmUi *ui, PmUiKey key);
void pm_ui_edge(PmUi *ui, int last);
/* Complete UTF-8 row; native adapter translates and pans cells. */
const char *pm_ui_line(PmUi *ui, int *computer, int *routable);
size_t pm_ui_rows(const PmUi *ui);
/* Widget driver (see widget_ui.c): the full display text of ANY row with the surface
 * substitutions but no pan or edit-field override; whether the current page is a scrolling
 * text body (a document) and that body; and, if a row is a text-entry field, its buffer. */
const char *pm_ui_render_row(PmUi *ui, size_t row, int *computer);
int pm_ui_text_page(const PmUi *ui);
const char *pm_ui_reading_body(const PmUi *ui);
char *pm_ui_field_at(PmUi *ui, size_t row, size_t *capacity);
int pm_ui_character(PmUi *ui, unsigned int codepoint);
/* Monotonic milliseconds come from the runtime; no target clock ABI is used here.
 * Package-name prefixes are bounded and reset after one second or navigation. */
int pm_ui_character_at(PmUi *ui, unsigned int codepoint, unsigned long long now_ms);
void pm_ui_backspace(PmUi *ui);
void pm_ui_set_extent(PmUi *ui, size_t translated_cells);
const char *pm_ui_package(const PmUi *ui);
#endif
