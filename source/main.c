#define _GNU_SOURCE
#include "backend.h"
#include "ui.h"
#include "repos.h"
#include "reboot.h"
#include "app.h"
#include "text.h"
#include "runtime.h"
#include "install_view.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "compat.h"

#define PM_INSTALL_SCREEN 900           /* the pushed widget screen for an APPLY's progress + log */
static PmUi ui;
static PmBackend *backend;
static PmRepos repos;
static PmInstall install;
static BreadApp *app;
static const char *root="";
static int console_mode,dirty=1,reboot_latched;
static int check_queued,check_operation,last_backend_started,result_pending;
static int initial_load_pending=1;
static PmAction backend_action=PM_LOAD;
static size_t occupied;
static char notice[512],repo_details[4096];
static volatile sig_atomic_t stopping;
static uint64_t focus_epoch;
static int has_focus_epoch;
static pid_t repo_pid;
static pid_t reboot_pid;
static int repo_pipe=-1;
typedef struct {int result;char message[512];} RepoResult;
static void stop(int signal_number){(void)signal_number;stopping=1;}
static int busy(void){return repo_pid>0 || reboot_pid>0 || pm_backend_busy(backend);}
static void sync_ui(void) {
    occupied=0;
    PmUiData data={pm_backend_catalog(backend),&repos,pm_backend_plan(backend),busy(),
        reboot_latched||pm_reboot_pending(root),notice[0]?notice:pm_backend_message(backend),
        repo_details[0]?repo_details:pm_backend_log(backend)};
    pm_ui_sync(&ui,&data);dirty=1;
}
static void load_repos(void) {
    PmRepos next={0};char error[256];
    if(!pm_repos_load(root,&next,error,sizeof error)){pm_repos_free(&repos);repos=next;}
    else snprintf(notice,sizeof notice,"feeds: %s",error);
}
static void completed_check(int success) {
    check_operation=0;if(!check_queued)pm_ui_check_complete(&ui,success);dirty=1;
}
static void backend_start(PmAction action,const char *package) {
    if(busy()){snprintf(notice,sizeof notice,"working");sync_ui();return;}
    notice[0]=repo_details[0]=0;
    if(pm_backend_start(backend,action,package)) {
        last_backend_started=0;
        if(action==PM_LOAD)initial_load_pending=0;
        snprintf(notice,sizeof notice,"%s",errno==EBUSY?"installer busy":"cannot start");
        if(ui.awaiting_plan || action==PM_APPLY) {
            ui.awaiting_plan=ui.plan_wait_busy=0;pm_ui_show_status(&ui);
        }
        if(action==PM_REFRESH && check_operation){check_operation=0;pm_ui_check_complete(&ui,0);}
    } else {
        last_backend_started=1;backend_action=action;result_pending=0;
        if(action==PM_APPLY && !console_mode && !pm_install_is_open(&install) &&
           pm_install_open(&install,app,PM_INSTALL_SCREEN,"installing")<0)
            snprintf(notice,sizeof notice,"view unavailable: %.450s",bread_app_error());
    }
    sync_ui();
}
static void repo_start(PmUiIntent intent) {
    if(busy()){snprintf(notice,sizeof notice,"working");sync_ui();return;}
    pm_ui_show_status(&ui);
    int fds[2];if(pipe2(fds,O_CLOEXEC)){snprintf(notice,sizeof notice,"cannot start");sync_ui();return;}
    PmRepo selected={0};if(ui.repo_index<repos.count)selected=repos.items[ui.repo_index];
    repo_pid=fork();
    if(repo_pid<0){close(fds[0]);close(fds[1]);snprintf(notice,sizeof notice,"cannot start");sync_ui();return;}
    if(!repo_pid) {
        close(fds[0]);signal(SIGINT,SIG_IGN);signal(SIGHUP,SIG_IGN);signal(SIGTERM,SIG_IGN);
        RepoResult result={-1,"source unavailable"};
        if(intent==PM_UI_REPO_ADD)result.result=pm_repos_add(root,ui.name,ui.address,result.message,sizeof result.message);
        else if(intent==PM_UI_REPO_TOGGLE)result.result=pm_repos_toggle(root,&selected,result.message,sizeof result.message);
        else if(intent==PM_UI_REPO_REMOVE)result.result=pm_repos_remove(root,&selected,result.message,sizeof result.message);
        else if(intent==PM_UI_REPO_ADDRESS)result.result=pm_repos_address(root,&selected,ui.address,result.message,sizeof result.message);
        if(!result.result)snprintf(result.message,sizeof result.message,"saved; refresh lists");
        ssize_t ignored=write(fds[1],&result,sizeof result);(void)ignored;close(fds[1]);_exit(0);
    }
    close(fds[1]);repo_pipe=fds[0];fcntl(repo_pipe,F_SETFL,O_NONBLOCK);
    repo_details[0]=0;snprintf(notice,sizeof notice,"saving");sync_ui();
}
static void intent(PmUiIntent action) {
    switch(action) {
    case PM_UI_INTENT_HOME:
        pm_backend_cancel_plan(backend);
        if(!console_mode)(void)bread_app_home(app);
        break;
    case PM_UI_REFRESH:
        if(ui.page==PM_UI_CHECK && ui.check_running){check_queued=1;dirty=1;}
        else backend_start(PM_REFRESH,NULL);
        break;
    case PM_UI_REPO_REFRESH:backend_start(PM_REFRESH,NULL);break;
    case PM_UI_PLAN_INSTALL:backend_start(PM_PLAN_INSTALL,pm_ui_package(&ui));break;
    case PM_UI_PLAN_REMOVE:backend_start(PM_PLAN_REMOVE,pm_ui_package(&ui));break;
    case PM_UI_PLAN_UPDATE:backend_start(PM_PLAN_UPDATE,pm_ui_package(&ui));break;
    case PM_UI_PLAN_ALL:backend_start(PM_PLAN_ALL,NULL);break;
    case PM_UI_APPLY:backend_start(PM_APPLY,NULL);break;
    case PM_UI_REPO_ADD:case PM_UI_REPO_TOGGLE:case PM_UI_REPO_REMOVE:case PM_UI_REPO_ADDRESS:repo_start(action);break;
    case PM_UI_REBOOT:
        if(console_mode)snprintf(notice,sizeof notice,"reboot unavailable");
        else if(!busy()) {
            reboot_pid=fork();
            if(reboot_pid==0){execl("/sbin/reboot","reboot",(char*)NULL);_exit(127);}
            if(reboot_pid>0)snprintf(notice,sizeof notice,"reboot requested");
            else {reboot_pid=0;snprintf(notice,sizeof notice,"reboot failed");}
        }
        sync_ui();break;
    default:break;
    }
}
static void key(PmUiKey which) {
    occupied=0;
    PmUiPage before=ui.page;
    PmUiIntent action=pm_ui_key(&ui,which);
    if((before==PM_UI_CONFIRM || before==PM_UI_REVIEW || before==PM_UI_WAIT) &&
       ui.page!=PM_UI_CONFIRM && ui.page!=PM_UI_REVIEW && ui.page!=PM_UI_WAIT && action!=PM_UI_APPLY)
        pm_backend_cancel_plan(backend);
    intent(action);dirty=1;
}
static void poll_work(void) {
    if(reboot_pid>0) {
        int status=0;pid_t done=waitpid(reboot_pid,&status,WNOHANG);
        if(done==reboot_pid || (done<0 && errno!=EINTR)) {
            reboot_pid=0;
            snprintf(notice,sizeof notice,"%s",done>0&&WIFEXITED(status)&&WEXITSTATUS(status)==0?"reboot requested":"reboot failed");
            sync_ui();
        }
    }
    if(repo_pid>0) {
        int status;pid_t done=waitpid(repo_pid,&status,WNOHANG);
        if(done==repo_pid) {
            RepoResult result={-1,"save interrupted"};
            ssize_t count=read(repo_pipe,&result,sizeof result);close(repo_pipe);repo_pipe=-1;repo_pid=0;
            if(count!=(ssize_t)sizeof result)snprintf(result.message,sizeof result.message,"save interrupted");
            pm_backend_cancel_plan(backend);load_repos();backend_start(PM_LOAD,NULL);
            snprintf(notice,sizeof notice,"%s",result.message);snprintf(repo_details,sizeof repo_details,"%s",result.message);sync_ui();
        }
    }
    int progress=pm_backend_progress(backend);
    int changed=pm_backend_poll(backend);
    if(pm_install_is_open(&install))
        pm_install_sync(&install,pm_backend_percent(backend),pm_backend_message(backend),pm_backend_log(backend));
    if(changed) {
        if(pm_install_is_open(&install) && backend_action==PM_APPLY)
            pm_install_done(&install,!pm_backend_error(backend));
        if((backend_action==PM_APPLY||backend_action==PM_REFRESH)&&!check_queued&&
           !(ui.page==PM_UI_CHECK&&ui.check_running))result_pending=1;
        if(changed<0)snprintf(notice,sizeof notice,"service failed");
        if(pm_backend_reboot_pending(backend) && !reboot_latched) {
            reboot_latched=1;
            if(pm_reboot_mark(root))snprintf(notice,sizeof notice,"reboot needed");
        }
        load_repos();
        if(initial_load_pending&&backend_action==PM_LOAD) {
            initial_load_pending=0;
            if(ui.page==PM_UI_MENU||ui.page==PM_UI_STATUS||ui.page==PM_UI_LOG)
                (void)pm_ui_key(&ui,PM_UI_HOME);
        }
        sync_ui();
        if(check_operation && !busy()) {
            completed_check(changed>0&&!pm_backend_error(backend));
        }
    }
    if(check_queued && !busy()) {check_queued=0;check_operation=1;backend_start(PM_REFRESH,NULL);}
    else if(progress && !changed)sync_ui();
}
static void focus_changed(int active) {
    occupied=0;dirty=1;
    if(pm_install_is_open(&install))return;   /* the install widget screen owns focus; leave the surface UI frozen */
    /* Only an actual focus epoch invalidates a reviewed confirmation. Native
     * widget depth and per-key generations are SDK routing state. */
    if(ui.page==PM_UI_CONFIRM || ui.page==PM_UI_REVIEW || ui.page==PM_UI_WAIT || ui.page==PM_UI_REBOOT_CONFIRM) {
        pm_backend_cancel_plan(backend);key(PM_UI_BACK);
    }
    if(active && (busy()||result_pending) && ui.page!=PM_UI_CHECK){pm_ui_show_status(&ui);sync_ui();}
}
static void observe_focus(void) {
    BrtState state;
    if(!app||bread_app_state(app,&state))return;
    if(!has_focus_epoch){focus_epoch=state.focus_epoch;has_focus_epoch=1;return;}
    if(focus_epoch!=state.focus_epoch) {
        focus_epoch=state.focus_epoch;focus_changed(state.focused&&state.root_current);
    }
}
static unsigned surface_flags(void) {
    unsigned flags=ui.page==PM_UI_MENU?0:BRT_CAN_BACK;
    if(ui.page==PM_UI_CHECK&&!ui.check_running)flags|=BRT_DISMISS_ANY;
    if(ui.editing)flags|=BRT_EDITING;
    return flags;
}
static uint64_t view_identity(void) {
    /* Values and pan are deliberately absent: multi-character SDK text input
     * must survive editing. Semantic row/page changes clear queued old input. */
    const uint64_t values[]={(uint64_t)ui.page,ui.row,(uint64_t)ui.editing,ui.repo_index,
        (uint64_t)ui.parent,ui.parent_row,(uint64_t)ui.check_running,
        ui.data.catalog?ui.data.catalog->revision:0};
    uint64_t hash=UINT64_C(1469598103934665603);
    for(size_t i=0;i<sizeof(values)/sizeof(values[0]);i++) {
        uint64_t value=values[i];
        for(unsigned byte=0;byte<8;byte++){hash^=(unsigned char)value;hash*=UINT64_C(1099511628211);value>>=8;}
    }
    for(const unsigned char *p=(const unsigned char *)ui.package_name;*p;p++){hash^=*p;hash*=UINT64_C(1099511628211);}
    return hash;
}
static int update_surface(void) {
    int result=bread_app_surface(app,view_identity(),surface_flags());
    if(result<0){snprintf(notice,sizeof notice,"view unavailable: %.450s",bread_app_error());dirty=1;}
    return result==0;
}
static int check_blocks_input(const BrtInput *event) {
    if(ui.page!=PM_UI_CHECK||!ui.check_running)return 0;
    return event->kind!=BRT_INPUT_COMMAND || (event->command!=BRT_COMMAND_BACK&&
        event->command!=BRT_COMMAND_PAN_LEFT&&event->command!=BRT_COMMAND_PAN_RIGHT);
}
static void dispatch(const BrtInput *event) {
    if(event->kind==BRT_INPUT_STATE){observe_focus();return;}
    BrtState state;
    if(!app||bread_app_state(app,&state)||!state.focused||!state.root_current||
       state.native_depth||state.focus_transition||event->generation!=state.generation)return;
    if(check_blocks_input(event))return;
    if(event->kind==BRT_INPUT_COMMAND) {
        switch(event->command) {
        case BRT_COMMAND_PREVIOUS:key(PM_UI_PREVIOUS);break;
        case BRT_COMMAND_NEXT:case BRT_COMMAND_TAB:key(PM_UI_NEXT);break;
        case BRT_COMMAND_FIRST:pm_ui_edge(&ui,0);break;
        case BRT_COMMAND_LAST:pm_ui_edge(&ui,1);break;
        case BRT_COMMAND_SELECT:key(PM_UI_ENTER);break;
        case BRT_COMMAND_BACK:key(PM_UI_BACK);break;
        case BRT_COMMAND_PAN_LEFT:key(PM_UI_LEFT);break;
        case BRT_COMMAND_PAN_RIGHT:key(PM_UI_RIGHT);break;
        case BRT_COMMAND_BACKSPACE:pm_ui_backspace(&ui);break;
        case BRT_COMMAND_DISMISS:
            if(ui.page==PM_UI_CHECK&&!ui.check_running)key(PM_UI_ENTER);
            break;
        default:return;
        }
    } else if(event->kind==BRT_INPUT_ROUTE) {
        int computer,routable;(void)pm_ui_line(&ui,&computer,&routable);
        if(routable&&event->value<occupied)key(PM_UI_ENTER);else return;
    } else if(event->kind==BRT_INPUT_TEXT) {
        if(event->value==' '&&!ui.editing)key(PM_UI_ENTER);
        else (void)pm_ui_character_at(&ui,event->value,(unsigned long long)pm_monotonic_tick()*125u);
    } else return; /* Raw/native/global keys belong entirely to the SDK. */
    occupied=0;dirty=1;
}
static void native_frame(void) {
    int working=busy()||check_queued||ui.check_running;
    ui.width=bread_app_content_width(app,working,-1);
    int computer,routable;const char *line=pm_ui_line(&ui,&computer,&routable);
    if(ui.page==PM_UI_CHECK&&check_queued)line="waiting";
    const char *spoken=line;
    if(ui.editing)spoken=ui.page==PM_UI_SEARCH?"search text":
        ui.page==PM_UI_ADD_REPO&&ui.row<2?"name":"address";
    BreadAppFrame frame={.text=line,.speech_text=spoken,.computer=computer,.pan=ui.pan,
        .context=((unsigned long)ui.page<<24)|(unsigned long)ui.row,.busy=working,.percent=-1};
    size_t extent=0,used=0;
    if(bread_app_present(app,&frame,&extent,&used)) {
        occupied=used;size_t previous=ui.pan;pm_ui_set_extent(&ui,extent);dirty=previous!=ui.pan;
        if(result_pending&&!working&&ui.page==PM_UI_STATUS&&ui.row==0)result_pending=0;
    } else {
        occupied=0;
        BrtState state;
        if(!bread_app_state(app,&state)&&state.focused&&state.root_current&&!state.native_depth&&!state.focus_transition) {
            BreadAppFrame fallback={.text="display failed",.speech_text="display failed",
                .computer=1,.context=(unsigned long)-1,.busy=working,.percent=-1};
            (void)bread_app_present(app,&fallback,&extent,&used);
        }
    }
}
static void console_frame(void) {
    int computer,routable;const char *line=pm_ui_line(&ui,&computer,&routable);
    uint32_t *unicode;size_t n;
    if(!pm_text_decode(line,&unicode,&n)){pm_ui_set_extent(&ui,n);free(unicode);}
    printf("[%zu cells; pan %zu] %s\n",ui.width,ui.pan,line);fflush(stdout);dirty=0;
}
static int console(void) {
    char *line=NULL;size_t capacity=0;console_frame();
    while(getline(&line,&capacity,stdin)>0) {
        line[strcspn(line,"\r\n")]=0;poll_work();
        if(!strcmp(line,"quit"))break;
        if(!strcmp(line,"wait")){while(busy()||check_queued){poll_work();usleep(10000);}poll_work();}
        else if(ui.page==PM_UI_CHECK && !ui.check_running)key(PM_UI_ENTER);
        else if(!strcmp(line,"down"))key(PM_UI_NEXT);
        else if(!strcmp(line,"up"))key(PM_UI_PREVIOUS);
        else if(!strcmp(line,"enter"))key(PM_UI_ENTER);
        else if(!strcmp(line,"back"))key(PM_UI_BACK);
        else if(!strcmp(line,"home"))key(PM_UI_HOME);
        else if(!strcmp(line,"left"))key(PM_UI_LEFT);
        else if(!strcmp(line,"right"))key(PM_UI_RIGHT);
        else if(!strcmp(line,"backspace"))pm_ui_backspace(&ui);
        else if(!strncmp(line,"type ",5)) {
            uint32_t *text;size_t n;if(!pm_text_decode(line+5,&text,&n)){for(size_t i=0;i<n;i++)pm_ui_character_at(&ui,text[i],(unsigned long long)pm_monotonic_tick()*125u);free(text);}
        }
        console_frame();
    }
    free(line);return 0;
}
static void close_native(void) {
    while(app) {
        int closed=bread_app_close(app);
        if(!closed){app=NULL;break;}
        if(closed<0){fprintf(stderr,"Package Manager close: %s\n",bread_app_error());break;}
        BrtInput ignored={0};(void)bread_app_poll(app,20,&ignored);
    }
}
int main(int argc,char **argv) {
    const char *opkg=NULL;int daemon=0,width=20;
    for(int i=1;i<argc;i++) {
        if(!strcmp(argv[i],"--version")){puts("Package Manager 0.2-13");return 0;}
        else if(!strcmp(argv[i],"--probe")) {
            int cells=bread_app_cells();
            int good=cells>0&&bread_app_abi_version()==BREAD_APP_ABI_VERSION&&bread_app_probe();
            if(good)printf("Package Manager shared native SDK probe passed; %d cells; display untouched\n",cells);
            else fprintf(stderr,"Package Manager shared native SDK probe failed: %s\n",bread_app_error());
            return good?0:3;
        }
        else if(!strcmp(argv[i],"--console"))console_mode=1;
        else if(!strcmp(argv[i],"--daemon"))daemon=1;
        else if(!strcmp(argv[i],"--root") && i+1<argc)root=argv[++i];
        else if(!strcmp(argv[i],"--opkg") && i+1<argc)opkg=argv[++i];
        else if(!strcmp(argv[i],"--width") && i+1<argc){const char *value=argv[++i];if(!strcmp(value,"20"))width=20;else if(!strcmp(value,"40"))width=40;else return 2;}
        else {fputs("Usage: package-manager [--daemon] [--console --width 20|40 --root PATH --opkg PATH]\n",stderr);return 2;}
    }
    if(!console_mode && (*root || opkg)){fputs("Testing paths require --console\n",stderr);return 2;}
    umask(077);signal(SIGTERM,stop);signal(SIGINT,stop);signal(SIGHUP,stop);
    if(daemon && !console_mode) {
        pid_t child=fork();if(child<0)return 1;if(child)return 0;if(setsid()<0)return 1;
        int null=open("/dev/null",O_RDWR),log=open("/run/package-manager.log",O_WRONLY|O_APPEND|O_CREAT,0600);
        if(null>=0){dup2(null,0);dup2(null,1);if(null>2)close(null);}
        if(log>=0){dup2(log,2);if(log>2)close(log);}
    }
    int instance=-1;
    int activity=0;
    if(!console_mode) {
        char firmware[160];FILE *versions=fopen("/etc/sw-versions","r");
        if(!versions)return 3;
        int got=fgets(firmware,sizeof firmware,versions)!=NULL;fclose(versions);
        activity=got?pm_runtime_activity(firmware):-1;
        if(activity<0){fputs("Package Manager: unsupported native runtime\n",stderr);return 3;}
        instance=open("/run/package-manager.lock",O_CREAT|O_RDWR|O_CLOEXEC,0600);
        if(instance<0 || flock(instance,LOCK_EX|LOCK_NB))return 1;
        width=bread_app_cells();
        if(!width||bread_app_abi_version()!=BREAD_APP_ABI_VERSION)return 3;
        BreadAppOptions options={.name="package manager",.service_name="com.humanware.app.package_manager",
            .activity=activity,.width=(size_t)width};
        app=bread_app_open(&options);
        if(!app){fprintf(stderr,"Package Manager: %s\n",bread_app_error());return 3;}
    }
    backend=pm_backend_open(root,opkg);
    if(!backend){close_native();if(instance>=0)close(instance);return 4;}
    load_repos();PmUiData initial={pm_backend_catalog(backend),&repos,pm_backend_plan(backend),0,pm_reboot_pending(root),"",""};
    pm_ui_init(&ui,(size_t)width,&initial);backend_start(PM_LOAD,NULL);
    if(console_mode)console();
    else {
        observe_focus();
        while(!stopping||busy()) {
            if(!pm_install_is_open(&install))(void)update_surface();
            BrtInput event={0};int ready=bread_app_poll(app,20,&event);
            if(ready<0){fprintf(stderr,"Package Manager: %s\n",bread_app_error());break;}
            int was_install=pm_install_is_open(&install);
            BreadEvent widget;while(bread_app_event(app,&widget)==1)pm_install_event(&install,&widget);
            poll_work();observe_focus();
            if(was_install&&!pm_install_is_open(&install)){pm_ui_show_status(&ui);sync_ui();}   /* install screen closed: show the result on the surface */
            if(pm_install_is_open(&install))continue;                 /* the install screen owns the display */
            int current_surface=update_surface();
            if(ready>0&&current_surface)dispatch(&event);
            (void)update_surface();
            native_frame(); /* The SDK caches translation, frames and speech. */
        }
    }
    while(busy()) {
        poll_work();
        if(app){BrtInput ignored={0};(void)bread_app_poll(app,10,&ignored);}
        else usleep(10000);
    }
    poll_work();
    pm_install_close(&install);
    close_native();
    pm_backend_close(backend);pm_repos_free(&repos);
    if(instance>=0)close(instance);
    return 0;
}
