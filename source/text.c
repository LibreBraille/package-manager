#include "text.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
int pm_text_decode(const char *text, uint32_t **out, size_t *count) {
    if (!text || !out || !count) { errno=EINVAL; return -1; }
    *out=NULL; *count=0;
    size_t length=strlen(text);
    if (length>65536) { errno=E2BIG; return -1; }
    uint32_t *result=malloc((length+1)*sizeof(*result));
    if (!result) return -1;
    const unsigned char *s=(const unsigned char *)text;
    size_t n=0;
    while (*s) {
        uint32_t c=*s++; unsigned extra=0;
        if (c>=0xc2 && c<=0xdf) { c&=31; extra=1; }
        else if(c>=0xe0 && c<=0xef) { c&=15; extra=2; }
        else if(c>=0xf0 && c<=0xf4) { c&=7; extra=3; }
        else if(c>=128) goto invalid;
        for(unsigned i=0;i<extra;i++) {
            if ((*s&0xc0)!=0x80) goto invalid;
            c=(c<<6)|(*s++&63);
        }
        if ((extra==1 && c<0x80) || (extra==2 && c<0x800) ||
            (extra==3 && c<0x10000) || c>0x10ffff || (c>=0xd800 && c<=0xdfff)) goto invalid;
        /* Display prose as a single line; never pass terminal/control bytes. */
        if (c<32 || (c>=0x7f && c<=0x9f)) c=' ';
        result[n++]=c;
    }
    *out=result; *count=n; return 0;
invalid:
    free(result); errno=EILSEQ; return -1;
}
size_t pm_text_window(const unsigned char *cells,size_t count,size_t pan,size_t width,unsigned char *frame) {
    memset(frame,0,width);
    if (pan>=count) return 0;
    size_t n=count-pan;
    if(n>width)n=width;
    memcpy(frame,cells+pan,n); return n;
}
