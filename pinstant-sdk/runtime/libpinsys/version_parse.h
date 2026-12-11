/* SPDX-License-Identifier: MIT
 * Private SDK version grammar: MAJOR.MINOR.PATCH[-rcN]. No scanf/locale or
 * target-libc numeric conversion. UINT32_MAX in component3 means release.
 */
#ifndef PINSYS_VERSION_PARSE_H
#define PINSYS_VERSION_PARSE_H
#include <stdint.h>
#include <pinstant/pin_version.h>

static inline int pinsys_version_digits(const char **input,uint32_t *out)
{
    const char *p=*input;uint32_t value=0;
    if(*p<'0'||*p>'9')return -1;
    if(*p=='0'&&p[1]>='0'&&p[1]<='9')return -1;
    do{
        uint32_t digit=(uint32_t)(*p-'0');
        if(value>(UINT32_MAX-digit)/10u)return -1;
        value=value*10u+digit;p++;
    }while(*p>='0'&&*p<='9');
    *input=p;*out=value;return 0;
}
static inline int pinsys_version_parse(const char *text,uint32_t out[4])
{
    if(!text||!out)return -1;
    const char *p=text;uint32_t v[4];
    for(unsigned i=0;i<3;i++){
        if(pinsys_version_digits(&p,v+i))return -1;
        if(i<2){if(*p!='.')return -1;p++;}
    }
    v[3]=UINT32_MAX;
    if(*p){
        if(*p++!='-'||*p++!='r'||*p++!='c')return -1;
        if(pinsys_version_digits(&p,v+3)||v[3]==UINT32_MAX)return -1;
    }
    if(*p)return -1;
    for(unsigned i=0;i<4;i++)out[i]=v[i];
    return 0;
}
static inline int pinsys_version_at_most(const char *minimum,const char *current)
{
    uint32_t a[4],b[4];
    if(pinsys_version_parse(minimum,a)||pinsys_version_parse(current,b))return 0;
    for(unsigned i=0;i<4;i++){if(a[i]<b[i])return 1;if(a[i]>b[i])return 0;}
    return 1;
}
static inline int pinsys_sdk_minimum_ok(const char *minimum)
{return pinsys_version_at_most(minimum,PIN_SDK_VERSION);}
#endif
