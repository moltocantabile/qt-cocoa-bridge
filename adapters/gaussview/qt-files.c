/* The shipped SCUtil line helpers otherwise encode all text as Latin-1.
 * Load the Qt companion only when a Qt file helper is actually called.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

typedef int64_t (*read_line_fn)(void *,void *,int64_t);
typedef int64_t (*write_adapter_fn)(void *,const void *);
typedef void (*decode_adapter_fn)(void *);
typedef int (*read_string_fn)(void *,int,void *);
typedef bool (*read_word_fn)(void *,void *);
static pthread_once_t text_files_once=PTHREAD_ONCE_INIT;
static write_adapter_fn write_adapter;
static decode_adapter_fn decode_adapter;
static read_line_fn original_read;
static read_string_fn original_string;
static read_word_fn original_word;
static pthread_once_t ascii_once=PTHREAD_ONCE_INIT;
static void *(*original_ascii)(void *,const char *,int);

static void initialize_ascii(void)
{
    original_ascii=dlsym(RTLD_NEXT,"_ZN7QString9fromAsciiEPKci");
    if(!original_ascii) {
        fputs("gv-direct: original Qt string conversion is unavailable\n",stderr);
        abort();
    }
}

static void initialize_text_files(void)
{
    original_read=dlsym(RTLD_NEXT,"_ZN11SCUtil_File8readLineER7QStringx");
    original_string=dlsym(RTLD_NEXT,"_ZN11SCUtil_File10ReadStringEiR7QString");
    original_word=dlsym(RTLD_NEXT,"_ZN11SCUtil_File8readWordER7QString");
    void *module=dlopen("qt-appearance.so",RTLD_NOW|RTLD_LOCAL);
    if(module) {
        write_adapter=dlsym(module,"gv_direct_scutil_write_line");
        decode_adapter=dlsym(module,"gv_direct_scutil_decode_text");
    }
    if(!write_adapter||!decode_adapter||!original_read||!original_string||!original_word)
        fputs("gv-direct: Qt text-file conversion could not start\n",stderr);
}

int64_t local_write_line(void *,const void *) __asm__("_ZN11SCUtil_File9writeLineERK7QString");
int64_t local_write_line(void *file,const void *line)
{
    pthread_once(&text_files_once,initialize_text_files);
    return write_adapter?write_adapter(file,line):-1;
}

int64_t local_read_line(void *,void *,int64_t) __asm__("_ZN11SCUtil_File8readLineER7QStringx");
int64_t local_read_line(void *file,void *line,int64_t maximum)
{
    pthread_once(&text_files_once,initialize_text_files);
    if(!decode_adapter||!original_read||!line)return -1;
    int64_t result=original_read(file,line,maximum);
    decode_adapter(line);
    return result;
}

int local_read_string(void *,int,void *) __asm__("_ZN11SCUtil_File10ReadStringEiR7QString");
int local_read_string(void *file,int maximum,void *text)
{
    pthread_once(&text_files_once,initialize_text_files);
    if(!decode_adapter||!original_string||!text)return 0;
    int result=original_string(file,maximum,text);
    decode_adapter(text);
    return result;
}

bool local_read_word(void *,void *) __asm__("_ZN11SCUtil_File8readWordER7QString");
bool local_read_word(void *file,void *text)
{
    pthread_once(&text_files_once,initialize_text_files);
    if(!decode_adapter||!original_word||!text)return false;
    bool result=original_word(file,text);
    decode_adapter(text);
    return result;
}

/* These two GCom parsers read raw bytes directly instead of using SCUtil's
 * QString file helpers. Qt4's nontrivial QString return uses the first x86-64
 * argument as its destination. Keep every other fromAscii caller unchanged.
 */
void *local_ascii(void *,const char *,int) __asm__("_ZN7QString9fromAsciiEPKci");
void *local_ascii(void *result,const char *text,int length)
{
    void *caller=__builtin_return_address(0);
    pthread_once(&ascii_once,initialize_ascii);
    original_ascii(result,text,length);
    if(!text)return result;
    size_t size=length<0?strlen(text):(size_t)length;
    bool high=false;
    for(size_t i=0;i<size;++i)if((unsigned char)text[i]>127){high=true;break;}
    if(!high)return result;
    Dl_info info={0};
    if(dladdr(caller,&info)&&info.dli_sname&&
       (!strcmp(info.dli_sname,"_ZN21SCUtil_ConnectionGCom19ReadGaussLink0RouteER7QStringS1_")||
        !strcmp(info.dli_sname,"_ZN21SCUtil_ConnectionGCom21ReadGaussTitleChgMultER7QStringS1_"))) {
        pthread_once(&text_files_once,initialize_text_files);
        if(!decode_adapter)abort();
        decode_adapter(result);
    }
    return result;
}
