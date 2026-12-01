#include <QtGui/QApplication>
#include <QtGui/QClipboard>
#include <QtGui/QMainWindow>
#include <QtGui/QMenuBar>
#include <QtGui/QMenu>
#include <QtGui/QTextEdit>
#include <QtGui/QSplitter>
#include <QtCore/QTimer>
#include <QtGui/QX11Info>
#include <GL/glx.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

class Canvas : public QWidget {
public:
    Canvas() { setAttribute(Qt::WA_PaintOnScreen); setAttribute(Qt::WA_NoSystemBackground); }
    ~Canvas() { if(context) { glXMakeCurrent(QX11Info::display(),None,NULL); glXDestroyContext(QX11Info::display(),context); } }
    QPaintEngine *paintEngine() const { return NULL; }
    void paintEvent(QPaintEvent *) {
        Display *display=QX11Info::display();
        if(!context) { int attrs[]={GLX_RGBA,GLX_DEPTH_SIZE,16,None}; XVisualInfo *visual=glXChooseVisual(display,DefaultScreen(display),attrs); if(!visual)std::exit(4); context=glXCreateContext(display,visual,NULL,True); XFree(visual); }
        if(!context||!glXMakeCurrent(display,winId(),context))std::exit(5);
        glViewport(0,0,width(),height());
        glClearColor(0.1f, 0.6f, 0.3f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        unsigned char pixel[4] = {};
        glReadPixels(width()/2, height()/2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
        if(pixel[1] < 145 || pixel[1] > 160) {
            std::fprintf(stderr,"OpenGL readback failed: %u,%u,%u\n",pixel[0],pixel[1],pixel[2]);
            std::exit(2);
        }
        glFlush();
        if(!reported) { std::puts("PASS native GL clear/readback"); std::fflush(stdout); reported=true; }
    }
private:
    bool reported = false;
    GLXContext context = NULL;
};

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    QMainWindow window;
    window.setWindowTitle("Qt Cocoa Bridge Demo");
    QMenu *file=window.menuBar()->addMenu("&File");
    QAction *quit=file->addAction("&Quit"); quit->setShortcut(QKeySequence("Ctrl+Q"));
    QObject::connect(quit,SIGNAL(triggered()),&app,SLOT(quit()));
    QSplitter *split=new QSplitter;
    QTextEdit *text=new QTextEdit;
    text->setPlainText(QString::fromUtf8("Native menus, clipboard and composition\n中文 Ωβ"));
    split->addWidget(text);split->addWidget(new Canvas);window.setCentralWidget(split);
    const QString copied=QString::fromUtf8("Qt Cocoa clipboard: 中文 Ωβ");
    app.clipboard()->setText(copied);
    if(app.clipboard()->text()!=copied)return 3;
    std::puts("PASS original Qt Unicode clipboard roundtrip");std::fflush(stdout);
    window.resize(720,400);window.show();
    for(int i=1;i<argc;++i)if(!std::strcmp(argv[i],"--auto-exit"))QTimer::singleShot(1600,&app,SLOT(quit()));
    return app.exec();
}
