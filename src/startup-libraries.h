/* Load the shipped Qt support modules before the display service starts its
 * threads. Late file mappings otherwise repeatedly stop sibling guest vCPUs.
 * Keep one local reference per module; Qt still discovers, validates and
 * instantiates its own plugins, and failed optional loads use its normal path. */
#include <iconv.h>

static pthread_once_t qt_libraries_once=PTHREAD_ONCE_INIT;
static void prepare_qt_libraries(void)
{
    const char *directory=getenv("QT_COCOA_APP_DIR");
    if(!dlsym(RTLD_NEXT,"_ZN12QApplication4execEv"))return;
    int saved_errno=errno;
    iconv_t unicode=iconv_open("UTF-16","UTF-8");
    if(unicode!=(iconv_t)-1)iconv_close(unicode);
    (void)dlopen("libXinerama.so.1",RTLD_LAZY|RTLD_LOCAL);
    (void)dlopen("qt-appearance.so",RTLD_NOW|RTLD_LOCAL);
    if(!directory||!*directory){errno=saved_errno;return;}
    static const char *const plugins[]={"gif","ico","jpeg","mng","svg","tga","tiff"};
    for(unsigned i=0;i<sizeof(plugins)/sizeof(*plugins);++i){
        char path[PATH_MAX];
        int count=snprintf(path,sizeof(path),"%s/plugins/imageformats/libq%s.so",directory,plugins[i]);
        if(count>0&&(size_t)count<sizeof(path))(void)dlopen(path,RTLD_LAZY|RTLD_LOCAL);
    }
    errno=saved_errno;
}
