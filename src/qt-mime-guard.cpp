/* Keep native ownership refresh outside an active Qt MIME-data operation.
 * Use C++ return types so QStringList/QVariant keep their real guest ABI.
 * No Qt objects or library dependencies are created when this file loads. */
#include <QtCore/QStringList>
#include <QtCore/QVariant>
#include <cstdio>
#include <cstdlib>
#include <atomic>
#include <dlfcn.h>
#include <pthread.h>

extern "C" void gv_direct_unimplemented(const char *);

namespace {
thread_local unsigned readDepth;
pthread_once_t initialized = PTHREAD_ONCE_INIT;
QStringList (*originalFormats)(const void *);
bool (*originalHasFormat)(const void *, const QString &);
QVariant (*originalRetrieve)(const void *, const QString &, QVariant::Type);
std::atomic<void (*)()> idleCallback{nullptr};

void initialize()
{
    originalFormats = reinterpret_cast<decltype(originalFormats)>(dlsym(RTLD_NEXT, "_ZNK17QInternalMimeData7formatsEv"));
    originalHasFormat = reinterpret_cast<decltype(originalHasFormat)>(dlsym(RTLD_NEXT, "_ZNK17QInternalMimeData9hasFormatERK7QString"));
    originalRetrieve = reinterpret_cast<decltype(originalRetrieve)>(dlsym(RTLD_NEXT, "_ZNK17QInternalMimeData12retrieveDataERK7QStringN8QVariant4TypeE"));
    if (!originalFormats || !originalHasFormat || !originalRetrieve)
        gv_direct_unimplemented("Qt MIME operation lifetime");
}

struct ReadGuard {
    ReadGuard() { pthread_once(&initialized, initialize); ++readDepth; }
    ~ReadGuard()
    {
        if (!--readDepth)
            if (auto callback = idleCallback.load(std::memory_order_acquire))
                callback();
    }
};
}

extern "C" bool gv_direct_qt_mime_reading() { return readDepth != 0; }
extern "C" void gv_direct_qt_mime_set_idle(void (*callback)())
{
    idleCallback.store(callback, std::memory_order_release);
}

QStringList mimeFormats(const void *) __asm__("_ZNK17QInternalMimeData7formatsEv");
QStringList mimeFormats(const void *data)
{
    ReadGuard guard;
    if (std::getenv("GVN_DIRECT_TRACE_INPUT"))
        std::fprintf(stderr,"gv-direct: MIME formats data=%p depth=%u\n",data,readDepth);
    return originalFormats(data);
}

bool mimeHasFormat(const void *, const QString &) __asm__("_ZNK17QInternalMimeData9hasFormatERK7QString");
bool mimeHasFormat(const void *data, const QString &format)
{
    ReadGuard guard;
    return originalHasFormat(data, format);
}

QVariant mimeRetrieve(const void *, const QString &, QVariant::Type)
    __asm__("_ZNK17QInternalMimeData12retrieveDataERK7QStringN8QVariant4TypeE");
QVariant mimeRetrieve(const void *data, const QString &format, QVariant::Type type)
{
    ReadGuard guard;
    return originalRetrieve(data, format, type);
}
