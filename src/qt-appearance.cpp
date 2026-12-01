/* Adapt the shipped Qt widgets and actions without replacing the application. */
#include "protocol.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QEvent>
#include <QtCore/QFile>
#include <QtCore/QHash>
#include <QtCore/QMimeData>
#include <QtCore/QPointer>
#include <QtCore/QThread>
#include <QtCore/QVector>
#include <QtGui/QAction>
#include <QtGui/QApplication>
#include <QtGui/QClipboard>
#include <QtGui/QDialog>
#include <QtGui/QFontDatabase>
#include <QtGui/QLineEdit>
#include <QtGui/QMenu>
#include <QtGui/QMenuBar>
#include <QtGui/QMouseEvent>
#include <QtGui/QPlainTextEdit>
#include <QtGui/QProxyStyle>
#include <QtGui/QStyleFactory>
#include <QtGui/QTextDocument>
#include <QtGui/QTextEdit>
#include <QtGui/QX11Info>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <atomic>
#include <new>

namespace {

const QEvent::Type refreshEvent = static_cast<QEvent::Type>(QEvent::User);
const QEvent::Type commandEvent = static_cast<QEvent::Type>(QEvent::User + 1);
const QEvent::Type resumeEvent = static_cast<QEvent::Type>(QEvent::User + 2);
std::atomic<unsigned> pendingMenuCommands{0};
std::atomic<unsigned> deferredMenuCommands{0};
bool (*mimeReading)() = nullptr;

class MenuCommand : public QEvent {
public:
    MenuCommand(uint32_t kind, uint32_t target) : QEvent(commandEvent), kind(kind), target(target) {}
    ~MenuCommand() override { if (accounted) --pendingMenuCommands; }
    const uint32_t kind, target;
    bool accounted = true;
};

struct MenuSnapshot {
    QVector<gv_direct_menu_item> items;
    QHash<QAction *, uint32_t> ids;
    QHash<uint32_t, QPointer<QAction> > actions;
};

QString menuTitle(const QString &label)
{
    QString title;
    for (int i = 0; i < label.size() && label.at(i) != QLatin1Char('\t'); ++i) {
        if (label.at(i) == QLatin1Char('&')) {
            if (i + 1 == label.size() || label.at(i + 1) != QLatin1Char('&'))
                continue;
            ++i;
        }
        title += label.at(i);
    }
    return title;
}

void setShortcut(gv_direct_menu_item &item, const QKeySequence &sequence)
{
    if (sequence.count() != 1)
        return;
    int shortcut = sequence[0];
    int key = shortcut & ~Qt::KeyboardModifierMask;
    if (key < 0x20 || key > 0x7e || !(shortcut & (Qt::ControlModifier | Qt::MetaModifier | Qt::AltModifier)))
        return;
    item.key = QChar(static_cast<ushort>(key)).toLower().unicode();
    if (shortcut & Qt::ControlModifier)
        item.modifiers |= GV_DIRECT_CONTROL;
    if (shortcut & Qt::MetaModifier)
        item.modifiers |= GV_DIRECT_COMMAND;
    if (shortcut & Qt::ShiftModifier)
        item.modifiers |= GV_DIRECT_SHIFT;
    if (shortcut & Qt::AltModifier)
        item.modifiers |= GV_DIRECT_OPTION;
}

class MenuSourceLifetime : public QObject {
    QPointer<QObject> receiver;
public:
    MenuSourceLifetime(QObject *source, QObject *target) : QObject(source), receiver(target) {}
    ~MenuSourceLifetime() override
    {
        // Hidden menu/editor owners need not send another widget event. Their
        // owned observer schedules withdrawal when the source is retired.
        if (receiver)
            QCoreApplication::postEvent(receiver, new QEvent(refreshEvent));
    }
};

class MenuBridge : public QObject {
public:
    MenuBridge(gv_direct_menu_publish publisher, const QString &sheet) : publish(publisher), dialogStyle(sheet)
    {
        qApp->installEventFilter(this);
        scheduleRefresh();
    }

public:
    void resumeCommands()
    {
        if ((deferredMenuCommands.load() || refreshDeferred.load()) && !resumePending.exchange(true))
            QCoreApplication::postEvent(this, new QEvent(resumeEvent));
    }

protected:
    bool eventFilter(QObject *object, QEvent *event) override
    {
        static const bool tracePointer = std::getenv("GVN_DIRECT_TRACE_INPUT") != nullptr;
        if (tracePointer) {
            if (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonRelease) {
                const QMouseEvent *mouse = static_cast<QMouseEvent *>(event);
                std::fprintf(stderr, "gv-direct: Qt pointer type=%d class=%s button=%d buttons=%d local=%d,%d root=%d,%d\n",
                    event->type(), object->metaObject()->className(), int(mouse->button()), int(mouse->buttons()),
                    mouse->x(), mouse->y(), mouse->globalX(), mouse->globalY());
            } else if (event->type() == QEvent::ContextMenu ||
                       ((event->type() == QEvent::Show || event->type() == QEvent::Hide) && qobject_cast<QMenu *>(object))) {
                std::fprintf(stderr, "gv-direct: Qt popup type=%d class=%s\n", event->type(), object->metaObject()->className());
            }
        }
        switch (event->type()) {
        case QEvent::ActionAdded:
        case QEvent::ActionRemoved:
        case QEvent::ActionChanged:
            if (qobject_cast<QMenu *>(object) || qobject_cast<QMenuBar *>(object))
                scheduleRefresh();
            break;
        case QEvent::Show:
        case QEvent::Hide:
            if (userInput && event->type() == QEvent::Show && !dialogStyle.isEmpty()) {
                QDialog *dialog = qobject_cast<QDialog *>(object);
                if (dialog && dialog->styleSheet().isEmpty())
                    dialog->setStyleSheet(dialogStyle);
            }
            if (object->isWidgetType() && (static_cast<QWidget *>(object)->isWindow() ||
                                           qobject_cast<QMenuBar *>(object)))
                scheduleRefresh();
            break;
        case QEvent::MouseButtonPress:
        case QEvent::KeyPress:
            userInput = true;
            break;
          case QEvent::FocusIn:
          case QEvent::FocusOut:
          case QEvent::KeyRelease:
          case QEvent::MouseButtonRelease:
          case QEvent::InputMethod:
              if (object->isWidgetType())
                  scheduleRefresh();
              break;
        default:
            break;
        }
        return false;
    }

    bool event(QEvent *event) override
    {
        if (event->type() == resumeEvent) {
            resumePending = false;
            if (!commandsBlocked()) {
                drainCommands();
                if (refreshDeferred.exchange(false))
                    scheduleRefresh();
            }
            return true;
        }
        if (event->type() == refreshEvent) {
            refreshPending = false;
            if (commandsBlocked()) { refreshDeferred = true; return true; }
            refresh();
            return true;
        }
        if (event->type() != commandEvent)
            return QObject::event(event);
        MenuCommand *command = static_cast<MenuCommand *>(event);
        if (commandsBlocked() || drainingCommands || deferredCount) {
            // Transfer the existing pending reservation to a fixed FIFO. A
            // nested clipboard wait must finish before a native Cut/Paste can
            // replace the MIME-data object that the wait is borrowing.
            const unsigned tail = (deferredHead + deferredCount) % GV_DIRECT_MENU_LIMIT;
            deferred[tail] = {command->kind, command->target};
            ++deferredCount; ++deferredMenuCommands; command->accounted = false;
            if (std::getenv("GVN_DIRECT_TRACE_INPUT"))
                std::fprintf(stderr,"gv-direct: defer menu kind=%u action=%u queued=%u\n",
                    command->kind,command->target,deferredCount);
            if (!commandsBlocked() && !drainingCommands)
                drainCommands();
            return true;
        }
        drainingCommands = true;
        processCommand(command->kind, command->target);
        drainingCommands = false;
        drainCommands();
        return true;
    }

private:
    bool commandsBlocked() const { return queryingClipboard || (mimeReading && mimeReading()); }

    void drainCommands()
    {
        if (drainingCommands)
            return;
        drainingCommands = true;
        unsigned budget = deferredCount;
        while (budget && deferredCount && !commandsBlocked()) {
            --budget;
            const DeferredCommand command = deferred[deferredHead];
            deferredHead = (deferredHead + 1) % GV_DIRECT_MENU_LIMIT;
            --deferredCount; --deferredMenuCommands;
            processCommand(command.kind, command.target);
            --pendingMenuCommands;
        }
        drainingCommands = false;
        if (deferredCount && !commandsBlocked())
            resumeCommands();
    }

    void processCommand(uint32_t kind, uint32_t target)
    {
        QPointer<QAction> action = current.actions.value(target);
        if(std::getenv("GVN_DIRECT_TRACE_INPUT"))
            std::fprintf(stderr,"gv-direct: Qt menu kind=%u action=%u title=%s enabled=%d modal=%d\n",
                kind,target,action ? action->text().toUtf8().constData():"<expired>",
                action&&action->isVisible()&&action->isEnabled(),QApplication::activeModalWidget()!=nullptr);
        if (!action)
            return;
        if(kind == GV_DIRECT_MENU_CLOSED) {
            if(QMenu *menu=menuFor(action))QMetaObject::invokeMethod(menu,"aboutToHide",Qt::DirectConnection);
        } else if(!action->isVisible() || !action->isEnabled() ||
                  (QApplication::activeModalWidget() && !isTextAction(action))) {
            return;
        } else if (kind == GV_DIRECT_MENU_PREPARE) {
            if (isTextAction(action))
                updateTextActions(true);
            if (!action)
                return;
            QPointer<QMenu> menu=menuFor(action);
            if (menu) {
                QMetaObject::invokeMethod(menu.data(), "aboutToShow", Qt::DirectConnection);
                if(menu)prepareEmptySubmenus(menu->actions());
            }
        } else if(kind == GV_DIRECT_MENU_HOVER) {
            action->hover();
        } else if(kind == GV_DIRECT_MENU_TRIGGER) {
            userInput = true;
            if (isTextAction(action))
                triggerTextAction(action);
            else
                action->trigger();
        }
        scheduleRefresh();
    }

      enum TextCommand { TextUndo, TextRedo, TextCut, TextCopy, TextPaste, TextDelete, TextSelectAll, TextCommandCount };

      bool isTextAction(QAction *action) const
      {
          return textMenu && (action == textRoot || action->parent() == textMenu);
      }

      QMenu *menuFor(QAction *action) const
      {
          return textMenu && action == textRoot ? textMenu.data() : action->menu();
      }

      void updateTextActions(bool clipboard)
      {
          if (!textWidget || !textMenu)
              return;
          const QPointer<QWidget> target = textWidget;
          const QPointer<QMenu> menu = textMenu;
          bool writable = false, selected = false, copyable = true, undo = false, redo = false, empty = true;
          if (QLineEdit *line = qobject_cast<QLineEdit *>(textWidget.data())) {
              writable = !line->isReadOnly(); selected = line->hasSelectedText();
              copyable = line->echoMode() == QLineEdit::Normal;
              undo = line->isUndoAvailable(); redo = line->isRedoAvailable(); empty = line->text().isEmpty();
          } else if (QTextEdit *text = qobject_cast<QTextEdit *>(textWidget.data())) {
              writable = !text->isReadOnly(); selected = text->textCursor().hasSelection();
              undo = text->document()->isUndoAvailable(); redo = text->document()->isRedoAvailable();
              empty = text->document()->isEmpty();
          } else if (QPlainTextEdit *text = qobject_cast<QPlainTextEdit *>(textWidget.data())) {
              writable = !text->isReadOnly(); selected = text->textCursor().hasSelection();
              undo = text->document()->isUndoAvailable(); redo = text->document()->isRedoAvailable();
              empty = text->document()->isEmpty();
          }
          if (clipboard) {
              queryingClipboard = true;
              // Resolve native clipboard data only when the user opens Edit.
              // Typing and selection changes must not wait for an external provider.
              if (qobject_cast<QLineEdit *>(textWidget.data())) {
                  const QMimeData *mime = QApplication::clipboard()->mimeData();
                  textCanPaste = mime && mime->hasText();
              } else if (QTextEdit *text = qobject_cast<QTextEdit *>(textWidget.data())) {
                  textCanPaste = text->canPaste();
              } else if (QPlainTextEdit *text = qobject_cast<QPlainTextEdit *>(textWidget.data())) {
                  textCanPaste = text->canPaste();
              }
              queryingClipboard = false;
              resumeCommands();
          }
          if (!textWidget || !textMenu || textWidget != target || textMenu != menu)
              return;
          const bool enabled[TextCommandCount] = {
              writable && undo, writable && redo, writable && selected && copyable,
              selected && copyable, writable && textCanPaste, writable && selected, !empty
          };
          for (unsigned i = 0; i < TextCommandCount; ++i)
              textActions[i]->setEnabled(textWidget->isEnabled() && enabled[i]);
      }

      void refreshTextMenu()
      {
          QWidget *focus = QApplication::focusWidget();
          if (!qobject_cast<QLineEdit *>(focus) && !qobject_cast<QTextEdit *>(focus) &&
              !qobject_cast<QPlainTextEdit *>(focus))
              focus = nullptr;
          if (focus != textWidget) {
              delete textLifetime.data();
              delete textMenu.data();
              textWidget = focus;
              textCanPaste = true;
              if (focus) {
                  textLifetime = new MenuSourceLifetime(focus, this);
                  textMenu = new QMenu(focus);
                  const char *labels[TextCommandCount] = {
                      "&Undo", "&Redo", "Cu&t", "&Copy", "&Paste", "Delete", "Select All"
                  };
                  const QKeySequence shortcuts[TextCommandCount] = {
                      QKeySequence::Undo, QKeySequence::Redo, QKeySequence::Cut, QKeySequence::Copy,
                      QKeySequence::Paste, QKeySequence(), QKeySequence::SelectAll
                  };
                  for (unsigned i = 0; i < TextCommandCount; ++i) {
                      if (i == TextCut || i == TextSelectAll)
                          textMenu->addSeparator();
                      textActions[i] = textMenu->addAction(QApplication::translate("QLineEdit", labels[i]));
                      textActions[i]->setShortcut(shortcuts[i]);
                  }
              }
          }
          textRoot = nullptr;
          if (bar && textMenu) {
              for (QAction *root : bar->actions()) {
                  if (!root->menu())
                      continue;
                  bool cut = false, copy = false;
                  for (QAction *action : root->menu()->actions()) {
                      cut |= action->shortcut() == QKeySequence(QKeySequence::Cut);
                      copy |= action->shortcut() == QKeySequence(QKeySequence::Copy);
                  }
                  if (cut && copy) { textRoot = root; break; }
              }
          }
          updateTextActions(false);
      }

      void triggerTextAction(QAction *action)
      {
          // A command from a retired editor must never target its replacement.
          if (!textWidget || textWidget != QApplication::focusWidget())
              return;
          for (unsigned i = 0; i < TextCommandCount; ++i) {
              if (textActions[i] != action)
                  continue;
              if (i == TextCut || i == TextCopy)
                  textCanPaste = true;
              const char *methods[TextCommandCount] = {"undo", "redo", "cut", "copy", "paste", nullptr, "selectAll"};
              if (methods[i]) {
                  QMetaObject::invokeMethod(textWidget.data(), methods[i], Qt::DirectConnection);
              } else if (QLineEdit *line = qobject_cast<QLineEdit *>(textWidget.data())) {
                  line->del();
              } else if (QTextEdit *text = qobject_cast<QTextEdit *>(textWidget.data())) {
                  text->textCursor().removeSelectedText();
              } else if (QPlainTextEdit *text = qobject_cast<QPlainTextEdit *>(textWidget.data())) {
                  text->textCursor().removeSelectedText();
              }
              return;
          }
      }

    void scheduleRefresh()
    {
        if (!refreshPending) {
            refreshPending = true;
            QCoreApplication::postEvent(this, new QEvent(refreshEvent));
        }
    }

    bool collect(MenuSnapshot &next, const QList<QAction *> &actions, uint32_t parent, unsigned depth, bool modal)
    {
        if (depth > GV_DIRECT_MENU_DEPTH)
            return false;
        for (QAction *action : actions) {
            if (!action->isVisible())
                continue;
            if (next.items.size() == GV_DIRECT_MENU_LIMIT)
                return false;
            gv_direct_menu_item item = {};
            uint32_t id = next.ids.value(action);
            if (!id) {
                id = current.ids.value(action);
                if (!id || current.actions.value(id).data() != action)
                    id = ++lastAction;
                next.ids.insert(action, id);
                next.actions.insert(id, QPointer<QAction>(action));
            }
            item.action = id;
            item.parent = parent;
              QMenu *menu = menuFor(action);
            if (menu)
                item.flags |= GV_DIRECT_MENU_SUBMENU;
            if (action->isSeparator())
                item.flags |= GV_DIRECT_MENU_SEPARATOR;
              if (action->isEnabled() && (!modal || isTextAction(action)))
                item.flags |= GV_DIRECT_MENU_ENABLED;
            if (action->isCheckable() && action->isChecked())
                item.flags |= GV_DIRECT_MENU_CHECKED;
            QByteArray title = menuTitle(action->text()).toUtf8();
            int length = qMin(title.size(), int(sizeof(item.title) - 1));
            while (length < title.size() && (static_cast<unsigned char>(title.at(length)) & 0xc0) == 0x80)
                --length;
            std::memcpy(item.title, title.constData(), length);
            setShortcut(item, action->shortcut());
            next.items.append(item);
            if (menu && !collect(next, menu->actions(), next.items.size(), depth + 1, modal))
                return false;
        }
        return true;
    }

    void prepareEmptySubmenus(const QList<QAction *> &actions, unsigned depth = 0)
    {
        if (depth == GV_DIRECT_MENU_DEPTH)
            return;
        // A lazy menu callback may delete itself or sibling actions. Snapshot
        // guarded references before invoking any application-owned callback.
        QList<QPointer<QAction> > pending;
        for(QAction *action:actions)pending.append(QPointer<QAction>(action));
        for (const QPointer<QAction> &action : pending) {
            if(!action)continue;
            QPointer<QMenu> menu=action->menu();
            if (menu) {
                if (menu->isEmpty())
                    QMetaObject::invokeMethod(menu.data(), "aboutToShow", Qt::DirectConnection);
                if(menu)prepareEmptySubmenus(menu->actions(), depth + 1);
            }
        }
    }

    void refresh()
    {
        if (!bar) {
            for (QWidget *widget : QApplication::allWidgets()) {
                QMenuBar *candidate = qobject_cast<QMenuBar *>(widget);
                if (candidate && !candidate->actions().isEmpty() && candidate->isVisible()) {
                    bar = candidate;
                      new MenuSourceLifetime(candidate, this);
                    break;
                }
            }
        }
          refreshTextMenu();
          MenuSnapshot next;
        if (bar && !collect(next, bar->actions(), 0, 0, QApplication::activeModalWidget())) {
            // A menu tree that exceeds the native contract remains usable in
            // Qt. Withdraw the old snapshot instead of displaying stale actions.
            if (!current.items.isEmpty() && publish(nullptr, 0))
                current = MenuSnapshot();
            if (!bar->isVisible())
                bar->show();
            return;
        }
        bool same = next.items.size() == current.items.size() &&
            (next.items.isEmpty() || std::memcmp(next.items.constData(), current.items.constData(),
                        next.items.size() * sizeof(gv_direct_menu_item)) == 0);
        if (!same && !publish(next.items.constData(), next.items.size())) {
            if (bar && !bar->isVisible())
                bar->show();
            return;
        }
        current = next;
        if (bar && !next.items.isEmpty() && bar->isVisible())
            bar->hide();
    }

    const gv_direct_menu_publish publish;
    const QString dialogStyle;
    QPointer<QMenuBar> bar;
      QPointer<QWidget> textWidget;
      QPointer<QMenu> textMenu;
      QPointer<QAction> textRoot;
      QPointer<MenuSourceLifetime> textLifetime;
      QPointer<QAction> textActions[TextCommandCount];
      bool textCanPaste = true;
      struct DeferredCommand { uint32_t kind, target; };
      DeferredCommand deferred[GV_DIRECT_MENU_LIMIT] = {};
      unsigned deferredHead = 0, deferredCount = 0;
      std::atomic<bool> resumePending{false}, refreshDeferred{false};
      bool queryingClipboard = false, drainingCommands = false;
    MenuSnapshot current;
    uint32_t lastAction = 0;
    bool refreshPending = false;
    bool userInput = false;
};

MenuBridge *bridge;

int receiveMenuEvent(uint32_t type, uint32_t action)
{
    unsigned previous=pendingMenuCommands.fetch_add(1);
    if(previous>=GV_DIRECT_MENU_LIMIT){--pendingMenuCommands;return 0;}
    MenuCommand *command=new(std::nothrow) MenuCommand(type,action);
    if(!command){--pendingMenuCommands;return 0;}
    QCoreApplication::postEvent(bridge,command);return 1;
}

class DirectStyle : public QProxyStyle {
public:
    explicit DirectStyle(QStyle *base) : QProxyStyle(base) {}
    int styleHint(StyleHint hint, const QStyleOption *option = nullptr,
                  const QWidget *widget = nullptr, QStyleHintReturn *result = nullptr) const override
    {
        if (hint == SH_Menu_SubMenuPopupDelay)
            return 100;
        return QProxyStyle::styleHint(hint, option, widget, result);
    }
};

QString installStyle()
{
    const QByteArray fallbackFont = qgetenv("GVN_DIRECT_FALLBACK_FONT");
    if (!fallbackFont.isEmpty()) {
        const int font = QFontDatabase::addApplicationFont(QString::fromUtf8(fallbackFont));
        if (font < 0)
            std::fprintf(stderr, "gv-direct: fallback font registration failed: %s\n", fallbackFont.constData());
        else
            std::fputs("gv-direct: application fallback font ready\n", stderr);
    }
    // Qt 4's polling clipboard wait omits INCR PropertyNotify acknowledgements
    // during exit. Its supplied event-loop path handles complete SAVE_TARGETS.
    QApplication::clipboard()->setProperty("useEventLoopWhenWaiting",true);
    if (QStyle *style = QStyleFactory::create(QLatin1String("Cleanlooks")))
        QApplication::setStyle(new DirectStyle(style));
    QApplication::setEffectEnabled(Qt::UI_AnimateMenu, false);
    QApplication::setEffectEnabled(Qt::UI_FadeMenu, false);
    QPalette palette = QApplication::palette();
    palette.setColor(QPalette::Window, QColor(246, 248, 251));
    palette.setColor(QPalette::WindowText, QColor(38, 50, 65));
    palette.setColor(QPalette::Base, Qt::white);
    palette.setColor(QPalette::AlternateBase, QColor(241, 245, 250));
    palette.setColor(QPalette::Text, QColor(38, 50, 65));
    palette.setColor(QPalette::Button, QColor(236, 242, 249));
    palette.setColor(QPalette::ButtonText, QColor(38, 50, 65));
    palette.setColor(QPalette::Highlight, QColor(50, 104, 186));
    palette.setColor(QPalette::HighlightedText, Qt::white);
    palette.setColor(QPalette::Disabled, QPalette::Text, QColor(113, 126, 143));
    palette.setColor(QPalette::Disabled, QPalette::ButtonText, QColor(113, 126, 143));
    QApplication::setPalette(palette);
    QFile styleSheet(QString::fromUtf8(qgetenv("GVN_DIRECT_STYLE")));
    if (styleSheet.open(QIODevice::ReadOnly)) {
        std::fputs("gv-direct: modern Qt palette and dialog style ready\n", stderr);
        return QString::fromUtf8(styleSheet.readAll());
    }
    return QString();
}

} // namespace

extern "C" void gv_direct_configure_mime_reading(bool (*reading)())
{
    mimeReading = reading;
}

extern "C" void gv_direct_qt_mime_idle()
{
    if (bridge)
        bridge->resumeCommands();
}

#ifdef QT_COCOA_GAUSSVIEW_ADAPTER
#include "qt-text-files.h"
#endif

// Keep Xlib event-name macros after the Qt widget implementation above.
#include <X11/Xlib.h>
extern "C" bool gv_direct_prepare_qt_clipboard(bool (*refresh)(Display *),bool (*takeClear)(Display *,XEvent *))
{
    if(!qApp||QThread::currentThread()!=qApp->thread())return false;
    Display *display=QX11Info::display();
    if(!display||!refresh(display))return false;
    // Only deliver real pending ownership-clear events. Their normal Qt handler
    // invalidates the cache and emits its normal signals before mimeData reads.
    XEvent event;
    for(unsigned count=0;count<256;++count) {
        if(!takeClear(display,&event))return true;
        qApp->x11ProcessEvent(&event);
    }
    return false;
}

extern "C" void gv_direct_paste_qt_line(void *control,int mode,void (*paste)(void *,int),const void **pending)
{
    // Qt4 removes selected text even when its clipboard read fails. Resolve the
    // text first, then let its original paste retain undo/validation behavior.
    QString text=QApplication::clipboard()->text(static_cast<QClipboard::Mode>(mode));
    if(text.isNull())return;
    QMimeData snapshot;snapshot.setText(text);
    const void *previous=*pending;*pending=&snapshot;
    paste(control,mode);
    *pending=previous;
}

extern "C" gv_direct_menu_input gv_direct_install_appearance(gv_direct_menu_publish publish)
{
    if (!qApp)
        return nullptr;
    if (!bridge) {
        if (!publish)
            return nullptr;
        // The display event reader can post to this object until Qt exits.
        bridge = new MenuBridge(publish, installStyle());
    }
    return receiveMenuEvent;
}
