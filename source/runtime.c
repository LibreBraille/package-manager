#include "runtime.h"
#include <ctype.h>
#include <stddef.h>
#include <string.h>
static int word(const char **source,char *out,size_t capacity) {
    const unsigned char *p=(const unsigned char *)*source;
    while(isspace(*p))p++;
    size_t count=0;
    while(*p&&!isspace(*p)){if(count+1>=capacity)return -1;out[count++]=(char)*p++;}
    out[count]=0;*source=(const char *)p;return count?0:-1;
}
int pm_runtime_activity(const char *record) {
    char product[64],version[64];if(!record)return -1;
    if(word(&record,product,sizeof product)||word(&record,version,sizeof version))return -1;
    while(isspace((unsigned char)*record))record++;
    if(*record)return -1;
    if(!strcmp(product,"NLS_eReader")&&!strcmp(version,"3.0.1_build3486"))return 1001;
    if(!strcmp(product,"NLS_eReader")&&!strcmp(version,"3.1.0_build4432"))return 1001;
    if(!strcmp(product,"Braille_Reader")&&!strcmp(version,"2.6.0_build5120"))return 1001;
    return -1;
}
int pm_launcher_activity(const char *record) {
    static const struct {const char *launcher;int activity;} slots[]={
        {"wiki",24},{"InternetRadio",30},{"TuneinRadio",32},{"notes",29},
        {"BrailleTranslator",31},{"podcasts",25},{"eole",26}};
    char launcher[64];if(!record||word(&record,launcher,sizeof launcher))return -1;
    while(isspace((unsigned char)*record))record++;
    if(*record)return -1;
    for(size_t i=0;i<sizeof slots/sizeof slots[0];i++)if(!strcmp(launcher,slots[i].launcher))return slots[i].activity;
    return -1;
}
