/*
 * CP/M Disk Wrangler - view and edit CP/M disc images (raw, ImageDisk, CPCEMU DSK, TeleDisk)
 * Copyright (C) 2026 Daniel Jameson
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */
#include "mainwindow.h"
#include "cpmvolume.h"
#include <diskwrangler/app/appsettings.h>

#include <diskwrangler/ui/buttonbar.h>
#include <diskwrangler/ui/licences.h>
#include "formatdialog.h"
#include "newdisc.h"
#include "viewer.h"

#include <QAction>
#include <QApplication>
#include <QDataStream>
#include <QDialogButtonBox>
#include <QDrag>
#include <QFileDialog>
#include <QFileInfo>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPointer>
#include <QStatusBar>
#include <QTextBrowser>
#include <QVBoxLayout>

// ================================================================================================ DropTree

DropTree::DropTree(QWidget *parent) : dw::ui::VolumePane(parent) {
    setAcceptDrops(true);
    setDragEnabled(true);
    setDragDropMode(QAbstractItemView::DragDrop);
    setDropIndicatorShown(true);
}

QStringList DropTree::mimeTypes() const { return {DW_MIME_ITEMS, RetroFiles::MimeType, "text/uri-list"}; }

QMimeData *DropTree::makeMime(const QList<QTreeWidgetItem *> &items) const {
    MainWindow *win = MainWindow::byId(sourceWindow());
    if (!win) return nullptr;
    QVector<FileRef> refs;
    for (QTreeWidgetItem *it : items) {
        int kind = it->data(0, RoleKind).toInt();
        int side = it->data(0, RoleSide).toInt();
        if (kind == RowDeleted) continue;                  // a deleted file: nothing to drag
        if (kind == RowFile) refs << FileRef(side, it->data(0, RoleUser).toInt(), it->data(0, RoleName).toString());
        else                    // a user group or a side's root: every file in it
            for (const Cpm::File &f : win->vol(side).files())
                if (kind == RowRoot || f.user == it->data(0, RoleUser).toInt()) refs << FileRef(side, f.user, f.name);
    }
    QVector<FileRef> unique;
    for (const FileRef &r : std::as_const(refs)) if (!unique.contains(r)) unique << r;
    if (unique.isEmpty()) return nullptr;
    QByteArray payload;
    QDataStream ds(&payload, QIODevice::WriteOnly);
    ds << quint64(sourceWindow()) << qint32(unique.size());
    for (const FileRef &r : std::as_const(unique)) ds << qint32(r.side) << qint32(r.user) << r.name;
    QPointer<MainWindow> pw = win;
    dw::DragOutMime::Exporter exporter = [pw, unique](QVector<dw::TransferItem> *out, QString *err) {
        if (!pw) { *err = "the disc's window was closed during the drag"; return false; }
        QVector<MainWindow::Item> dragged;
        for (const FileRef &r : unique) dragged << MainWindow::itemOf(r);
        return pw->exportForCopy(dragged, out, err);
    };
    auto *m = new dw::DragOutMime(exporter, RetroFiles::dragSpec(win->trimTextOnExtract(), QFileInfo(win->image().path()).fileName()));
    m->setData(DW_MIME_ITEMS, payload);
    m->setData(DW_MIME_SOURCE, sourceTag());
    return m;
}

void DropTree::startDrag(Qt::DropActions) {
    QMimeData *data = makeMime(selectedItems());
    if (!data) return;
    auto *drag = new QDrag(this);
    drag->setMimeData(data);
    if (QTreeWidgetItem *first = currentItem()) {
        QRect r = visualItemRect(first).intersected(viewport()->rect());
        if (r.isValid()) {
            r.setWidth(qMin(r.width(), columnWidth(0)));
            drag->setPixmap(viewport()->grab(r));
            drag->setHotSpot(viewport()->mapFromGlobal(QCursor::pos()) - r.topLeft());
        }
    }
    execDragOut(drag);       // copy only; never deleted here: on X11 the target fetches the files after exec() returns
}

// What the tree takes (the kit sorts the drop): only files while nothing is read as CP/M here (they are opened), nothing
// on a read-only disc, and items dragged within one window only between its two sides.
dw::ui::VolumePane::DropRules DropTree::dropRules() const {
    DropRules r;
    MainWindow *win = MainWindow::byId(sourceWindow());
    r.filesOnly = win && win->dropOpensFiles();
    r.take = win && win->writable();
    r.fromItself = win && win->sides() > 1;
    return r;
}

// ================================================================================================ the window

MainWindow *MainWindow::byId(quint64 id) { return qobject_cast<MainWindow *>(DiscWindow::byId(id)); }

dw::app::AppInfo MainWindow::appInfo() const { return Cpm::appInfo(QApplication::applicationVersion()); }

dw::ui::DiscWindow::ActionSpec MainWindow::actionSpec(Act a) const {
    auto key = [](QKeySequence::StandardKey k) { return QList<QKeySequence>{QKeySequence(k)}; };
    switch (a) {
    case Act::NewWindow: return {"New &window", {QKeySequence("Ctrl+Shift+N")}, QString(), QString()};
    case Act::NewImage: return {"&New disc image...", key(QKeySequence::New), QString(), QString()};
    case Act::Open: return {"&Open...", key(QKeySequence::Open), QString(), QString()};
    case Act::Save: return {"&Save", key(QKeySequence::Save), QString(), QString()};
    case Act::SaveAs: return {"Save &as (ImageDisk, DSK or raw)...", {QKeySequence("Ctrl+Shift+S")}, QString(), QString()};
    case Act::Revert: return {"&Revert", {}, QString(), QString()};
    case Act::Close: return {"&Close", key(QKeySequence::Close), QString(), QString()};
    case Act::Quit: return {"&Quit", key(QKeySequence::Quit), QString(), QString()};
    case Act::View: return {"&View (text / hex)", {QKeySequence("F3")}, "View", QString()};
    case Act::Extract: return {"E&xtract to folder...", {QKeySequence("Ctrl+E")}, "Extract", QString()};
    case Act::AddFiles: return {"&Add files...", {QKeySequence("Ctrl+Shift+F")}, "Add files", QString()};
    case Act::Copy: return {"&Copy", QKeySequence::keyBindings(QKeySequence::Copy), QString(), QString()};   // the platform's own keys (Ctrl+C, Ctrl+Ins / Cmd+C)
    case Act::Paste: return {"&Paste", QKeySequence::keyBindings(QKeySequence::Paste), QString(), QString()}; // (Ctrl+V, Shift+Ins / Cmd+V)
    case Act::Rename: return {"Re&name...", {QKeySequence("F2")}, "Rename", QString()};
    case Act::Properties: return {"P&roperties (attributes, user)...", {QKeySequence("Alt+Return")}, "Properties", QString()};
    case Act::Delete: return {"&Delete", dw::deleteKeys(), "Delete", QString()};
    case Act::Undelete: return {"&Undelete...", {}, QString(), "Restore the deleted file chosen (View > Show deleted files)"};
    case Act::ShowDeleted: return {"Show &deleted files", {}, QString(),
                                   "List the deleted files the directory still holds, greyed, and whether each can be undeleted"};
    case Act::DiscMap: return {"Disc &map...", {}, QString(), "What every sector of the disc holds"};
    case Act::ClearUnused: return {"Clear &unused space...", {}, QString(),
                                   "Fill the blocks no file uses, and erase what deleted files left in the directory"};
    default: return {};                // no Add folder or New directory: CP/M has no folders
    }
}

dw::ui::PaneLayout MainWindow::paneLayout(const QString &) const {
    dw::ui::PaneLayout l;
    l.columns = {{"Name", "", false}, {"Attr", "R/O SYS ARC", false}, {"Size", "1048576", true},
                 {"Blocks", "00000", true}, {"Date", "2026-12-31 23:59", false}};
    l.expand = dw::ui::PaneLayout::ExpandAll;           // every side and user area open
    l.reselectFolders = false;                          // after a refresh, only the files stay selected
    return l;
}

dw::ui::VolumePane *MainWindow::createPane(const QString &) {
    auto *t = new DropTree;
    t->setDragSource(id(), 0);
    return t;
}

QList<QAction *> MainWindow::contextActions() const {     // the Edit menu's order, as Acorn Disk Wrangler's
    return {m_actView, m_actExtract, nullptr, m_actAdd, nullptr, m_actCopy, m_actPaste, nullptr, m_actRename, m_actProps, m_actDelete,
            action(Act::Undelete)};
}

MainWindow::MainWindow(QWidget *parent) : DiscWindow(parent) {
    setupKit();                                         // the pane and the standard actions
    m_actSave = action(Act::Save);
    m_actSaveAs = action(Act::SaveAs);
    m_actRevert = action(Act::Revert);
    m_actView = action(Act::View);
    m_actExtract = action(Act::Extract);
    m_actAdd = action(Act::AddFiles);
    m_actCopy = action(Act::Copy);
    m_actPaste = action(Act::Paste);
    m_actRename = action(Act::Rename);
    m_actProps = action(Act::Properties);
    m_actDelete = action(Act::Delete);
    makeStatusBar();
    resize(860, 600);

    // The menus, the context menu and the button bar keep the same order as Acorn Disk Wrangler's (which has a few
    // more items: Add folder, New directory, Boot option, Side order).
    makeFileMenu();
    makeEditMenu();
    QMenu *view = menuBar()->addMenu("&View");          // (core v1.8.0: the three programs' View menus are the same)
    view->addAction(action(Act::ShowDeleted));
    makeToolsMenu();
    QMenu *help = menuBar()->addMenu("&Help");
    help->addAction("&About CP/M Disk Wrangler...", this, &MainWindow::about);
    help->addAction("About &Qt...", qApp, &QApplication::aboutQt);
    help->addAction("&Licences...", this, [this] { showLicences(this); });

    // Open / Save live in the File menu only; the button bar is for working on the disc contents.
    ButtonBar::makeButtonBar(addToolBar("Main"), {m_actView, m_actExtract, m_actAdd, m_actRename, m_actProps, m_actDelete,
                                                  nullptr, m_actFormat});
    connectTree();
    refresh();
}

// The status line, and the button for the disc's character set and lower-case names.
void MainWindow::makeStatusBar() {
    m_status = new StatusLabel;
    statusBar()->addWidget(m_status, 1);
    m_actLower = new QAction("Allow &lower-case file names", this);     // in Tools and, as a button, in the status bar
    m_actLower->setCheckable(true);
    m_actLower->setToolTip("CP/M upper-cases names; some discs (COMAL's) hold lower-case ones. Ticked for a disc that has any: names added "
                           "keep their case, so they go back exactly as they came out. Unticked, names are made upper case.");
    connect(m_actLower, &QAction::toggled, this, [this](bool on) { setLowerNames(on, true); });
    m_systemBtn = new QToolButton;
    m_systemBtn->setObjectName("system");
    m_systemBtn->setAutoRaise(true);
    m_systemBtn->setVisible(false);
    connect(m_systemBtn, &QToolButton::clicked, this, &MainWindow::systemDialog);
    statusBar()->addPermanentWidget(m_systemBtn);
    m_natBtn = new QToolButton;
    m_natBtn->setAutoRaise(true);
    m_natBtn->setVisible(false);
    m_natBtn->setPopupMode(QToolButton::InstantPopup);                   // its menu is added with the Tools menu items below
    m_natBtn->setStyleSheet("QToolButton::menu-indicator { image: none; }");
    statusBar()->addPermanentWidget(m_natBtn);
}

void MainWindow::makeFileMenu() {
    QMenu *file = menuBar()->addMenu("&File");
    file->addActions({action(Act::NewWindow), action(Act::NewImage), action(Act::Open)});
    file->addSeparator();
    file->addActions({m_actSave, m_actSaveAs, m_actRevert});
    file->addSeparator();
    AppSettings::addMenuItem(file, this);         // where portable settings exist (not a Linux install)
    if (AppSettings::offered()) file->addSeparator();
    file->addActions({action(Act::Close), action(Act::Quit)});
}

void MainWindow::makeEditMenu() {
    QMenu *edit = menuBar()->addMenu("&Edit");
    edit->addActions({m_actView, m_actExtract});
    edit->addSeparator();
    edit->addAction(m_actAdd);
    edit->addSeparator();
    edit->addActions({m_actCopy, m_actPaste});
    edit->addSeparator();
    edit->addActions({m_actRename, m_actProps, m_actDelete, action(Act::Undelete)});
    edit->addSeparator();
    m_actLabel = edit->addAction("Disc &label...", this, &MainWindow::setLabelDialog);
}

void MainWindow::makeToolsMenu() {
    QMenu *tools = menuBar()->addMenu("&Tools");
    m_actCheck = tools->addAction("&Check disc", this, &MainWindow::checkDisc);
    m_actCheck->setShortcut(QKeySequence("Ctrl+K"));
    tools->addActions({action(Act::DiscMap), action(Act::ClearUnused)});
    m_actFormat = tools->addAction("Disc &format...", this, &MainWindow::formatDialog);
    m_actFormat->setShortcut(QKeySequence("Ctrl+F"));
    m_actFormat->setIconText("Format");
    m_actInfo = tools->addAction("Disc &information", this, &MainWindow::discInfo);
    m_actInfo->setShortcut(QKeySequence("Ctrl+I"));
    m_actSystem = tools->addAction("&System...", this, &MainWindow::systemDialog);
    m_actSystem->setToolTip("What this disc's system tracks hold, and the systems you have kept");
    m_actNat = tools->addAction("&Character set for names and text...", this, &MainWindow::natDialog);
    auto *button = new QMenu(m_natBtn);              // the same two items on the status bar's button
    button->addAction(m_actLower);
    button->addAction(m_actNat);
    m_natBtn->setMenu(button);
    m_actNat->setToolTip("The national letters ([ \\ ] { | } for \u00C6\u00D8\u00C5 \u00E6\u00F8\u00E5 and so on) this disc's names and text use");
    tools->addAction("Add a &diskdefs file to the format library...", this, &MainWindow::addDiskdefsDialog);
    tools->addSeparator();
    addOptions(tools);
}

// The Tools menu's ticks; all but the disc's own (lower-case names) are remembered.
void MainWindow::addOptions(QMenu *tools) {
    AppSettings st;
    tools->addAction(m_actLower);
    m_optTrim = tools->addAction("Trim the ^Z padding from text files when extracting");
    m_optTrim->setCheckable(true);
    m_optTrim->setChecked(st.value("trimText", false).toBool());
    m_optFolders = tools->addAction("Extract each user number into its own folder (userN)");
    m_optFolders->setCheckable(true);
    m_optFolders->setChecked(st.value("folderPerUser", true).toBool());
    m_optBackup = tools->addAction("Keep a .bak copy when saving");
    m_optBackup->setCheckable(true);
    m_optBackup->setChecked(st.value("backup", true).toBool());
    connect(m_optTrim, &QAction::toggled, [](bool on) { AppSettings().setValue("trimText", on); });
    connect(m_optFolders, &QAction::toggled, [](bool on) { AppSettings().setValue("folderPerUser", on); });
    connect(m_optBackup, &QAction::toggled, [](bool on) { AppSettings().setValue("backup", on); });
}

void MainWindow::connectTree() {
    connect(tree(), &DropTree::internalDrop, this, &MainWindow::onInternalDrop);
    connect(tree(), &DropTree::retroFilesDropped, this, &MainWindow::onRetroFilesDropped);
    connect(tree(), &DropTree::dragOutFinished, this, [this](int files, int, const QStringList &errors) {
        if (!errors.isEmpty()) message("Drag", errors.join("\n"));
        else m_status->setText(QString("Copied %1 file%2 out of the disc.").arg(files).arg(files == 1 ? "" : "s"));
    });
    connect(tree(), &DropTree::dragOutNothing, this, [this] {
        m_status->setText("No files were copied out of the disc: the drop wasn't taken, or no file was asked for.");
    });
}

MainWindow::~MainWindow() = default;

void MainWindow::presentStatus(const QStringList &variants) { if (m_status) m_status->setVariants(variants); }
void MainWindow::showMessage(const QString &text) { if (m_status) m_status->setText(text); }

bool MainWindow::trimTextOnExtract() const { return m_optTrim->isChecked(); }

int MainWindow::maxUser() const {
    for (int side = 0; side < sides(); ++side) if (vol(side).format().os == Cpm::Os::V3) return 15;
    return 31;
}

void MainWindow::detachAll() { m_doc.detach(); }

QVector<const Cpm::Store *> MainWindow::volumePtrs() const {
    QVector<const Cpm::Store *> v;
    for (int i = 0; i < sides(); ++i) v << &vol(i);
    return v;
}

Cpm::Store &MainWindow::vol(int side) const {
    if (Cpm::Store *s = m_doc.store(side)) return *s;
    return const_cast<Cpm::Volume &>(m_noSide);
}

void MainWindow::applyNameRules() {
    for (int side = 0; side < sides(); ++side)
        if (auto *v = dynamic_cast<Cpm::CpmVolume *>(m_doc.disc().volume(side))) v->setCharset(m_natId, lowerDisc());
}

const Cpm::File *MainWindow::fileOf(int side, int user, const QString &name) const {
    for (const Cpm::File &f : vol(side).files()) if (f.user == user && f.name == name) return &f;
    return nullptr;
}

int MainWindow::currentSide() const {
    QList<QTreeWidgetItem *> sel = tree()->selectedItems();
    return sel.isEmpty() ? 0 : qBound(0, sel.first()->data(0, RoleSide).toInt(), qMax(0, sides() - 1));
}

// ------------------------------------------------------------------------------------------- the tree

QString MainWindow::rootLabel(int side) const {
    const Cpm::Store &v = vol(side);
    QString title = v.label().present ? toHostName(v.label().name) : (sides() == 1 ? QFileInfo(image().path()).fileName() : QString());
    return dw::rootLabel(sides() == 1 ? QString("A:") : QString("Side %1").arg(side), title);
}

// The rows as this window has always drawn them, with its roles (guitest and screenshot find rows by them): a root per
// side, a row per user area in use with its file count and total size, the files in directory order.
void MainWindow::decorateRow(QTreeWidgetItem *it, int side, const dw::fs::Path &path, const dw::fs::Entry *e) const {
    it->setData(0, RoleSide, side);
    if (!e) {                                           // a side's root
        it->setData(0, RoleKind, RowRoot);
        it->setData(0, RoleUser, -1);
        return;
    }
    if (e->kind == dw::fs::NodeKind::Namespace) {       // a user area
        const int u = Cpm::CpmVolume::userOf(e->name);
        int n = 0;
        qint64 total = 0;
        for (const Cpm::File &f : vol(side).files()) if (f.user == u) { ++n; total += f.size; }
        it->setText(0, QString("User %1   (%2 file%3)").arg(u).arg(n).arg(n == 1 ? "" : "s"));
        it->setData(0, RoleKind, RowUser);
        it->setData(0, RoleUser, u);
        dw::setNumCell(it, 2, QString::number(total));
        return;
    }
    const int u = Cpm::CpmVolume::userOf(path.parts.value(0));
    const Cpm::File *f = fileOf(side, u, e->name);
    if (!f) return;
    it->setText(0, toHostName(f->name));
    it->setData(0, RoleKind, RowFile);
    it->setData(0, RoleUser, f->user);
    it->setData(0, RoleName, f->name);
    it->setText(1, Cpm::attrString(f->attrs));
    dw::setNumCell(it, 2, QString::number(f->size));
    dw::setNumCell(it, 3, QString::number(f->blocks));
    QDateTime d = f->updated.isValid() ? f->updated : f->created;
    if (d.isValid()) it->setText(4, d.toString("yyyy-MM-dd HH:mm"));
    if (!f->problem.isEmpty()) { it->setToolTip(0, f->problem); it->setForeground(0, QColor(0xb00000)); }
}

// A deleted file's row (View > Show deleted files), under the disc: named with its user ("?:" where CP/M lost it, as
// `cpmdw ls --deleted` names it); neither a file nor a user area to the window's own code; a drop on it goes where a
// drop on the disc would.
void MainWindow::decorateDeletedRow(QTreeWidgetItem *it, int side, const dw::fs::Deleted &d) const {
    it->setData(0, RoleSide, side);
    it->setData(0, RoleKind, RowDeleted);
    it->setData(0, RoleUser, -1);
    it->setText(0, d.text + "  (deleted)");
}

// A side's root stands for its files in directory order (as the window has always copied, extracted and deleted
// them), not user by user.
void MainWindow::filesUnder(int side, const dw::fs::Path &dir, QVector<dw::fs::Path> *out) const {
    if (!dir.isRoot()) { DiscWindow::filesUnder(side, dir, out); return; }
    for (const Cpm::File &f : vol(side).files()) out->append(dw::fs::Path({Cpm::CpmVolume::userName(f.user), f.name}));
}

void MainWindow::updateActions() {
    if (!m_actFormat) return;                           // the constructor hasn't made them all yet
    bool have = sides() > 0;
    bool w = writable();
    QVector<FileRef> refs = have ? selectedRefs() : QVector<FileRef>();
    bool oneFile = tree()->selectedItems().size() == 1 && tree()->selectedItems().first()->data(0, RoleKind).toInt() == RowFile;
    m_actSave->setEnabled(have && image().hasPending() && (w || image().readOnlyContainer()));
    m_actSaveAs->setEnabled(image().isOpen());
    m_actRevert->setEnabled(image().hasPending() && !image().path().isEmpty());
    m_actAdd->setEnabled(w);
    m_actDelete->setEnabled(w && !refs.isEmpty());
    m_actProps->setEnabled(have && !refs.isEmpty());
    m_actRename->setEnabled(w && oneFile);
    m_actLabel->setEnabled(w && vol(currentSide()).labelAllowed());
    m_actExtract->setEnabled(have && !refs.isEmpty());
    m_actCopy->setEnabled(have && !refs.isEmpty());
    m_actPaste->setEnabled(w && clipboardUsable());
    m_actView->setEnabled(have && oneFile);
    m_actCheck->setEnabled(have);
    m_actInfo->setEnabled(image().isOpen());
    m_actNat->setEnabled(have);
    m_actLower->setEnabled(have);
    m_actFormat->setEnabled(image().isOpen());
    refreshSystemButton();
    refreshNamesButton();
}

QStringList MainWindow::statusVariants() const {
    if (!sides()) {
        if (image().isOpen())
            return {"Not read as CP/M: " + detectionText(m_det) + " Drop another image here to open it.", "Not read as CP/M: " + detectionText(m_det), "Not read as CP/M"};
        return {"Open a disc image (File > Open), or drop one here.", "Open or drop a disc image."};
    }
    const bool w = writable();
    const Cpm::Format &f = vol(0).format();
    const QString name = f.name == "detected" || f.name == "by-hand" ? QString("custom format") : f.name;
    auto files = [](int n) { return QString("%1 file%2").arg(n).arg(n == 1 ? "" : "s"); };
    QString longTail, shortTail;
    if (!w) { longTail += "  -  read-only: " + readOnlyReason(); shortTail += "  -  read-only"; }
    if (image().needsPadding()) { longTail += "  -  the image file is short; it will be padded to full size when saved"; shortTail += "  -  short image"; }
    QStringList v;                                                     // longest first; the widest that fits is shown
    if (sides() == 1) {
        const QString n = files(vol(0).files().size()), fr = dw::fmtBytes(vol(0).freeBytes(), dw::SmallSizes::AsBytes);
        v << QString("%1 - %2, %3 free of %4").arg(name, n, fr, dw::fmtBytes(f.capacityBytes(), dw::SmallSizes::AsBytes)) + longTail
          << QString("%1 - %2, %3 free").arg(name, n, fr) + shortTail
          << QString("%1, %2 free").arg(n, fr) + shortTail
          << QString("%1 free").arg(fr) + shortTail;
    } else {
        const Cpm::Format &g = vol(1).format();
        QString full = g.sameLayout(f) ? name + " (a disc on each side)" : name + " and " + g.name, mid;
        int nf = 0;
        qint64 fb = 0;
        for (int side = 0; side < sides(); ++side) {
            full += QString(" - side %1: %2, %3 free").arg(side).arg(files(vol(side).files().size()), dw::fmtBytes(vol(side).freeBytes(), dw::SmallSizes::AsBytes));
            mid += QString("%1side %2: %3, %4 free").arg(side ? " - " : "").arg(side).arg(files(vol(side).files().size()), dw::fmtBytes(vol(side).freeBytes(), dw::SmallSizes::AsBytes));
            nf += vol(side).files().size();
            fb += vol(side).freeBytes();
        }
        v << full + longTail << mid + shortTail << QString("%1, %2 free").arg(files(nf), dw::fmtBytes(fb, dw::SmallSizes::AsBytes)) + shortTail << QString("%1 free").arg(dw::fmtBytes(fb, dw::SmallSizes::AsBytes)) + shortTail;
    }
    return v;
}

QVector<FileRef> MainWindow::selectedRefs() const {
    QVector<FileRef> refs;
    const auto items = selectedFiles();
    for (const Item &i : items) refs << refOf(i);
    return refs;
}

int MainWindow::targetUser(QTreeWidgetItem *it) const {
    if (!it || it->data(0, RoleKind).toInt() == RowRoot) return -1;
    return it->data(0, RoleUser).toInt();
}

int MainWindow::targetSide(QTreeWidgetItem *it) const {
    return it ? qBound(0, it->data(0, RoleSide).toInt(), qMax(0, sides() - 1)) : 0;
}

// ------------------------------------------------------------------------------------------- tools

// Check disc: the kit runs every side's check (DiscWindow::checkDisc); this program words the report, side by side.
QString MainWindow::checkText(const dw::fs::Report &, const QVector<dw::fs::Report> &perSide) const {
    QString s;
    for (int side = 0; side < perSide.size(); ++side) {
        const dw::fs::Report &r = perSide[side];
        const Cpm::Store *st = m_doc.store(side);
        const dw::fs::Volume *v = m_doc.disc().volume(side);
        if (perSide.size() > 1) s += QString("Side %1:\n").arg(side);
        if (r.ok() && r.warnings.isEmpty()) s += "No problems found.\n";
        if (!r.errors.isEmpty()) s += "Errors:\n" + r.errors.join("\n") + "\n";
        if (!r.warnings.isEmpty()) s += "Warnings:\n" + r.warnings.join("\n") + "\n";
        if (!r.info.isEmpty()) s += r.info.join("\n") + "\n";
        if (v->fsId() == "torch")
            s += QString("%1 files; %2 of %3 directory entries free; %4 of %5 sectors free (Torch CP/N).\n\n")
                     .arg(st->files().size()).arg(st->freeEntries()).arg(Torch::Entries)
                     .arg(st->freeBlocks()).arg(Torch::Sectors - Torch::Reserved);
        else
            s += QString("%1 files in %2 directory entries; %3 of %4 entries free; %5 of %6 blocks free.\n\n")
                     .arg(st->files().size()).arg(st->usedEntries()).arg(st->freeEntries()).arg(st->format().maxdir)
                     .arg(st->freeBlocks()).arg(st->format().dsm + 1);
    }
    return (s + m_doc.disc().sameSidesWarning()).trimmed();
}

// Disc information, line by line: the image file and the disc's tracks.
static QStringList imageInfo(const dw::device::Container &img, const Cpm::Format &f) {
    const dw::device::Shape sh = Cpm::shapeFor(img, f);
    QStringList l;
    l << "<h3>" + QFileInfo(img.path()).fileName().toHtmlEscaped() + "</h3>";
    l << "<b>Container:</b> " + dw::device::kindName(img.kind());
    if (!img.headerLine().isEmpty()) l << "<b>ImageDisk header:</b> " + img.headerLine().toHtmlEscaped();
    if (!img.comment().isEmpty())
        l << "<b>Comment / creator:</b> " + img.comment().toHtmlEscaped().replace("\n", "<br>");
    l << QString("<b>Physical:</b> %1 cylinders, %2 side(s); %3 tracks of %4 x %5 bytes, sector IDs from %6")
             .arg(img.cylinders()).arg(img.heads()).arg(sh.uniformTracks).arg(sh.sectrk).arg(sh.seclen).arg(sh.firstId);
    QStringList extra;
    const QVector<int> leftOut = Cpm::sectorsLeftOut(img, f);
    for (int id : leftOut) extra << QString::number(id);
    if (!extra.isEmpty())
        l << "&nbsp;&nbsp;Some tracks also have sectors that aren't the format's, which are left out: numbered " +
                 extra.join(", ");
    if (sh.oddTracks)
        l << QString("&nbsp;&nbsp;%1 track(s) of another shape (often a single-density boot track)").arg(sh.oddTracks);
    if (sh.badSectors) l << QString("&nbsp;&nbsp;%1 bad, missing or duplicated sector(s)").arg(sh.badSectors);
    if (img.kind() == dw::device::Kind::Raw) l << QString("<b>Raw file size:</b> %1 bytes").arg(img.rawFileSize());
    return l;
}

static QStringList torchInfo(const Cpm::Store &v) {
    return {QString("<b>Filesystem:</b> Torch CP/N - 256 directory entries of 16 bytes in track 0 and track 1 "
                    "sectors 0-5, an allocation map in track 1 sectors 6-7; each file reached through index "
                    "sectors (one L3 sector for up to 128 data sectors, an L2 sector above more), two 128-byte records to a sector"),
            QString("<b>Directory:</b> %1 of %2 entries used; %3 of %4 sectors free")
                .arg(v.usedEntries()).arg(Torch::Entries).arg(v.freeBlocks()).arg(Torch::Sectors - Torch::Reserved)};
}

// CP/M's own numbers for the format: the disc parameter block, and the skew.
static QStringList parameterInfo(const Cpm::Format &f) {
    int bsh = 0;
    while ((128 << bsh) < f.blocksize) ++bsh;
    quint16 al = 0;
    for (int b = 0; b < qMin(16, f.dirBlocks); ++b) al |= quint16(0x8000 >> b);
    QString xl;
    for (int v : f.xlat) xl += QString::number(v + 1) + " ";
    return {QString("<b>Disc parameter block:</b> SPT %1, BSH %2, BLM %3, EXM %4, DSM %5, DRM %6, "
                    "AL0 %7H, AL1 %8H, OFF %9")
                .arg(f.sectrk * f.seclen / 128).arg(bsh).arg((1 << bsh) - 1).arg(f.exm).arg(f.dsm).arg(f.drm)
                .arg(al >> 8, 2, 16, QChar('0')).arg(al & 0xFF, 2, 16, QChar('0'))
                .arg(f.bootsec >= 0 ? f.bootsec / f.sectrk : f.boottrk),
            "<b>Sector order on a track:</b> " + xl};
}

// side: -1 on a disc with one filesystem.
static QString directoryInfo(const Cpm::Store &v, const Cpm::Format &f, int side) {
    const auto *cv = dynamic_cast<const Cpm::Volume *>(&v);     // only a CP/M directory has time stamps
    return QString("<b>Directory%5:</b> %1 of %2 entries used; %3; label %4")
        .arg(v.usedEntries()).arg(f.maxdir)
        .arg((v.hasStamps() && cv) ? "time stamps: " + cv->stampKinds() : QString("no time stamps"),
             v.label().present ? "'" + v.label().name.toHtmlEscaped() + "'" : QString("none"),
             side >= 0 ? QString(" (side %1)").arg(side) : QString());
}

QStringList MainWindow::formatInfo() const {
    const Cpm::Format &f = vol(0).format();
    const bool apart = sides() > 1 && !vol(1).format().sameLayout(f);        // the sides are two discs in different formats
    QStringList l;
    l << QString("<b>Format%1:</b> ").arg(apart ? " of side 0" : "") + f.displayName().toHtmlEscaped() + " (" + f.origin.toHtmlEscaped() + ")";
    l << "&nbsp;&nbsp;" + f.summary().toHtmlEscaped();
    if (!f.source.isEmpty()) l << "&nbsp;&nbsp;Source: " + f.source.toHtmlEscaped();
    const bool torch = m_doc.disc().volume(0)->fsId() == "torch";      // asked of the volume, not of the format
    if (torch) {
        l << torchInfo(*m_doc.store(0));
    } else {
        l << parameterInfo(f);
        for (int side = 0; side < sides(); ++side) {
            const Cpm::Format &g = vol(side).format();
            if (side > 0 && apart) {
                l << QString("<b>Format of side %1:</b> ").arg(side) + g.displayName().toHtmlEscaped() + " (" + g.origin.toHtmlEscaped() + ")";
                l << "&nbsp;&nbsp;" + g.summary().toHtmlEscaped() << parameterInfo(g);
            }
            l << directoryInfo(vol(side), g, sides() > 1 ? side : -1);
        }
    }
    l << QString("<b>Detection:</b> confidence %1. %2").arg(m_det.confidence, detectionText(m_det).toHtmlEscaped());
    l << QString(torch ? "<b>As a definition:</b>" : "<b>As a cpmtools definition:</b>") + "<pre>" +
             f.toDiskdef().toHtmlEscaped() + "</pre>";
    return l;
}

void MainWindow::refreshSystemButton() {
    QVector<Cpm::Format> formats;
    for (int side = 0; side < sides(); ++side) formats << vol(side).format();
    const auto staged = image().snapshot();
    bool same = m_system.path == image().path() && m_system.staged == staged &&
        m_system.formats.size() == formats.size();
    for (int i = 0; same && i < formats.size(); ++i)
        same = m_system.formats[i].sameLayout(formats[i]) && m_system.formats[i].fixedHead == formats[i].fixedHead;
    if (!same) {
        m_system = {image().path(), staged, formats, {}};
        for (const Cpm::Format &f : std::as_const(formats)) m_system.sides << Cpm::readSystem(image(), f);
    }
    const Cpm::System s = m_system.sides.value(currentSide());
    m_systemBtn->setVisible(s.state != Cpm::System::NoTracks);
    m_systemBtn->setText("System: " + s.word());
    m_systemBtn->setToolTip(Cpm::systemText(s).join("\n") + "\nClick to extract or keep it.");
}

SystemDialog::Disc MainWindow::systemOf(int side) {
    SystemDialog::Disc d;
    if (side >= sides()) return d;
    d.img = &image();
    d.format = vol(side).format();
    d.where = sides() > 1 ? QString("side %1").arg(side) : QString();
    d.readOnly = readOnlyReason(side);
    d.put = [this, side](const Cpm::ArchivedSystem &a, QString *err) {
        if (!writable(side)) { *err = readOnlyReason(side); return false; }
        const bool ok = m_doc.disc().transact([&](QString *e) {
            return Cpm::putSystem(&m_doc.container(), vol(side).format(), a, e);
        }, err);
        refreshChanged({side});
        return ok;
    };
    return d;
}

void MainWindow::systemDialog() { SystemDialog(systemOf(currentSide()), this).exec(); }

void MainWindow::discInfo() {
    QStringList l = imageInfo(image(), sides() ? m_doc.store(0)->format() : Cpm::Format());
    const QStringList notes = m_doc.disc().validateAll().info;                 // (as Check disc shows them)
    for (const QString &n : notes) l << "<b>Note:</b> " + n.toHtmlEscaped();
    if (this->sides()) l << formatInfo();
    if (autoAnswer) { m_status->setText("info shown"); return; }
    QDialog d(this);
    d.setWindowTitle("Disc information");
    d.resize(720, 560);
    auto *tb = new QTextBrowser;
    tb->setHtml(l.join("<br>"));
    auto *bb = new QDialogButtonBox(QDialogButtonBox::Close);
    auto *lay = new QVBoxLayout(&d);
    lay->addWidget(tb);
    lay->addWidget(bb);
    connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    d.exec();
}

// The readings as the disc is now: files may have been added or deleted since it was detected, and a disc made
// here was scored when it was empty. (Tools > Disc format needs no unsaved changes, so this is the saved disc.)
void MainWindow::rescoreReadings() {
    dw::device::RawLayout before = image().rawLayout();
    QString e;
    for (Detect::Candidate &c : m_det.ranked) {
        if (image().kind() == dw::device::Kind::Raw && c.raw.valid() && !image().setRawLayout(c.raw, &e)) continue;
        c = Detect::reevaluate(image(), c);
    }
    if (image().kind() == dw::device::Kind::Raw && before.valid()) image().setRawLayout(before, &e);
}

void MainWindow::formatDialog() {
    if (!image().isOpen()) return;
    if (image().hasPending()) { message("Disc format", "Save or revert your changes before reading the disc with another format."); return; }
    dw::device::RawLayout before = image().rawLayout();
    rescoreReadings();
    FormatDialog d(&image(), m_det, m_detIndex, m_doc.safe(), this);
    int r = d.exec();
    QString err;
    if (image().kind() == dw::device::Kind::Raw && before.valid()) image().setRawLayout(before, &err);   // previews may change it
    if (r != QDialog::Accepted) { for (int side = 0; side < sides(); ++side) vol(side).reload(); return; }
    Detect::Candidate c = d.chosen();
    if (!c.fmt.derived) return;
    useFormat(c, d.allowChanges());
}

void MainWindow::addDiskdefsDialog() {
    QString p = QFileDialog::getOpenFileName(this, "Add a cpmtools diskdefs file", QString(), "diskdefs (diskdefs* *.def *.txt);;All files (*)");
    if (p.isEmpty()) return;
    AppSettings st;
    QStringList files = st.value("diskdefFiles").toStringList();
    if (!files.contains(p)) files << p;
    QStringList warnings;
    Cpm::setExtraDiskdefFiles(files, &warnings);
    st.setValue("diskdefFiles", files);
    message("Format library", QString("The library now has %1 formats.%2").arg(Cpm::library().size())
                                  .arg(warnings.isEmpty() ? QString() : "\n\n" + warnings.mid(0, 20).join("\n")), !warnings.isEmpty());
}

void MainWindow::about() {
    QMessageBox::about(this, "About CP/M Disk Wrangler",
                       "<b>CP/M Disk Wrangler</b><br>Version " + QApplication::applicationVersion().toHtmlEscaped() +
                       "<br><br>View and edit CP/M disc images: raw sector dumps, ImageDisk (.IMD), "
                       "standard and extended DSK (the format CPCEMU introduced), and TeleDisk (.TD0, read-only). Works out each disc's format from its contents, "
                       "and exchanges files with Acorn Disk Wrangler and other tools by drag and drop (retro-files format).<br><br>"
                       "Copyright &copy; 2026 Daniel Jameson.<br>Licensed under the GNU General Public License v3 or later.<br><br>"
                       "Includes the disc definitions from cpmtools 2.23 (Michael Haardt and contributors, GPL v3 or later). "
                       "The way the format detection ranks rival readings by what their files contain is based on an idea in AutoArchaeologist (Datamuseum-DK, BSD 2-Clause). "
                       "The TeleDisk decoder follows LZHUF by Haruyasu Yoshizaki and Haruhiko Okumura. Uses Qt under the LGPL v3. "
                       "Help &gt; Licences shows the full licence texts and notices, including those of the libraries distributed with it.<br><br>" +
                           AppSettings::where().toHtmlEscaped());
}
