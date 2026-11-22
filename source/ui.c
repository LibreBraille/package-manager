#include "ui.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>

typedef enum { A_NONE, A_BROWSE, A_INSTALLED, A_SEARCH, A_CHECK, A_REPOS, A_HELP, A_STATUS, A_REBOOT_MENU, A_PACKAGE, A_QUERY, A_SEARCH_GO, A_INSTALL, A_REMOVE, A_UPDATE, A_ALL, A_CANCEL, A_APPLY, A_DETAIL, A_REPO, A_ADD_REPO, A_NAME, A_ADDRESS, A_SAVE_REPO, A_SAVE_ADDRESS, A_TOGGLE, A_REPO_REFRESH, A_REMOVE_REPO, A_REMOVE_NOW, A_REBOOT_CONFIRM, A_REBOOT_NOW, A_DESCRIPTION, A_SHOW_ALL, A_ADVANCED } Action;
typedef struct { const char *text; int computer; Action action; size_t index; } Row;
static const char *safe(const char *s) { return s ? s : ""; }
static unsigned int decode(const unsigned char **cursor) {
    const unsigned char *s=*cursor; unsigned int cp=*s;size_t n=1;
    if(*s>=0xc2&&*s<=0xdf){cp=*s&31;n=2;}
    else if(*s>=0xe0&&*s<=0xef){cp=*s&15;n=3;}
    else if(*s>=0xf0&&*s<=0xf4){cp=*s&7;n=4;}
    for(size_t i=1;i<n;i++){if(!s[i]||(s[i]&0xc0)!=0x80){*cursor=s+1;return *s;}cp=(cp<<6)|(s[i]&63);}
    *cursor=s+n;return cp;
}
static unsigned int fold(unsigned int cp) {
    if(cp>='A'&&cp<='Z')return cp+32;
    if((cp>=0xc0&&cp<=0xd6)||(cp>=0xd8&&cp<=0xde))return cp+32;
    if((cp>=0x100&&cp<=0x12f)||(cp>=0x132&&cp<=0x137)||(cp>=0x14a&&cp<=0x177))return (cp&1)?cp:cp+1;
    if(cp==0x178)return 0xff;
    if((cp>=0x391&&cp<=0x3a1)||(cp>=0x3a3&&cp<=0x3ab))return cp+32;
    if(cp==0x3c2)return 0x3c3;
    if(cp>=0x410&&cp<=0x42f)return cp+32;
    if(cp>=0x400&&cp<=0x40f)return cp+80;
    return cp;
}
static int contains(const char *text,const char *query) {
    const unsigned char *s=(const unsigned char *)text;
    if(!*query)return 1;
    while(*s){
        const unsigned char *a=s,*b=(const unsigned char *)query;
        while(*a&&*b){if(fold(decode(&a))!=fold(decode(&b)))break;if(!*b)return 1;}
        (void)decode(&s);
    }
    return 0;
}
static const PmPackage *package(const PmUi *u) {
    const PmCatalog *c=u->data.catalog;
    if(c) for(size_t i=0;i<c->count;i++) if(!strcmp(safe(c->items[i].name),u->package_name)) return &c->items[i];
    return NULL;
}
/* Fixed byte windows have deterministic UTF-8 boundaries and constant-time
 * row lookup. Moving a boundary back at most three bytes preserves every byte
 * of a valid codepoint; adjacent rows share exactly that same boundary. */
#define TEXT_SEGMENT 3496u
static int text_page(PmUiPage p) { return p==PM_UI_DESCRIPTION||p==PM_UI_REVIEW||p==PM_UI_LOG; }
static const char *view_text(const PmUi *u) {
    if(u->page==PM_UI_DESCRIPTION) { const PmPackage *p=package(u);return p&&*safe(p->description)?p->description:"no description"; }
    if(u->page==PM_UI_REVIEW)return u->data.plan&&*safe(u->data.plan->text)?u->data.plan->text:"no plan";
    return *safe(u->data.log)?u->data.log:"no details";
}
static int segmented(const PmUi *u) { return u->page==PM_UI_DESCRIPTION||u->text_length>8192; }
static int long_description(const char *s) {
    s=safe(s);for(size_t i=0;i<=32768;i++)if(!s[i])return 0;return 1;
}
static size_t text_boundary(const char *text,size_t index,size_t length) {
    if(index>=length)return length;
    for(unsigned i=0;i<3&&index&&((unsigned char)text[index]&0xc0)==0x80;i++)index--;
    return index;
}
typedef struct {size_t start,end;} DetailSpan;
static int detail_separator(unsigned char c,int split) {return c=='\n'||c=='\r'||(split&&c==';');}
static int detail_span(const char *text,size_t offset,int split,DetailSpan *span) {
    for(;;) {
        while(text[offset]&&detail_separator((unsigned char)text[offset],split)) {
            int summary=text[offset++]==';';
            if(summary)while(text[offset]==' '||text[offset]=='\t')offset++;
        }
        if(!text[offset])return 0;
        size_t content=offset;
        while(text[content]==' '||text[content]=='\t')content++;
        if(!text[content]||detail_separator((unsigned char)text[content],split)){offset=content;continue;}
        size_t end=offset;
        while(text[end]&&!detail_separator((unsigned char)text[end],split)&&end-offset<TEXT_SEGMENT)end++;
        if(end-offset==TEXT_SEGMENT)
            for(unsigned i=0;i<3&&end>offset&&((unsigned char)text[end]&0xc0)==0x80;i++)end--;
        *span=(DetailSpan){offset,end};return 1;
    }
}
static void details_sync(PmUi *u) {
    u->detail_text=u->page==PM_UI_CONFIRM?(u->data.plan?safe(u->data.plan->text):""):u->page==PM_UI_STATUS?safe(u->data.log):"";
    u->detail_split=u->page==PM_UI_CONFIRM;u->detail_rows=0;
    DetailSpan span;size_t offset=0;
    while(detail_span(u->detail_text,offset,u->detail_split,&span)){u->detail_rows++;offset=span.end;}
    size_t capacity=sizeof u->detail_offsets/sizeof u->detail_offsets[0];
    u->detail_stride=u->detail_rows?(u->detail_rows+capacity-1)/capacity:1;
    offset=0;
    for(size_t row=0;row<u->detail_rows;row++) {
        if(row%u->detail_stride==0)u->detail_offsets[row/u->detail_stride]=offset;
        if(!detail_span(u->detail_text,offset,u->detail_split,&span))break;
        offset=span.end;
    }
}
static const char *detail_line(PmUi *u,size_t row) {
    size_t block=row/u->detail_stride,offset=u->detail_offsets[block];DetailSpan span={0,0};
    for(size_t current=block*u->detail_stride;current<=row;current++) {
        if(!detail_span(u->detail_text,offset,u->detail_split,&span))return "";
        offset=span.end;
    }
    size_t length=span.end-span.start;memcpy(u->scratch,u->detail_text+span.start,length);u->scratch[length]=0;
    return u->scratch;
}
static const char *planned_version(const PmUi *u) {
    const PmPackage *p=package(u);
    const char *version=p?(u->requested_action==PM_PLAN_REMOVE?safe(p->installed):safe(p->version)):"";
    return *version?version:"unavailable";
}
static int list_slot(PmUiPage p) {
    return p==PM_UI_BROWSE?0:p==PM_UI_INSTALLED?1:p==PM_UI_RESULTS?2:3;
}
/* By default only Bread packages are listed: installable ones come from the
 * feeds bread-target selected for this unit, and installed ones stay listed
 * so they can be removed after a firmware change. */
static int offered(const PmUi *u,const PmPackage *p) { return p->available&&(u->show_all||p->bread_feed); }
static int kept(const PmUi *u,const PmPackage *p) { return *safe(p->installed)&&(u->show_all||p->bread); }
static int upgrade_offered(const PmUi *u,const PmPackage *p) { return p->upgradable&&(u->show_all||p->bread_feed||p->bread); }
static int matches(const PmUi *u,const PmPackage *p) {
    switch(u->page) {
    case PM_UI_BROWSE: return offered(u,p);
    case PM_UI_INSTALLED: return kept(u,p);
    case PM_UI_RESULTS: return (offered(u,p)||kept(u,p))&&(contains(safe(p->name),u->submitted_query)||contains(safe(p->description),u->submitted_query));
    case PM_UI_UPDATES: return upgrade_offered(u,p);
    default: return 0;
    }
}
static size_t match_count(const PmUi *u) {
    size_t n=0; const PmCatalog *c=u->data.catalog;
    if(c) for(size_t i=0;i<c->count;i++) if(matches(u,&c->items[i])) n++;
    return n;
}
static size_t upgrade_count(const PmUi *u) {
    size_t n=0; const PmCatalog *c=u->data.catalog;
    if(c)for(size_t i=0;i<c->count;i++)if(c->items[i].upgradable)n++;
    return n;
}
static Row row_at(const PmUi *u,size_t row) {
    Row result={"",0,A_NONE,0}; size_t n=0;
#define ROW(t,c,a,i) do { if(n++==row) { result=(Row){safe(t),c,a,i}; return result; } } while(0)
    switch(u->page) {
    case PM_UI_MENU:
        ROW("browse packages",0,A_BROWSE,0); ROW("check for updates",0,A_CHECK,0);
        ROW("installed",0,A_INSTALLED,0); ROW("search",0,A_SEARCH,0); ROW("repositories",0,A_REPOS,0); ROW("help",0,A_HELP,0);
        if(u->data.busy||*safe(u->data.message)) ROW(u->data.busy?"working":"status",0,A_STATUS,0);
        if(u->data.reboot_pending) ROW("reboot needed",0,A_REBOOT_MENU,0);
        ROW("advanced",0,A_ADVANCED,0);
        break;
    case PM_UI_ADVANCED:
        ROW(u->show_all?"other packages: on":"other packages: off",0,A_SHOW_ALL,0);
        ROW("include packages outside openbread in lists and updates",0,A_NONE,0);
        break;
    case PM_UI_BROWSE: case PM_UI_INSTALLED: case PM_UI_RESULTS: {
        const PmCatalog *c=u->data.catalog;
        if(c&&c->stale) ROW("old package lists",0,A_NONE,0);
        if(c) for(size_t i=0;i<c->count;i++) if(matches(u,&c->items[i])) ROW(c->items[i].name,1,A_PACKAGE,i);
        if(!match_count(u)) ROW(u->page==PM_UI_RESULTS?"no matches":u->page==PM_UI_UPDATES?(!u->show_all&&upgrade_count(u)?"no openbread updates":"no updates"):"no packages",0,A_NONE,0);
        break;
    }
    case PM_UI_UPDATES: {
        ROW(upgrade_count(u)?"updates available":"up to date",0,A_NONE,0);
        if(upgrade_count(u)) ROW("install updates",0,A_ALL,0);
        const PmCatalog *c=u->data.catalog;
        if(c&&c->stale) ROW("old package lists",0,A_NONE,0);
        if(c) for(size_t i=0;i<c->count;i++) if(matches(u,&c->items[i])) ROW(c->items[i].name,1,A_PACKAGE,i);
        if(!match_count(u)&&upgrade_count(u)) ROW("no openbread updates",0,A_NONE,0);
        break;
    }
    case PM_UI_SEARCH:
        ROW("search text",0,A_QUERY,0); ROW(*u->query?u->query:"enter search text",1,A_QUERY,0); ROW("search",0,A_SEARCH_GO,0); break;
    case PM_UI_PACKAGE: {
        const PmPackage *p=package(u);
        if(!p) { ROW("package unavailable",0,A_NONE,0); break; }
        ROW(p->name,1,A_NONE,0); ROW(long_description(p->description)?"read description":*safe(p->description)?p->description:"no description",0,long_description(p->description)?A_DESCRIPTION:A_NONE,0);
        if(p->mismatch) ROW("not for this unit",0,A_NONE,0);
        if(*safe(p->installed)) { if(p->upgradable) ROW("update",0,A_UPDATE,0); ROW("remove",0,A_REMOVE,0); }
        else if(p->available) ROW("install",0,A_INSTALL,0);
        ROW("version",0,A_NONE,0); ROW(*safe(p->version)?p->version:"unavailable",1,A_NONE,0);
        ROW("installed version",0,A_NONE,0); ROW(*safe(p->installed)?p->installed:"not installed",1,A_NONE,0);
        ROW("repository",0,A_NONE,0); ROW(*safe(p->repository)?p->repository:"unknown",1,A_NONE,0);
        ROW("dependencies",0,A_NONE,0); ROW(*safe(p->depends)?p->depends:"none declared",1,A_NONE,0);
        ROW("size",0,A_NONE,0); ROW(*safe(p->size)?p->size:"unknown",1,A_NONE,0);
        if(p->reboot) ROW("reboot required",0,A_NONE,0);
        break;
    }
    case PM_UI_REPOS:
        if(u->data.repos) for(size_t i=0;i<u->data.repos->count;i++) ROW(u->data.repos->items[i].name,1,A_REPO,i);
        ROW("add repository",0,A_ADD_REPO,0); break;
    case PM_UI_REPO: {
        if(!u->data.repos||u->repo_index>=u->data.repos->count) { ROW("repository missing",0,A_NONE,0); break; }
        const PmRepo *r=&u->data.repos->items[u->repo_index];
        ROW(r->name,1,A_NONE,0); ROW("address",0,r->writable?A_ADDRESS:A_NONE,0); ROW(r->url,1,A_NONE,0);
        ROW(r->enabled?"enabled: yes":"enabled: no",0,r->writable&&!r->managed?A_TOGGLE:A_NONE,0);
        ROW("refresh",0,A_REPO_REFRESH,0);
        if(r->managed) ROW("managed bread feeds",0,A_NONE,0);
        else if(r->writable) ROW("remove repository",0,A_REMOVE_REPO,0);
        else ROW("read only",0,A_NONE,0);
        break;
    }
    case PM_UI_ADD_REPO:
        ROW("name",0,A_NAME,0); ROW(*u->name?u->name:"enter name",1,A_NAME,0);
        ROW("address",0,A_ADDRESS,0); ROW(*u->address?u->address:"enter address",1,A_ADDRESS,0);
        ROW("save repository",0,A_SAVE_REPO,0); if(*u->error) ROW(u->error,0,A_NONE,0); break;
    case PM_UI_EDIT_ADDRESS:
        ROW("address",0,A_ADDRESS,0); ROW(*u->address?u->address:"enter address",1,A_ADDRESS,0);
        ROW("save address",0,A_SAVE_ADDRESS,0); if(*u->error) ROW(u->error,0,A_NONE,0); break;
    case PM_UI_REMOVE_REPO:
        ROW("cancel",0,A_CANCEL,0);
        if(u->data.repos&&u->repo_index<u->data.repos->count){ROW(u->data.repos->items[u->repo_index].name,1,A_NONE,0);ROW(u->data.repos->items[u->repo_index].url,1,A_NONE,0);}
        ROW("packages stay",0,A_NONE,0); ROW("remove now",0,A_REMOVE_NOW,0); break;
    case PM_UI_WAIT:
        ROW(u->data.busy&&*safe(u->data.message)?u->data.message:u->requested_action==PM_PLAN_REMOVE?"checking removal":u->requested_action==PM_PLAN_INSTALL?"checking install":u->requested_action==PM_PLAN_ALL?"preparing updates":"checking updates",0,A_NONE,0);
        ROW(u->requested_action==PM_PLAN_ALL?"all installed":u->package_name,1,A_NONE,0);
        ROW("cancel",0,A_CANCEL,0); break;
    case PM_UI_CHECK:
        ROW(u->check_running?"checking updates":u->check_result<0?(*safe(u->data.message)?u->data.message:"check failed"):u->check_updates?"updates available":"up to date",0,A_NONE,0);break;
    case PM_UI_CONFIRM:
        ROW("cancel",0,A_CANCEL,0); ROW("transaction",1,A_NONE,0);
        if(u->requested_action!=PM_PLAN_ALL){ROW("version",0,A_NONE,0);ROW(planned_version(u),1,A_NONE,0);}
        if(row>=n&&row-n<u->detail_rows)return (Row){"",1,A_DETAIL,row-n};
        n+=u->detail_rows;
        if(u->data.plan&&u->data.plan->reboot) ROW("reboot required",0,A_NONE,0);
        ROW(u->requested_action==PM_PLAN_ALL?"install updates":u->requested_action==PM_PLAN_REMOVE?"remove now":u->requested_action==PM_PLAN_INSTALL?"install now":"update now",0,A_APPLY,0);
        break;
    case PM_UI_DESCRIPTION:case PM_UI_REVIEW:case PM_UI_LOG:
        return (Row){view_text(u),u->page!=PM_UI_DESCRIPTION,A_NONE,0};
    case PM_UI_STATUS:
        ROW(u->data.busy?(*safe(u->data.message)?u->data.message:"working"):*u->error?u->error:*safe(u->data.message)?u->data.message:"ready",0,A_NONE,0);
        if(u->data.reboot_pending) ROW("reboot needed",0,A_REBOOT_MENU,0);
        if(row>=n&&row-n<u->detail_rows)return (Row){"",1,A_DETAIL,row-n};
        n+=u->detail_rows;
        break;
    case PM_UI_REBOOT_MENU: ROW("later",0,A_CANCEL,0); ROW("reboot now",0,A_REBOOT_CONFIRM,0); break;
    case PM_UI_REBOOT_CONFIRM: ROW("cancel",0,A_CANCEL,0); ROW("reboot now",0,A_REBOOT_NOW,0); break;
    case PM_UI_HELP:
        ROW("navigation",0,A_NONE,0); ROW("up and down select a row or read more text in long descriptions, plans and details. enter or routing opens a row. the center selects on ereader and opens home on other models. left and right pan. space+e returns, or exits at the main menu. space+h opens home; ereader also uses space+m.",0,A_NONE,0);
        ROW("searching",0,A_NONE,0); ROW("enter search text, type a query, then choose search. names and descriptions are matched without case sensitivity. in package lists, type a name prefix to jump. pause briefly to start a new prefix.",0,A_NONE,0);
        ROW("package changes",0,A_NONE,0); ROW("review the complete plan before install now, remove now or update now. cancel is selected first. a running change continues after back or home. reboot requirements may be unspecified.",0,A_NONE,0);
        ROW("repositories",0,A_NONE,0); ROW("add an opkg repository name and address. removing a repository leaves installed packages installed. managed bread addresses use the target selector.",0,A_NONE,0);
        ROW("advanced",0,A_NONE,0); ROW("lists show openbread packages for this unit. advanced, at the bottom of the main menu, has other packages. enable it to list individual packages from other repositories. check for updates opens results with install updates when updates are available, including dependencies. not for this unit marks an installed openbread package that no longer matches after a firmware change.",0,A_NONE,0); break;
    }
#undef ROW
    return result;
}
size_t pm_ui_rows(const PmUi *u) {
    /* Rows contain no empty labels. Text itself may be arbitrarily long. */
    size_t n=0;
    switch(u->page) {
    case PM_UI_MENU: return 7+(u->data.busy||*safe(u->data.message)?1:0)+(u->data.reboot_pending?1:0);
    case PM_UI_BROWSE: case PM_UI_INSTALLED: case PM_UI_RESULTS:
        n=match_count(u); return (n?n:1)+(u->data.catalog&&u->data.catalog->stale?1:0);
    case PM_UI_UPDATES:
        n=match_count(u);return 1+(upgrade_count(u)?1:0)+(u->data.catalog&&u->data.catalog->stale?1:0)+(n?n:upgrade_count(u)?1:0);
    case PM_UI_PACKAGE: { const PmPackage *p=package(u); return p?12+(*safe(p->installed)?(p->upgradable?2:1):p->available?1:0)+(p->reboot?1:0)+(p->mismatch?1:0):1; }
    case PM_UI_ADVANCED:return 2;
    case PM_UI_SEARCH:return 3;
    case PM_UI_REPOS:return (u->data.repos?u->data.repos->count:0)+1;
    case PM_UI_REPO:return u->data.repos&&u->repo_index<u->data.repos->count?6:1;
    case PM_UI_ADD_REPO:return 5+(*u->error?1:0);
    case PM_UI_EDIT_ADDRESS:return 3+(*u->error?1:0);
    case PM_UI_REMOVE_REPO:return 3+(u->data.repos&&u->repo_index<u->data.repos->count?2:0);
    case PM_UI_WAIT:return 3;
    case PM_UI_CHECK:return 1;
    case PM_UI_CONFIRM:return (u->requested_action==PM_PLAN_ALL?3:5)+u->detail_rows+(u->data.plan&&u->data.plan->reboot?1:0);
    case PM_UI_DESCRIPTION:case PM_UI_REVIEW:case PM_UI_LOG:
        return segmented(u)?(u->text_length+TEXT_SEGMENT-1)/TEXT_SEGMENT:1;
    case PM_UI_STATUS:return 1+u->detail_rows+(u->data.reboot_pending?1:0);
    case PM_UI_REBOOT_MENU:case PM_UI_REBOOT_CONFIRM:return 2;
    case PM_UI_HELP:return 10;
    }
    return 1;
}
static void remember_focus(PmUi *u);
static void page(PmUi *u,PmUiPage p,size_t row) { u->prefix_length=0;u->page=p; u->row=row; u->pan=0;u->extent=0;u->editing=0; if(text_page(p))u->text_length=strlen(view_text(u));details_sync(u);size_t n=pm_ui_rows(u); if(u->row>=n)u->row=n?n-1:0;if(p==PM_UI_MENU)remember_focus(u); }
void pm_ui_init(PmUi *u,size_t width,const PmUiData *data) {
    memset(u,0,sizeof *u); u->width=width==40?40:20; if(data)u->data=*data; page(u,PM_UI_MENU,0);
}
void pm_ui_check_complete(PmUi *u,int success) {
    if(!u->check_running)return;
    u->check_running=0;u->check_result=success?1:-1;u->check_updates=upgrade_count(u);
    if(u->page==PM_UI_CHECK){
        if(success&&u->check_updates)page(u,PM_UI_UPDATES,0);
        else {u->row=0;u->pan=0;u->extent=0;}
    }
}
static int plan_matches(const PmUi *u) {
    const PmPlan *p=u->data.plan;
    return p&&p->ready&&p->action==u->requested_action&&(p->action==PM_PLAN_ALL||!strcmp(p->package,u->package_name))&&u->data.catalog&&u->requested_revision==u->data.catalog->revision;
}
static unsigned long long fingerprint(const PmPlan *p) {
    unsigned long long h=1469598103934665603ULL;
    if(!p)return 0;
    for(const unsigned char *s=(const unsigned char *)safe(p->text);*s;s++){h^=*s;h*=1099511628211ULL;}
    h^=(unsigned int)p->reboot;return h;
}
static void remember_focus(PmUi *u) {
    if(u->page==PM_UI_MENU){u->menu_action=(unsigned int)row_at(u,u->row).action;u->menu_row=u->row;u->menu_focus_valid=1;}
    if(u->page==PM_UI_BROWSE||u->page==PM_UI_INSTALLED||u->page==PM_UI_RESULTS||u->page==PM_UI_UPDATES){
        int slot=list_slot(u->page);Row r=row_at(u,u->row);u->list_rows[slot]=u->row;
        if(r.action==A_PACKAGE&&strlen(r.text)<sizeof u->list_names[slot])strcpy(u->list_names[slot],r.text);else u->list_names[slot][0]=0;
    }
}
static void restore_focus(PmUi *u) {
    if(u->page==PM_UI_BROWSE||u->page==PM_UI_INSTALLED||u->page==PM_UI_RESULTS||u->page==PM_UI_UPDATES){
        int slot=list_slot(u->page);const char *name=u->list_names[slot];const PmCatalog *c=u->data.catalog;
        size_t row=(c&&c->stale?1:0)+(u->page==PM_UI_UPDATES?1+(upgrade_count(u)?1:0):0);
        if(*name&&c)for(size_t i=0;i<c->count;i++)if(matches(u,&c->items[i])){
            if(!strcmp(safe(c->items[i].name),name)){u->row=row;u->list_rows[slot]=row;break;}row++;
        }
    }
}
void pm_ui_show_status(PmUi *u) {
    if(u->page!=PM_UI_STATUS&&u->page!=PM_UI_LOG) {
        int transaction=u->page==PM_UI_WAIT||u->page==PM_UI_CONFIRM||u->page==PM_UI_REVIEW;
        u->status_parent=transaction?u->return_page:u->page;
        u->status_row=transaction?u->return_row:u->row;
        u->status_repo_name[0]=0;
        if(u->status_parent==PM_UI_REPO||u->status_parent==PM_UI_EDIT_ADDRESS||u->status_parent==PM_UI_REMOVE_REPO) {
            if(u->data.repos&&u->repo_index<u->data.repos->count)
                snprintf(u->status_repo_name,sizeof u->status_repo_name,"%s",safe(u->data.repos->items[u->repo_index].name));
            u->status_parent=PM_UI_REPOS;u->status_row=u->repo_index;
        } else if(u->status_parent==PM_UI_ADD_REPO) {
            snprintf(u->status_repo_name,sizeof u->status_repo_name,"%s",u->name);
            u->status_parent=PM_UI_REPOS;u->status_row=u->data.repos?u->data.repos->count:0;
        } else if(u->status_parent==PM_UI_REPOS&&u->data.repos&&u->status_row<u->data.repos->count) {
            snprintf(u->status_repo_name,sizeof u->status_repo_name,"%s",safe(u->data.repos->items[u->status_row].name));
        } else if(u->status_parent==PM_UI_REBOOT_CONFIRM) {
            u->status_parent=PM_UI_REBOOT_MENU;u->status_row=0;
        }
        u->status_menu_action=u->status_parent==PM_UI_MENU?
            (u->menu_focus_valid&&u->menu_row==u->row?u->menu_action:(unsigned int)row_at(u,u->row).action):0;
        u->status_origin_valid=1;
    }
    page(u,PM_UI_STATUS,0);
}
void pm_ui_show_help(PmUi *u){u->help_parent=u->page;u->help_row=u->row;page(u,PM_UI_HELP,0);}
void pm_ui_edge(PmUi *u,int last) {
    if(u->editing)return;
    u->prefix_length=0;
    size_t count=pm_ui_rows(u);u->row=last&&count?count-1:0;u->pan=0;u->extent=0;
    remember_focus(u);
}
void pm_ui_sync(PmUi *u,const PmUiData *data) {
    int completed=u->page==PM_UI_STATUS&&u->data.busy&&!data->busy;
    Action menu_action=u->page==PM_UI_MENU?
        u->menu_focus_valid&&u->menu_row==u->row?(Action)u->menu_action:row_at(u,u->row).action:A_NONE;
    if(data->busy&&!u->data.busy)u->error[0]=0;
    u->data=*data;
    if(menu_action!=A_NONE)for(size_t row=0;row<pm_ui_rows(u);row++)
        if(row_at(u,row).action==menu_action){u->row=row;break;}
    if(text_page(u->page))u->text_length=strlen(view_text(u));
    if(u->awaiting_plan) {
        if(data->busy)u->plan_wait_busy=1;
        else if(u->plan_wait_busy) {
            u->awaiting_plan=0;
            if(plan_matches(u)){u->reviewed_fingerprint=fingerprint(data->plan);page(u,PM_UI_CONFIRM,0);}
            else { snprintf(u->error,sizeof u->error,"%s",*safe(data->message)?data->message:"plan failed; retry"); pm_ui_show_status(u); }
        }
    } else if((u->page==PM_UI_CONFIRM||u->page==PM_UI_REVIEW)&&(!plan_matches(u)||u->reviewed_fingerprint!=fingerprint(data->plan))) {
        snprintf(u->error,sizeof u->error,"lists changed; retry"); pm_ui_show_status(u);
    }
    restore_focus(u);
    details_sync(u);
    if(completed&&u->page==PM_UI_STATUS){u->row=0;u->pan=0;u->extent=0;}
    size_t n=pm_ui_rows(u); if(u->row>=n){u->row=n?n-1:0;u->pan=0;}
    if(u->page==PM_UI_MENU)remember_focus(u);
}
static void back(PmUi *u) {
    if(u->editing){u->editing=0;u->pan=0;return;}
    switch(u->page) {
    case PM_UI_PACKAGE: page(u,u->parent,u->parent_row);restore_focus(u);break;
    case PM_UI_DESCRIPTION:page(u,PM_UI_PACKAGE,1);break;
    case PM_UI_HELP:page(u,u->help_parent,u->help_row);break;
    case PM_UI_ADVANCED:page(u,PM_UI_MENU,0);pm_ui_edge(u,1);break;
    case PM_UI_RESULTS:page(u,PM_UI_SEARCH,2);break;
    case PM_UI_REPO:page(u,PM_UI_REPOS,u->repo_index);break;
    case PM_UI_ADD_REPO:page(u,PM_UI_REPOS,u->data.repos?u->data.repos->count:0);break;
    case PM_UI_EDIT_ADDRESS:page(u,PM_UI_REPO,1);break;
    case PM_UI_REMOVE_REPO:page(u,PM_UI_REPO,5);break;
    case PM_UI_WAIT:case PM_UI_CONFIRM:u->awaiting_plan=0;page(u,u->return_page,u->return_row);break;
    case PM_UI_REVIEW:page(u,PM_UI_CONFIRM,2);break;
    case PM_UI_LOG:page(u,PM_UI_STATUS,1);break;
    case PM_UI_STATUS:
        page(u,u->status_origin_valid?u->status_parent:PM_UI_MENU,u->status_origin_valid?u->status_row:0);
        if(u->page==PM_UI_MENU&&u->status_menu_action) {
            for(size_t row=0;row<pm_ui_rows(u);row++)if(row_at(u,row).action==(Action)u->status_menu_action){u->row=row;break;}
            remember_focus(u);
        }
        if(u->page==PM_UI_REPOS&&*u->status_repo_name&&u->data.repos)
            for(size_t row=0;row<u->data.repos->count;row++)
                if(!strcmp(safe(u->data.repos->items[row].name),u->status_repo_name)){u->row=row;break;}
        restore_focus(u);break;
    case PM_UI_REBOOT_CONFIRM:page(u,PM_UI_REBOOT_MENU,0);break;
    default:page(u,PM_UI_MENU,u->page==PM_UI_INSTALLED?2:u->page==PM_UI_SEARCH?3:u->page==PM_UI_UPDATES?1:u->page==PM_UI_REPOS?4:u->page==PM_UI_HELP?5:0);break;
    }
}
static int blocked(PmUi *u) {
    if(!u->data.busy)return 0;
    pm_ui_show_status(u);return 1;
}
static PmUiIntent request_plan(PmUi *u,PmAction action) {
    if(blocked(u))return PM_UI_NONE;
    if((action!=PM_PLAN_ALL&&strlen(pm_ui_package(u))>=sizeof u->package_name)||!u->data.catalog) { snprintf(u->error,sizeof u->error,"name too long");return PM_UI_NONE; }
    u->return_page=u->page;u->return_row=u->row;u->requested_action=action;u->requested_revision=u->data.catalog->revision;
    u->awaiting_plan=1;u->plan_wait_busy=0;u->submitted=0;u->previous_plan=u->data.plan;u->error[0]=0;page(u,PM_UI_WAIT,0);
    return action==PM_PLAN_INSTALL?PM_UI_PLAN_INSTALL:action==PM_PLAN_REMOVE?PM_UI_PLAN_REMOVE:action==PM_PLAN_UPDATE?PM_UI_PLAN_UPDATE:PM_UI_PLAN_ALL;
}
PmUiIntent pm_ui_key(PmUi *u,PmUiKey key) {
    u->prefix_length=0;
    if(u->page==PM_UI_CHECK) {
        if(!u->check_running||key==PM_UI_BACK){page(u,PM_UI_MENU,1);return PM_UI_NONE;}
        if(key==PM_UI_HOME){page(u,PM_UI_MENU,1);return PM_UI_INTENT_HOME;}
        if(key==PM_UI_LEFT)u->pan=u->pan>u->width?u->pan-u->width:0;
        if(key==PM_UI_RIGHT && (!u->extent||u->pan+u->width<u->extent))u->pan+=u->width;
        return PM_UI_NONE;
    }
    if(key==PM_UI_HOME) { u->awaiting_plan=0; page(u,PM_UI_MENU,0); return PM_UI_INTENT_HOME; }
    if(key==PM_UI_BACK) {
        if(u->page==PM_UI_MENU){u->awaiting_plan=0;page(u,PM_UI_MENU,0);return PM_UI_INTENT_HOME;}
        back(u);return PM_UI_NONE;
    }
    if(key==PM_UI_LEFT) {u->pan=u->pan>u->width?u->pan-u->width:0;return PM_UI_NONE;}
    if(key==PM_UI_RIGHT) { if(!u->extent||u->pan+u->width<u->extent)u->pan+=u->width;return PM_UI_NONE; }
    if(key==PM_UI_PREVIOUS||key==PM_UI_NEXT) {
        if(u->editing)return PM_UI_NONE;
        size_t n=pm_ui_rows(u);u->row=key==PM_UI_NEXT?(u->row+1)%n:(u->row?u->row-1:n-1);u->pan=0;u->extent=0;
        remember_focus(u);
        return PM_UI_NONE;
    }
    if(key!=PM_UI_ENTER)return PM_UI_NONE;
    if(u->editing) {u->editing=0;u->pan=0;return PM_UI_NONE;}
    Row r=row_at(u,u->row);
    switch(r.action) {
    case A_BROWSE:page(u,PM_UI_BROWSE,u->list_rows[0]);remember_focus(u);break;
    case A_INSTALLED:page(u,PM_UI_INSTALLED,u->list_rows[1]);remember_focus(u);break;
    case A_SEARCH:page(u,PM_UI_SEARCH,0);break;
    case A_CHECK:u->check_running=1;u->check_result=0;u->check_updates=0;page(u,PM_UI_CHECK,0);return PM_UI_REFRESH;
    case A_REPOS:page(u,PM_UI_REPOS,u->repo_index);break;
    case A_HELP:pm_ui_show_help(u);break;
    case A_STATUS:pm_ui_show_status(u);break;
    case A_REBOOT_MENU:page(u,PM_UI_REBOOT_MENU,0);break;
    case A_ADVANCED:page(u,PM_UI_ADVANCED,0);break;
    case A_SHOW_ALL:u->show_all=!u->show_all;memset(u->list_rows,0,sizeof u->list_rows);memset(u->list_names,0,sizeof u->list_names);break;
    case A_PACKAGE: {
        const PmPackage *p=&u->data.catalog->items[r.index];
        if(strlen(safe(p->name))>=sizeof u->package_name) {snprintf(u->error,sizeof u->error,"name too long");pm_ui_show_status(u);break;}
        remember_focus(u);strcpy(u->package_name,safe(p->name));u->parent=u->page;u->parent_row=u->row;page(u,PM_UI_PACKAGE,0);break;
    }
    case A_DESCRIPTION:page(u,PM_UI_DESCRIPTION,0);break;
    case A_QUERY:u->editing=1;u->pan=0;break;
    case A_SEARCH_GO:strcpy(u->submitted_query,u->query);u->search_submitted=1;u->list_rows[2]=0;page(u,PM_UI_RESULTS,0);break;
    case A_INSTALL:return request_plan(u,PM_PLAN_INSTALL);
    case A_REMOVE:return request_plan(u,PM_PLAN_REMOVE);
    case A_UPDATE:return request_plan(u,PM_PLAN_UPDATE);
    case A_ALL:return request_plan(u,PM_PLAN_ALL);
    case A_CANCEL:back(u);break;
    case A_APPLY:
        if(!u->submitted&&!u->data.busy&&plan_matches(u)&&u->reviewed_fingerprint==fingerprint(u->data.plan)) {u->submitted=1;pm_ui_show_status(u);return PM_UI_APPLY;}break;
    case A_REPO:u->repo_index=r.index;page(u,PM_UI_REPO,0);break;
    case A_ADD_REPO:if(!blocked(u)){u->name[0]=u->address[0]=u->error[0]=0;page(u,PM_UI_ADD_REPO,0);}break;
    case A_NAME:if(!u->data.busy)u->editing=1;break;
    case A_ADDRESS:
        if(u->data.busy)break;
        if(u->page==PM_UI_REPO) {const PmRepo *repo=&u->data.repos->items[u->repo_index];strcpy(u->address,repo->url);u->error[0]=0;page(u,PM_UI_EDIT_ADDRESS,0);}
        u->editing=1;break;
    case A_SAVE_REPO:case A_SAVE_ADDRESS:
        if(blocked(u))break;
        if(!*u->address||(r.action==A_SAVE_REPO&&!*u->name)){snprintf(u->error,sizeof u->error,"name/address needed");break;}
        pm_ui_show_status(u);return r.action==A_SAVE_REPO?PM_UI_REPO_ADD:PM_UI_REPO_ADDRESS;
    case A_TOGGLE:if(!blocked(u)){pm_ui_show_status(u);return PM_UI_REPO_TOGGLE;}break;
    case A_REPO_REFRESH:if(!blocked(u)){pm_ui_show_status(u);return PM_UI_REPO_REFRESH;}break;
    case A_REMOVE_REPO:if(!blocked(u))page(u,PM_UI_REMOVE_REPO,0);break;
    case A_REMOVE_NOW:if(!blocked(u)){pm_ui_show_status(u);return PM_UI_REPO_REMOVE;}break;
    case A_REBOOT_CONFIRM:if(!u->data.busy&&u->data.reboot_pending)page(u,PM_UI_REBOOT_CONFIRM,0);break;
    case A_REBOOT_NOW:if(!u->data.busy&&u->data.reboot_pending){pm_ui_show_status(u);return PM_UI_REBOOT;}break;
    default:break;
    }
    return PM_UI_NONE;
}
static char *field(PmUi *u,size_t *capacity) {
    Row r=row_at(u,u->row);
    if(r.action==A_QUERY){*capacity=sizeof u->query;return u->query;}
    if(r.action==A_NAME){*capacity=sizeof u->name;return u->name;}
    if(r.action==A_ADDRESS){*capacity=sizeof u->address;return u->address;}
    return NULL;
}
static int select_prefix(PmUi *u,unsigned int cp,unsigned long long now_ms) {
    if(!u->prefix_length||now_ms<u->prefix_time_ms||now_ms-u->prefix_time_ms>1000)
        u->prefix_length=0;
    u->prefix_time_ms=now_ms;
    if(u->prefix_length>=sizeof u->prefix/sizeof u->prefix[0])return 0;
    u->prefix[u->prefix_length++]=fold(cp);
    const PmCatalog *catalog=u->data.catalog;
    size_t row=(catalog&&catalog->stale?1:0)+(u->page==PM_UI_UPDATES?1+(upgrade_count(u)?1:0):0);
    if(catalog)for(size_t i=0;i<catalog->count;i++)if(matches(u,&catalog->items[i])) {
        const unsigned char *name=(const unsigned char *)safe(catalog->items[i].name);
        unsigned int matched=0;
        while(matched<u->prefix_length&&*name&&fold(decode(&name))==u->prefix[matched])matched++;
        if(matched==u->prefix_length){u->row=row;u->pan=0;u->extent=0;remember_focus(u);return 1;}
        row++;
    }
    return 0;
}
int pm_ui_character_at(PmUi *u,unsigned int cp,unsigned long long now_ms) {
    size_t cap=0;char *s;unsigned char bytes[4];size_t n;
    if(cp<32||cp==127||cp>0x10ffff||(cp>=0xd800&&cp<=0xdfff))return 0;
    if(!u->editing&&(u->page==PM_UI_BROWSE||u->page==PM_UI_INSTALLED||u->page==PM_UI_RESULTS||u->page==PM_UI_UPDATES))
        return select_prefix(u,cp,now_ms);
    if(!u->editing||u->data.busy)return 0;
    s=field(u,&cap);if(!s)return 0;
    if(cp<0x80){bytes[0]=(unsigned char)cp;n=1;}
    else if(cp<0x800){bytes[0]=(unsigned char)(0xc0|(cp>>6));bytes[1]=(unsigned char)(0x80|(cp&63));n=2;}
    else if(cp<0x10000){bytes[0]=(unsigned char)(0xe0|(cp>>12));bytes[1]=(unsigned char)(0x80|((cp>>6)&63));bytes[2]=(unsigned char)(0x80|(cp&63));n=3;}
    else {bytes[0]=(unsigned char)(0xf0|(cp>>18));bytes[1]=(unsigned char)(0x80|((cp>>12)&63));bytes[2]=(unsigned char)(0x80|((cp>>6)&63));bytes[3]=(unsigned char)(0x80|(cp&63));n=4;}
    size_t used=strlen(s);if(used+n>=cap){snprintf(u->error,sizeof u->error,"text too long");return 0;}memcpy(s+used,bytes,n);s[used+n]=0;u->pan=0;u->extent=0;return 1;
}
int pm_ui_character(PmUi *u,unsigned int cp) {return pm_ui_character_at(u,cp,u->prefix_time_ms);}
void pm_ui_backspace(PmUi *u) {
    size_t cap=0;char *s;if(!u->editing||u->data.busy)return;s=field(u,&cap);if(!s)return;
    size_t n=strlen(s);if(!n)return;do{n--;}while(n&&((unsigned char)s[n]&0xc0)==0x80);s[n]=0;u->pan=0;u->extent=0;
}
/* The full display text of ANY row (no panning, no edit-field override), with the per-row
 * substitutions the surface renderer applies: a detail body line, the updates-count header, and
 * the confirm transaction verb. The widget driver builds a page's rows from this; pm_ui_line adds
 * the current-row-only concerns (segment slicing, the editing field value) on top for the console
 * renderer. Returns a pointer that may alias u->scratch, so a caller copies before the next call. */
const char *pm_ui_render_row(PmUi *u,size_t row,int *computer) {
    Row r=row_at(u,row);const char *text=r.text;
    if(r.action==A_DETAIL)text=detail_line(u,r.index);
    if(u->page==PM_UI_UPDATES&&row==0&&upgrade_count(u)){
        snprintf(u->scratch,sizeof u->scratch,"updates: %zu",upgrade_count(u));text=u->scratch;
    }
    if(u->page==PM_UI_CONFIRM&&row==1){
        if(u->requested_action==PM_PLAN_ALL)text="all installed packages";
        else {
            const char *verb=u->requested_action==PM_PLAN_INSTALL?"install":u->requested_action==PM_PLAN_REMOVE?"remove":"update";
            int n=snprintf(u->scratch,sizeof u->scratch,"%s %s",verb,u->package_name);
            text=n>=0&&(size_t)n<sizeof u->scratch?u->scratch:u->data.plan?safe(u->data.plan->text):"plan unavailable";
        }
    }
    if(computer)*computer=r.computer;
    return text;
}
/* -- Widget-driver accessors (the surface renderer does not use these). -- */
/* The current page is a scrolling text body (a document), not a list of rows. */
int pm_ui_text_page(const PmUi *u){return text_page(u->page);}
/* That body as one string (DESCRIPTION/REVIEW/LOG); undefined on other pages. */
const char *pm_ui_reading_body(const PmUi *u){return view_text(u);}
/* If ROW is a text-entry field, its backing buffer and capacity (so the driver can open a value
 * dialog pre-filled with it and copy the answer back, bounded); else NULL. */
char *pm_ui_field_at(PmUi *u,size_t row,size_t *capacity) {
    Action a=row_at(u,row).action;
    if(a==A_QUERY){*capacity=sizeof u->query;return u->query;}
    if(a==A_NAME){*capacity=sizeof u->name;return u->name;}
    if(a==A_ADDRESS){*capacity=sizeof u->address;return u->address;}
    return NULL;
}
const char *pm_ui_line(PmUi *u,int *computer,int *routable) {
    int comp=0;const char *text=pm_ui_render_row(u,u->row,&comp);
    if(text_page(u->page)&&segmented(u)) {
        size_t start=text_boundary(text,u->row*TEXT_SEGMENT,u->text_length);
        size_t end=text_boundary(text,(u->row+1)*TEXT_SEGMENT,u->text_length);
        size_t length=end-start;memcpy(u->scratch,text+start,length);u->scratch[length]=0;text=u->scratch;
    }
    if(u->editing){size_t cap;const char *s=field(u,&cap);text=s&&*s?s:"enter text";comp=1;}
    if(computer)*computer=comp;
    /* Occupied informational rows still accept routing, with no side effect. */
    if(routable)*routable=*text!=0;
    return text;
}
void pm_ui_set_extent(PmUi *u,size_t cells) {u->extent=cells; if(!cells||cells<=u->width)u->pan=0;else if(u->pan>=cells)u->pan=((cells-1)/u->width)*u->width;}
const char *pm_ui_package(const PmUi *u){return u->package_name;}
