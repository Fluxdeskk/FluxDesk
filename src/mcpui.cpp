#include "mcptools.h"
#include "home.h"
#include "tabwindow.h"
#include "viewingsession.h"
#include <QAbstractItemView>
#include <QAbstractSlider>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QGroupBox>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTabBar>
#include <QTabWidget>
#include <QTableView>
#include <QTextDocumentFragment>
#include <QTextEdit>
#include <QTimer>
#include <QTreeView>
#include <QWidgetAction>

// FluxDesk's windows for agents: what a person sees, as lines of text with
// refs, and the clicks and keys a person would use. Elements keep their ref
// for as long as they exist. Actions run from the event loop, so that a dialog
// one of them opens waits for its answer without holding up the agent.
namespace flux {
namespace {
QString clean(QString value) {
    if (Qt::mightBeRichText(value)) value=QTextDocumentFragment::fromHtml(value).toPlainText();
    // Mnemonics: && is an ampersand, a single & marks a shortcut letter.
    value.replace("&&",QStringLiteral("\x01"));value.remove('&');value.replace(QStringLiteral("\x01"),"&");
    return value.simplified();
}
QString shorten(const QString &value,int most) {return value.size()>most?value.left(most-1)+"…":value;}
QString quoted(const QString &value) {return "\""+value+"\"";}
QString nameOf(QWidget *w) {
    QString name;
    if (auto *button=qobject_cast<QAbstractButton *>(w)) name=clean(button->text());
    if (name.isEmpty()) name=clean(w->accessibleName());
    if (name.isEmpty()) name=clean(w->toolTip().section('\n',0,0));
    if (name.isEmpty()) if (auto *edit=qobject_cast<QLineEdit *>(w)) name=clean(edit->placeholderText());
    return shorten(name,120);
}
void closePopups() {
    for (int i=0;i<10;++i) {
        auto *popup=QApplication::activePopupWidget();
        if (!popup) return;
        popup->close();
    }
}
Qt::KeyboardModifiers modifierFlags(const QList<int> &codes) {
    Qt::KeyboardModifiers flags;
    for (int code:codes) {
        if (code==Qt::Key_Shift) flags|=Qt::ShiftModifier;
        else if (code==Qt::Key_Control) flags|=Qt::ControlModifier;
        else if (code==Qt::Key_Alt) flags|=Qt::AltModifier;
        else if (code==Qt::Key_Meta) flags|=Qt::MetaModifier;
    }
    return flags;
}
bool isModifier(int code) {return code==Qt::Key_Shift || code==Qt::Key_Control || code==Qt::Key_Alt || code==Qt::Key_Meta;}
}

int McpTools::keyCode(QString name) {
    name=name.trimmed().toLower();
    static const QHash<QString,int> names{
        {"ctrl",Qt::Key_Control},{"control",Qt::Key_Control},{"shift",Qt::Key_Shift},{"alt",Qt::Key_Alt},{"option",Qt::Key_Alt},
        {"opt",Qt::Key_Alt},{"cmd",Qt::Key_Meta},{"command",Qt::Key_Meta},{"meta",Qt::Key_Meta},{"win",Qt::Key_Meta},
        {"windows",Qt::Key_Meta},{"super",Qt::Key_Meta},{"enter",Qt::Key_Return},{"return",Qt::Key_Return},{"esc",Qt::Key_Escape},
        {"escape",Qt::Key_Escape},{"tab",Qt::Key_Tab},{"space",Qt::Key_Space},{"spacebar",Qt::Key_Space},{"backspace",Qt::Key_Backspace},
        {"delete",Qt::Key_Delete},{"del",Qt::Key_Delete},{"insert",Qt::Key_Insert},{"ins",Qt::Key_Insert},{"home",Qt::Key_Home},
        {"end",Qt::Key_End},{"pageup",Qt::Key_PageUp},{"pgup",Qt::Key_PageUp},{"pagedown",Qt::Key_PageDown},{"pgdn",Qt::Key_PageDown},
        {"up",Qt::Key_Up},{"down",Qt::Key_Down},{"left",Qt::Key_Left},{"right",Qt::Key_Right},{"arrowup",Qt::Key_Up},
        {"arrowdown",Qt::Key_Down},{"arrowleft",Qt::Key_Left},{"arrowright",Qt::Key_Right},{"capslock",Qt::Key_CapsLock},
        {"numlock",Qt::Key_NumLock},{"scrolllock",Qt::Key_ScrollLock},{"printscreen",Qt::Key_Print},{"print",Qt::Key_Print},
        {"prtsc",Qt::Key_Print},{"pause",Qt::Key_Pause},{"menu",Qt::Key_Menu},{"apps",Qt::Key_Menu},{"minus",Qt::Key_Minus},
        {"plus",Qt::Key_Plus},{"equal",Qt::Key_Equal},{"equals",Qt::Key_Equal},{"comma",Qt::Key_Comma},{"period",Qt::Key_Period},
        {"dot",Qt::Key_Period},{"slash",Qt::Key_Slash},{"backslash",Qt::Key_Backslash},{"semicolon",Qt::Key_Semicolon},
        {"quote",Qt::Key_Apostrophe},{"apostrophe",Qt::Key_Apostrophe},{"backquote",Qt::Key_QuoteLeft},{"grave",Qt::Key_QuoteLeft},
        {"backtick",Qt::Key_QuoteLeft},{"bracketleft",Qt::Key_BracketLeft},{"bracketright",Qt::Key_BracketRight},
        {"volumeup",Qt::Key_VolumeUp},{"volumedown",Qt::Key_VolumeDown},{"volumemute",Qt::Key_VolumeMute},
        {"playpause",Qt::Key_MediaTogglePlayPause}};
    if (const auto found=names.constFind(name);found!=names.cend()) return *found;
    if (name.size()>=2 && name[0]=='f') {
        bool ok=false;
        const int number=name.mid(1).toInt(&ok);
        if (ok && number>=1 && number<=24) return Qt::Key_F1+number-1;
    }
    if (name.size()!=1) return -1;
    const char16_t c=name[0].unicode();
    if (c>='a' && c<='z') return Qt::Key_A+(c-'a');
    if (c>='0' && c<='9') return Qt::Key_0+(c-'0');
    static const QHash<char16_t,int> symbols{{'-',Qt::Key_Minus},{'=',Qt::Key_Equal},{',',Qt::Key_Comma},{'.',Qt::Key_Period},
        {'/',Qt::Key_Slash},{'\\',Qt::Key_Backslash},{';',Qt::Key_Semicolon},{'\'',Qt::Key_Apostrophe},{'`',Qt::Key_QuoteLeft},
        {'[',Qt::Key_BracketLeft},{']',Qt::Key_BracketRight},{'+',Qt::Key_Plus}};
    return symbols.value(c,-1);
}
QList<int> McpTools::combination(const QString &value,QString *unknown) {
    auto rest=value.trimmed();
    QStringList parts;
    // "+" and a trailing "++" name the plus key, as in ctrl++.
    if (rest=="+") parts<<"plus";
    else {
        if (rest.endsWith("++")) {rest.chop(2);rest+="+plus";}
        parts=rest.split('+',Qt::SkipEmptyParts);
    }
    QList<int> codes;
    for (const auto &part:parts) {
        const int code=keyCode(part);
        if (code<0) {if (unknown) *unknown=part;return {};}
        if (!codes.contains(code)) codes<<code;
    }
    if (codes.isEmpty() && unknown) *unknown=value;
    return codes;
}

QString McpTools::ref(QObject *object) {
    auto found=ids.constFind(object);
    if (found==ids.cend()) {
        const int id=nextId++;
        found=ids.insert(object,id);
        objects.insert(id,object);
        connect(object,&QObject::destroyed,this,[this,object,id]{ids.remove(object);objects.remove(id);});
    }
    return "e"+QString::number(*found);
}
QObject *McpTools::resolve(const QString &value,int *row) const {
    auto text=value.trimmed();
    if (text.startsWith('[') && text.endsWith(']')) text=text.mid(1,text.size()-2);
    if (!text.startsWith('e')) return nullptr;
    const auto parts=text.mid(1).split('.');
    bool ok=false;
    const int id=parts.value(0).toInt(&ok);
    if (!ok) return nullptr;
    if (row) *row=parts.size()>1?parts[1].toInt(&ok):-1;
    if (parts.size()>1 && !ok) return nullptr;
    return objects.value(id).data();
}

QList<QWidget *> McpTools::windows(const QString &filter) const {
    QList<QWidget *> popups,dialogs,main,sessions,others;
    for (auto *w:QApplication::topLevelWidgets()) {
        if (!w->isVisible() && !(w==home && filter=="main")) continue;
        const QByteArray type=w->metaObject()->className();
        if (w->windowType()==Qt::ToolTip || w->windowType()==Qt::Desktop || type=="QTipLabel" ||
            type=="QComboBoxPrivateContainer" || type=="QRubberBand" || type.startsWith("QShaped")) continue;
        if (qobject_cast<QMenu *>(w)) popups<<w;
        else if (w==home) main<<w;
        else if (qobject_cast<Viewer *>(w) || qobject_cast<TabWindow *>(w)) sessions<<w;
        else if (qobject_cast<QDialog *>(w)) dialogs<<w;
        else others<<w;
    }
    const auto all=popups+dialogs+main+sessions+others;
    if (filter.isEmpty()) return all;
    if (filter=="main") return {home};
    if (filter=="front" || filter=="active") {
        if (auto *popup=QApplication::activePopupWidget()) return {popup};
        if (auto *active=QApplication::activeWindow()) return {active};
        return all.mid(0,1);
    }
    if (auto *object=resolve(filter)) if (auto *w=qobject_cast<QWidget *>(object)) return {w->window()};
    QList<QWidget *> matching;
    for (auto *w:all) if (w->windowTitle().contains(filter,Qt::CaseInsensitive)) matching<<w;
    return matching;
}
QString McpTools::windowLine(QWidget *w) {
    QString kind="Window";
    if (w==home) kind="Main window";
    else if (qobject_cast<Viewer *>(w)) kind="Session window";
    else if (qobject_cast<TabWindow *>(w)) kind="Window with sessions in tabs";
    else if (qobject_cast<QMenu *>(w)) kind="Open menu";
    else if (qobject_cast<QMessageBox *>(w)) kind="Question";
    else if (qobject_cast<QDialog *>(w)) kind="Dialog";
    auto line=QString("## %1 [%2]").arg(kind,ref(w));
    if (const auto title=clean(w->windowTitle());!title.isEmpty() && !qobject_cast<QMenu *>(w)) line+=" "+quoted(title);
    if (w==home) line+=" · page "+QStringList{"Connect","Share","Settings","Session","Library"}.value(home->pages->currentIndex());
    if (!w->isVisible()) line+=" (hidden)";
    if (w->isModal()) line+=" (modal)";
    if (w->isActiveWindow()) line+=" (in front)";
    if (w->isMinimized()) line+=" (minimized)";
    if (w->isFullScreen()) line+=" (full screen)";
    return line;
}
void McpTools::describeMenu(QMenu *menu,QStringList &lines,int depth) {
    const QString pad(depth*2,' ');
    for (auto *item:menu->actions()) {
        if (!item->isVisible()) continue;
        if (item->isSeparator()) {
            if (!item->text().isEmpty()) lines<<pad+"— "+clean(item->text())+" —";
            continue;
        }
        if (auto *custom=qobject_cast<QWidgetAction *>(item)) {
            if (auto *widget=custom->defaultWidget()) walk(widget,lines,depth);
            continue;
        }
        const auto parts=item->text().split('\t');
        const auto name=clean(parts.value(0));
        auto line=pad+QString("[%1] %2").arg(ref(item),quoted(name));
        if (item->isCheckable()) line+=item->isChecked()?" = on":" = off";
        if (item->menu()) line+=" (submenu)";
        if (!item->isEnabled()) line+=" (disabled)";
        if (parts.size()>1 && !parts[1].trimmed().isEmpty()) line+=" · "+clean(parts[1]);
        if (const auto tip=clean(item->toolTip());!tip.isEmpty() && tip!=name) line+=" — "+shorten(tip,160);
        lines<<line;
    }
}
void McpTools::describeItems(QAbstractItemView *view,const QString &head,QStringList &lines,int depth) {
    const QString pad(depth*2,' ');
    auto *model=view->model();
    if (!model) return;
    const auto root=view->rootIndex();
    const int rows=model->rowCount(root),columns=model->columnCount(root);
    auto *table=qobject_cast<QTableView *>(view);
    auto *tree=qobject_cast<QTreeView *>(view);
    auto *list=qobject_cast<QListView *>(view);
    auto columnHidden=[&](int c){return (table && table->isColumnHidden(c)) || (tree && tree->isColumnHidden(c));};
    QStringList headers;
    if ((table || tree) && columns>1) for (int c=0;c<columns;++c) if (!columnHidden(c))
        headers<<clean(model->headerData(c,Qt::Horizontal).toString());
    lines<<pad+head+QString(" (%1 row%2)").arg(rows).arg(rows==1?"":"s")+(headers.isEmpty()?QString():": "+headers.join(" | "));
    const int shown=qMin(rows,60);
    for (int r=0;r<shown;++r) {
        if ((table && table->isRowHidden(r)) || (tree && tree->isRowHidden(r,root)) || (list && list->isRowHidden(r))) continue;
        QStringList cells;
        for (int c=0;c<columns;++c) {
            if (columnHidden(c)) continue;
            const auto index=model->index(r,c,root);
            auto cell=clean(index.data(Qt::DisplayRole).toString());
            if (const auto check=index.data(Qt::CheckStateRole);check.isValid()) cell=(check.toInt()==Qt::Checked?"[x] ":"[ ] ")+cell;
            cells<<cell;
        }
        const auto first=model->index(r,0,root);
        auto line=pad+QString("  [%1.%2] %3").arg(ref(view)).arg(r).arg(shorten(cells.join(" | "),240));
        if (view->selectionModel() && view->selectionModel()->isSelected(first)) line+=" (selected)";
        if (!(model->flags(first)&Qt::ItemIsEnabled)) line+=" (disabled)";
        lines<<line;
    }
    if (rows>shown) lines<<pad+QString("  … %1 more rows").arg(rows-shown);
}
void McpTools::walk(QWidget *w,QStringList &lines,int depth) {
    if (!w->isVisible()) return;
    const QString pad(depth*2,' ');
    if (qobject_cast<QScrollBar *>(w)) return;
    const auto name=nameOf(w);
    const auto disabled=w->isEnabled()?QString():QString(" (disabled)");
    if (w->objectName()=="desktop") {
        QString where;
        for (auto *s:home->sessions) for (int i=0;i<s->views.size();++i) if (s->views[i]==w->parentWidget())
            where=QString("session %1, display %2, %3 × %4").arg(s->number).arg(i+1).arg(s->config.screens.value(i).pixels.width())
                      .arg(s->config.screens.value(i).pixels.height());
        lines<<pad+QString("[%1] remote display (%2). Use screenshot, mouse, type_text and press_keys for it.").arg(ref(w),where);
        return;
    }
    if (w->objectName()=="performance") {
        if (!w->accessibleDescription().isEmpty()) lines<<pad+"Stream statistics: "+shorten(clean(w->accessibleDescription()),400);
        return;
    }
    if (auto *button=qobject_cast<QAbstractButton *>(w)) {
        QString role="button";
        if (qobject_cast<QCheckBox *>(w)) role=QByteArray(w->metaObject()->className()).endsWith("Switch")?"switch":"checkbox";
        else if (qobject_cast<QRadioButton *>(w)) role="radio";
        else if (button->isCheckable()) role="toggle";
        auto title=name;
        QStringList detail;
        for (auto *label:button->findChildren<QLabel *>()) if (label->isVisible()) {
            const auto words=clean(label->text());
            if (!words.isEmpty() && !title.contains(words)) detail<<words;
        }
        if (title.isEmpty() && !detail.isEmpty()) title=detail.takeFirst();
        if (const auto about=clean(button->accessibleDescription());detail.isEmpty() && !about.isEmpty() && !title.contains(about)) detail<<about;
        if (const auto status=button->property("statusText").toString();!status.isEmpty()) detail<<status;
        auto line=pad+QString("[%1] %2 %3").arg(ref(w),role,quoted(title));
        if (button->isCheckable()) line+=button->isChecked()?" = on":" = off";
        if (auto *push=qobject_cast<QPushButton *>(w);push && push->menu()) line+=" (opens a menu)";
        line+=disabled;
        if (!detail.isEmpty()) line+=" — "+shorten(detail.join(" · "),180);
        lines<<line;
        return;
    }
    if (auto *edit=qobject_cast<QLineEdit *>(w)) {
        const auto value=edit->echoMode()==QLineEdit::Normal?quoted(edit->text()):
            edit->text().isEmpty()?QString("empty"):QString("hidden, %1 characters").arg(edit->text().size());
        auto line=pad+QString("[%1] text field %2 = %3").arg(ref(w),quoted(name),value);
        if (edit->isReadOnly()) line+=" (read-only)";
        if (!edit->placeholderText().isEmpty() && edit->text().isEmpty() && edit->placeholderText()!=name) line+=" — hint "+quoted(clean(edit->placeholderText()));
        lines<<line+disabled;
        return;
    }
    if (auto *combo=qobject_cast<QComboBox *>(w)) {
        QStringList options;
        for (int i=0;i<combo->count() && options.size()<40;++i)
            if (combo->itemData(i,Qt::AccessibleDescriptionRole).toString()!="separator") options<<clean(combo->itemText(i));
        lines<<pad+QString("[%1] dropdown %2 = %3 · options: %4").arg(ref(w),quoted(name),quoted(clean(combo->currentText())),
                                                                    options.join(" | "))+disabled;
        return;
    }
    if (auto *spin=qobject_cast<QAbstractSpinBox *>(w)) {
        QString range;
        if (auto *whole=qobject_cast<QSpinBox *>(w)) range=QString(" (%1 to %2)").arg(whole->minimum()).arg(whole->maximum());
        else if (auto *real=qobject_cast<QDoubleSpinBox *>(w)) range=QString(" (%1 to %2)").arg(real->minimum()).arg(real->maximum());
        lines<<pad+QString("[%1] number %2 = %3%4").arg(ref(w),quoted(name),spin->text(),range)+disabled;
        return;
    }
    if (auto *slider=qobject_cast<QAbstractSlider *>(w)) {
        lines<<pad+QString("[%1] slider %2 = %3 (%4 to %5)").arg(ref(w),quoted(name)).arg(slider->value()).arg(slider->minimum())
                   .arg(slider->maximum())+disabled;
        return;
    }
    if (auto *edit=qobject_cast<QPlainTextEdit *>(w)) {
        const auto content=edit->toPlainText().trimmed();
        lines<<pad+QString("[%1] %2 %3: %4").arg(ref(w),edit->isReadOnly()?"text":"text area",quoted(name),
                                                   content.isEmpty()?QString("empty"):shorten(content,1500))+disabled;
        return;
    }
    if (auto *edit=qobject_cast<QTextEdit *>(w)) {
        const auto content=edit->toPlainText().trimmed();
        lines<<pad+QString("[%1] %2 %3: %4").arg(ref(w),edit->isReadOnly()?"text":"text area",quoted(name),
                                                   content.isEmpty()?QString("empty"):shorten(content,1500))+disabled;
        return;
    }
    if (auto *view=qobject_cast<QAbstractItemView *>(w)) {
        const auto kind=qobject_cast<QTableView *>(w)?"table":qobject_cast<QTreeView *>(w)?"tree":"list";
        describeItems(view,QString("[%1] %2 %3").arg(ref(w),kind,quoted(name))+disabled,lines,depth);
        return;
    }
    if (auto *tabs=qobject_cast<QTabWidget *>(w)) {
        QStringList names;
        for (int i=0;i<tabs->count();++i) if (tabs->isTabVisible(i))
            names<<clean(tabs->tabText(i))+(i==tabs->currentIndex()?" (open)":"")+(tabs->isTabEnabled(i)?"":" (disabled)");
        lines<<pad+QString("[%1] tabs: %2").arg(ref(w),names.join(" | "));
        if (auto *page=tabs->currentWidget()) walk(page,lines,depth);
        return;
    }
    if (auto *bar=qobject_cast<QTabBar *>(w)) {
        QStringList names;
        for (int i=0;i<bar->count();++i) if (bar->isTabVisible(i))
            names<<clean(bar->tabText(i))+(i==bar->currentIndex()?" (open)":"")+(bar->isTabEnabled(i)?"":" (disabled)");
        lines<<pad+QString("[%1] tabs: %2").arg(ref(w),names.join(" | "));
        return;
    }
    if (auto *label=qobject_cast<QLabel *>(w)) {
        const auto words=clean(label->text());
        if (words.isEmpty()) return;
        const auto kind=label->objectName();
        const auto mark=kind=="title" || kind=="heading"?QString("# "):kind=="error" || kind=="warning" || kind=="noticeText"?QString("! "):QString();
        lines<<pad+mark+shorten(words,600);
        return;
    }
    if (auto *group=qobject_cast<QGroupBox *>(w)) {
        if (group->isCheckable()) lines<<pad+QString("[%1] checkbox %2 = %3").arg(ref(w),quoted(clean(group->title())),group->isChecked()?"on":"off");
        else if (!group->title().isEmpty()) lines<<pad+"# "+clean(group->title());
    }
    if (auto *stack=qobject_cast<QStackedWidget *>(w)) {
        if (auto *page=stack->currentWidget()) walk(page,lines,depth);
        return;
    }
    if (auto *area=qobject_cast<QScrollArea *>(w)) {
        if (auto *inside=area->widget()) walk(inside,lines,depth);
        return;
    }
    for (auto *child:w->children()) if (auto *widget=qobject_cast<QWidget *>(child);widget && !widget->isWindow()) walk(widget,lines,depth);
}
QStringList McpTools::snapshotLines(const QList<QWidget *> &list) {
    QStringList lines;
    for (auto *w:list) {
        lines<<windowLine(w);
        if (auto *menu=qobject_cast<QMenu *>(w)) describeMenu(menu,lines,1);
        else walk(w,lines,1);
    }
    return lines;
}
QString McpTools::snapshot(const QList<QWidget *> &list) {return snapshotLines(list).join('\n');}
QString McpTools::prompts() {
    QStringList out;
    for (auto *w:QApplication::topLevelWidgets()) {
        auto *box=qobject_cast<QMessageBox *>(w);
        if (!box || !box->isVisible()) continue;
        QStringList buttons;
        for (auto *button:box->buttons()) if (button->isVisible()) buttons<<QString("[%1] %2").arg(ref(button),clean(button->text()));
        auto line=QString("  [%1] %2").arg(ref(box),clean(box->text()));
        if (!box->informativeText().isEmpty()) line+=" "+shorten(clean(box->informativeText()),500);
        out<<line+"\n    Buttons: "+buttons.join(" · ")+". Answer with ui_act click.";
    }
    return out.join('\n');
}

QJsonObject McpTools::uiSnapshot(const QJsonObject &args) {
    const auto filter=args.value("window").toString().trimmed();
    const auto list=windows(filter);
    if (list.isEmpty()) return text(filter.isEmpty()?QString("No FluxDesk window is open."):"No window matches "+filter+".",true);
    auto result=snapshot(list);
    if (filter.isEmpty() && !home->isVisible())
        result+="\n\nThe main window ["+ref(home)+"] is hidden while remote sessions are open. ui_act focus on it shows it.";
    return text(result);
}

QJsonObject McpTools::uiScreenshot(const QJsonObject &args) {
    const auto filter=args.value("window").toString().trimmed();
    const auto list=windows(filter);
    QWidget *window=nullptr;
    if (filter.isEmpty()) {
        window=QApplication::activeWindow();
        if (!window || !list.contains(window)) window=list.contains(home)?home:list.value(0);
    } else window=list.value(0);
    if (!window) return text(filter.isEmpty()?QString("No FluxDesk window is open."):"No window matches "+filter+".",true);
    auto picture=window->grab().toImage();
    if (picture.isNull()) return text("Could not draw that window.",true);
    if (picture.width()>1600 || picture.height()>1000) picture=picture.scaled(1600,1000,Qt::KeepAspectRatio,Qt::SmoothTransformation);
    return image(QString("%1, %2 × %3 pixels.").arg(windowLine(window).mid(3)).arg(picture.width()).arg(picture.height()),picture,"png");
}

QString McpTools::act(const QString &id,const QString &action,const QString &value,QString &done) {
    int row=-1;
    auto *target=resolve(id,&row);
    if (!target) return "There is no element "+id+" now. Call ui_snapshot for the current refs.";
    auto later=[this](std::function<void()> run){QTimer::singleShot(0,this,std::move(run));};
    if (auto *item=qobject_cast<QAction *>(target)) {
        const auto name=quoted(clean(item->text().section('\t',0,0)));
        if (!item->isEnabled()) return "The menu item "+name+" is disabled.";
        if (action=="check" || action=="uncheck") {
            if (!item->isCheckable()) return "The menu item "+name+" can't be checked. Use click.";
            if (item->isChecked()==(action=="check")) {done="The menu item "+name+" was already "+(item->isChecked()?"on.":"off.");return {};}
        } else if (action!="click" && action!="focus") return "Menu items take click, check or uncheck.";
        // The open menu that holds it chooses it, as Enter would there.
        QMenu *holder=nullptr;
        for (auto *owner:item->associatedObjects()) if (auto *menu=qobject_cast<QMenu *>(owner);menu && menu->isVisible()) holder=menu;
        const QPointer<QAction> guard(item);
        if (holder) later([guard,menu=QPointer(holder)]{
            if (!guard || !menu) return;
            menu->setActiveAction(guard);
            QKeyEvent press(QEvent::KeyPress,Qt::Key_Return,Qt::NoModifier);
            QApplication::sendEvent(menu,&press);
        });
        else {closePopups();later([guard]{if (guard) guard->trigger();});}
        done=item->menu()?"Opened the submenu "+name+".":"Chose "+name+".";
        return {};
    }
    auto *w=qobject_cast<QWidget *>(target);
    if (!w) return "Can't act on "+id+".";
    const QPointer<QWidget> guard(w);
    const auto name=quoted(nameOf(w).isEmpty()?id:nameOf(w));
    // Using anything else closes an open menu, as a click elsewhere would.
    if (w->window()!=QApplication::activePopupWidget()) closePopups();
    auto keys=[&](QWidget *to)->QString {
        QString unknown;
        const auto codes=combination(value,&unknown);
        if (codes.isEmpty()) return "Unknown key "+unknown+".";
        int main=codes.last();
        const auto flags=modifierFlags(isModifier(main)?codes.mid(0,codes.size()-1):codes);
        QString letter;
        if (!(flags&(Qt::ControlModifier|Qt::AltModifier|Qt::MetaModifier))) {
            if (main>=Qt::Key_A && main<=Qt::Key_Z) letter=QChar(flags&Qt::ShiftModifier?main:main-Qt::Key_A+'a');
            else if (main>=Qt::Key_0 && main<=Qt::Key_9) letter=QChar(main);
            else if (main==Qt::Key_Space) letter=" ";
            else if (main==Qt::Key_Return) letter="\r";
            else if (main==Qt::Key_Tab) letter="\t";
        }
        const QPointer<QWidget> receiver(to);
        later([receiver,main,flags,letter]{
            if (!receiver) return;
            QKeyEvent press(QEvent::KeyPress,main,flags,letter);
            QApplication::sendEvent(receiver,&press);
            if (!receiver) return;
            QKeyEvent release(QEvent::KeyRelease,main,flags,letter);
            QApplication::sendEvent(receiver,&release);
        });
        done="Pressed "+value+" in "+name+".";
        return {};
    };
    if (w->isWindow()) {
        if (action=="close") {later([guard]{if (guard) guard->close();});done="Closed "+name+".";return {};}
        if (action=="focus" || action=="click") {
            later([guard]{
                if (!guard) return;
                if (guard->isHidden() || guard->isMinimized()) guard->showNormal();
                guard->raise();guard->activateWindow();
            });
            done="Brought "+name+" to the front.";
            return {};
        }
        if (action=="key") return keys(w->focusWidget()?w->focusWidget():w);
    }
    if (!w->isVisible()) return name+" is not shown now. Call ui_snapshot.";
    if (w->objectName()=="desktop") return "That is the remote display. Use screenshot, mouse, type_text and press_keys for it.";
    if (action=="key") return keys(w);
    if (!w->isEnabled()) return name+" is disabled.";
    if (action=="focus") {later([guard]{if (guard) guard->setFocus(Qt::OtherFocusReason);});done="Focused "+name+".";return {};}
    if (auto *view=qobject_cast<QAbstractItemView *>(w)) {
        auto *model=view->model();
        const auto root=view->rootIndex();
        if (row<0 && !value.isEmpty()) for (int r=0;r<model->rowCount(root) && row<0;++r)
            for (int c=0;c<model->columnCount(root);++c) if (clean(model->index(r,c,root).data().toString()).contains(value,Qt::CaseInsensitive)) {row=r;break;}
        if (row<0 || row>=model->rowCount(root)) return "Name a row, such as "+id+".0, or give the row's text as value.";
        const QPersistentModelIndex index=model->index(row,0,root);
        const auto rowName=quoted(shorten(clean(index.data().toString()),80));
        if (action=="check" || action=="uncheck") {
            if (!(model->flags(index)&Qt::ItemIsUserCheckable)) return "Row "+rowName+" has no checkbox.";
            later([guard,index,on=action=="check"]{if (guard && index.isValid()) guard->setFocus();
                if (index.isValid()) const_cast<QAbstractItemModel *>(index.model())->setData(index,on?Qt::Checked:Qt::Unchecked,Qt::CheckStateRole);});
            done=QString(action=="check"?"Checked":"Unchecked")+" row "+rowName+".";
            return {};
        }
        const bool open=action=="double_click";
        later([view=QPointer(view),index,open]{
            if (!view || !index.isValid()) return;
            view->scrollTo(index);view->setCurrentIndex(index);
            if (open) {emit view->doubleClicked(index);emit view->activated(index);}
            else {emit view->pressed(index);emit view->clicked(index);}
        });
        done=(open?"Opened row ":"Selected row ")+rowName+".";
        return {};
    }
    if (auto *button=qobject_cast<QAbstractButton *>(w)) {
        if (action=="check" || action=="uncheck") {
            if (!button->isCheckable()) return name+" is not a switch or checkbox. Use click.";
            if (button->isChecked()==(action=="check")) {done=name+" was already "+(button->isChecked()?"on.":"off.");return {};}
        } else if (action!="click" && action!="double_click") return name+" is a button: use click, or check and uncheck for switches.";
        later([guard]{if (auto *b=qobject_cast<QAbstractButton *>(guard.data())) b->click();});
        auto *push=qobject_cast<QPushButton *>(w);
        // Switches and checkboxes turn on or off. Checkable buttons, such as tabs, are clicked.
        done=push && push->menu()?"Opened the menu of "+name+".":
             qobject_cast<QCheckBox *>(w) || qobject_cast<QRadioButton *>(w)?QString("Turned %1 %2.").arg(name,button->isChecked()?"off":"on"):
             "Clicked "+name+".";
        return {};
    }
    if (auto *edit=qobject_cast<QLineEdit *>(w)) {
        if (action=="click") {later([guard]{if (guard) guard->setFocus(Qt::MouseFocusReason);});done="Focused "+name+".";return {};}
        if (action!="set_text" && action!="select") return name+" is a text field: use set_text.";
        if (edit->isReadOnly()) return name+" is read-only.";
        later([guard,value]{
            auto *field=qobject_cast<QLineEdit *>(guard.data());
            if (!field) return;
            field->setFocus(Qt::OtherFocusReason);field->selectAll();field->insert(value);
        });
        done=edit->echoMode()==QLineEdit::Normal?"Wrote "+quoted(shorten(value,80))+" in "+name+".":"Wrote in "+name+".";
        return {};
    }
    if (auto *combo=qobject_cast<QComboBox *>(w)) {
        if (action=="click") {later([guard]{if (guard) guard->setFocus();});done="Focused "+name+". Use select with an option.";return {};}
        int found=-1;
        for (int i=0;i<combo->count() && found<0;++i) if (!clean(combo->itemText(i)).compare(value.simplified(),Qt::CaseInsensitive)) found=i;
        for (int i=0;i<combo->count() && found<0;++i)
            if (combo->itemData(i,Qt::AccessibleDescriptionRole).toString()!="separator" && clean(combo->itemText(i)).contains(value.simplified(),Qt::CaseInsensitive)) found=i;
        if (found<0) {
            QStringList options;
            for (int i=0;i<combo->count();++i) if (combo->itemData(i,Qt::AccessibleDescriptionRole).toString()!="separator") options<<clean(combo->itemText(i));
            return "No option "+quoted(value)+" in "+name+". Options: "+options.join(" | ");
        }
        later([guard,found]{
            auto *box=qobject_cast<QComboBox *>(guard.data());
            if (!box) return;
            box->setCurrentIndex(found);
            emit box->activated(found);emit box->textActivated(box->itemText(found));
        });
        done="Chose "+quoted(clean(combo->itemText(found)))+" in "+name+".";
        return {};
    }
    if (auto *spin=qobject_cast<QAbstractSpinBox *>(w)) {
        bool ok=false;
        const double number=value.toDouble(&ok);
        if (!ok) return name+" takes a number.";
        later([guard,number]{
            if (auto *whole=qobject_cast<QSpinBox *>(guard.data())) whole->setValue(qRound(number));
            else if (auto *real=qobject_cast<QDoubleSpinBox *>(guard.data())) real->setValue(number);
        });
        done=QString("Set %1 to %2.").arg(name,value);
        Q_UNUSED(spin);
        return {};
    }
    if (auto *slider=qobject_cast<QAbstractSlider *>(w)) {
        bool ok=false;
        const int number=value.toInt(&ok);
        if (!ok) return name+" takes a number.";
        later([guard,number]{if (auto *s=qobject_cast<QAbstractSlider *>(guard.data())) s->setValue(number);});
        done=QString("Set %1 to %2.").arg(name).arg(qBound(slider->minimum(),number,slider->maximum()));
        return {};
    }
    if (qobject_cast<QPlainTextEdit *>(w) || qobject_cast<QTextEdit *>(w)) {
        if (action=="click") {later([guard]{if (guard) guard->setFocus(Qt::MouseFocusReason);});done="Focused "+name+".";return {};}
        if (action!="set_text") return name+" is a text area: use set_text.";
        auto *plain=qobject_cast<QPlainTextEdit *>(w);
        if (plain?plain->isReadOnly():qobject_cast<QTextEdit *>(w)->isReadOnly()) return name+" is read-only.";
        later([guard,value]{
            if (auto *edit=qobject_cast<QPlainTextEdit *>(guard.data())) {edit->setFocus();edit->setPlainText(value);}
            else if (auto *rich=qobject_cast<QTextEdit *>(guard.data())) {rich->setFocus();rich->setPlainText(value);}
        });
        done="Wrote in "+name+".";
        return {};
    }
    if (qobject_cast<QTabWidget *>(w) || qobject_cast<QTabBar *>(w)) {
        auto *bar=qobject_cast<QTabBar *>(w)?qobject_cast<QTabBar *>(w):qobject_cast<QTabWidget *>(w)->tabBar();
        int found=-1;
        for (int i=0;i<bar->count() && found<0;++i) if (!clean(bar->tabText(i)).compare(value.simplified(),Qt::CaseInsensitive)) found=i;
        for (int i=0;i<bar->count() && found<0;++i) if (clean(bar->tabText(i)).contains(value.simplified(),Qt::CaseInsensitive)) found=i;
        if (found<0 || !bar->isTabEnabled(found)) return "No tab "+quoted(value)+" to open.";
        later([bar=QPointer(bar),found]{if (bar) bar->setCurrentIndex(found);});
        done="Opened the tab "+quoted(clean(bar->tabText(found)))+".";
        return {};
    }
    if (action=="click" || action=="double_click") {
        // Anything else: a click in its middle.
        later([guard]{
            if (!guard) return;
            const QPointF middle=QRectF(guard->rect()).center();
            QMouseEvent press(QEvent::MouseButtonPress,middle,guard->mapToGlobal(middle),Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
            QApplication::sendEvent(guard,&press);
            if (!guard) return;
            QMouseEvent release(QEvent::MouseButtonRelease,middle,guard->mapToGlobal(middle),Qt::LeftButton,Qt::NoButton,Qt::NoModifier);
            QApplication::sendEvent(guard,&release);
        });
        done="Clicked "+name+".";
        return {};
    }
    return "Can't "+action+" "+name+".";
}

void McpTools::uiAct(const QJsonObject &args,Reply reply) {
    auto steps=args.value("steps").toArray();
    if (steps.isEmpty()) {
        if (!args.contains("ref")) return reply(text("Give ref, or steps.",true));
        steps.append(QJsonObject{{"ref",args.value("ref")},{"action",args.value("action").toString("click")},{"value",args.value("value")}});
    }
    if (steps.size()>25) return reply(text("At most 25 steps at a time.",true));
    runSteps(steps,snapshotLines(windows()),{},reply);
}
void McpTools::runSteps(QJsonArray steps,QStringList before,QStringList log,Reply reply) {
    auto changes=[this,before]{
        const auto after=snapshotLines(windows());
        const QSet<QString> was(before.begin(),before.end()),now(after.begin(),after.end());
        QStringList gone,added;
        for (const auto &line:before) if (!now.contains(line)) gone<<"- "+line.trimmed();
        for (const auto &line:after) if (!was.contains(line)) added<<"+ "+line.trimmed();
        if (gone.isEmpty() && added.isEmpty())
            return QString("Nothing on screen changed yet. If something is on its way, use wait_for or ui_snapshot.");
        if (gone.size()+added.size()>90) {
            auto lines=after;
            if (lines.size()>160) {lines=lines.mid(0,160);lines<<"…";}
            return "The windows changed a lot. Now:\n"+lines.join('\n');
        }
        return "What changed:\n"+(gone+added).join('\n');
    };
    if (steps.isEmpty()) return reply(text(log.join('\n')+"\n\n"+changes()));
    const auto step=steps.takeAt(0).toObject();
    const auto value=step.value("value").isDouble()?QString::number(step.value("value").toDouble()):
                     step.value("value").isBool()?QString(step.value("value").toBool()?"true":"false"):step.value("value").toString();
    QString done;
    const auto action=step.value("action").toString("click").trimmed().toLower();
    const auto error=act(step.value("ref").toString(),action,value,done);
    if (!error.isEmpty()) {
        log<<"Stopped: "+error;
        return reply(text(log.join('\n')+"\n\n"+changes(),true));
    }
    log<<done;
    // A moment for the windows to answer, also with a dialog that opens.
    QTimer::singleShot(steps.isEmpty()?400:250,this,[this,steps,before,log,reply]{runSteps(steps,before,log,reply);});
}
}
