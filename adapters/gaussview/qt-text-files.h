/* SCUtil retains ownership of file position, line counters and line endings.
 * Change only the QString encoding at its text-line boundary.
 */
#include <QtCore/QTextCodec>
#include <dlfcn.h>

extern "C" qint64 gv_direct_scutil_write_line(void *file,const void *opaque)
{
    typedef qint64 (*Write)(void *,const char *,qint64);
    typedef int (*WriteEOL)(void *);
    static Write write=reinterpret_cast<Write>(dlsym(RTLD_DEFAULT,"_ZN11SCUtil_File5writeEPKcx"));
    static WriteEOL eol=reinterpret_cast<WriteEOL>(dlsym(RTLD_DEFAULT,"_ZN11SCUtil_File8writeEOLEv"));
    if(!write||!eol||!opaque)return -1;
    const QString &line=*static_cast<const QString *>(opaque);
    const QByteArray bytes=line.toUtf8();
    const qint64 written=write(file,bytes.constData(),bytes.size());
    if(written!=bytes.size())return written;
    return eol(file)?written+1:-1;
}

extern "C" void gv_direct_scutil_decode_text(void *opaque)
{
    if(!opaque)return;
    QString &line=*static_cast<QString *>(opaque);
    bool high=false;
    const ushort *characters=line.utf16();
    for(int i=0;i<line.size();++i) {
        if(characters[i]>255)return;
        if(characters[i]>127)high=true;
    }
    if(!high)return;
    const QByteArray bytes=line.toLatin1();
    QTextCodec::ConverterState state;
    const QString decoded=QTextCodec::codecForName("UTF-8")->toUnicode(bytes.constData(),bytes.size(),&state);
    if(!state.invalidChars&&!state.remainingChars)line=decoded;
}
