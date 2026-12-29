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
// guitest <workdir> [<osborne single-density .IMD> [<TeleDisk .TD0>]] [--adw <dir made by interop_adw make>]
// Runs offscreen (QT_QPA_PLATFORM=offscreen). Makes new discs, adds host files (with a userN folder), drags
// between windows with real drag events, drags out (retro-files JSON + files), drops JSON made by Acorn Disk
// Wrangler, changes attributes/users, saves, and checks the read-only rules. Leaves <workdir>/out.json (a drag
// out of this program) for interop_adw to read, and screenshots in <workdir>/shots.
#include <QApplication>
#include <QClipboard>
#include <QFileDialog>
#include <QFileInfo>
#include <QMenuBar>
#include <QTest>
#include <QToolBar>
#include <QTreeWidgetItemIterator>
#include <QDir>
#include <QComboBox>
#include <QDragEnterEvent>
#include <QFormLayout>
#include <QTextBrowser>
#include <QMenu>
#include <QPlainTextEdit>
#include <QListWidget>
#include <QScrollBar>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMimeData>
#include <QScreen>
#include <QMessageBox>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <cstdio>
#include "../src/formatdialog.h"
#include "../src/newdisc.h"
#include "../src/systemdialog.h"
#include "../src/viewer.h"
#include <QCheckBox>
#include <diskwrangler/app/fileopen.h>
#include <diskwrangler/ui/discmap.h>
#include <diskwrangler/xfer/mime.h>
#include "../src/mainwindow.h"

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("  FAIL: %s\n", qPrintable(QString(msg))); ++failures; } else printf("  ok: %s\n", qPrintable(QString(msg))); } while (0)

static void pump() { for (int i = 0; i < 5; ++i) { QCoreApplication::processEvents(); QCoreApplication::sendPostedEvents(); } }

static QTreeWidgetItem *findRow(QTreeWidget *t, int kind, int user, const QString &name = QString()) {
    QList<QTreeWidgetItem *> stack;
    for (int i = 0; i < t->topLevelItemCount(); ++i) stack << t->topLevelItem(i);
    while (!stack.isEmpty()) {
        QTreeWidgetItem *it = stack.takeFirst();
        if (it->data(0, RoleKind).toInt() == kind && (kind == RowRoot || it->data(0, RoleUser).toInt() == user) &&
            (name.isEmpty() || it->data(0, RoleName).toString() == name))
            return it;
        for (int i = 0; i < it->childCount(); ++i) stack << it->child(i);
    }
    return nullptr;
}

// a real drag-and-drop sequence onto a tree row (Qt ignores a lone drop event)
static void dropOn(QTreeWidget *t, QTreeWidgetItem *target, QMimeData *m) {
    t->scrollToItem(target);
    QPoint p = t->visualItemRect(target).center();
    QDragEnterEvent enter(p, Qt::CopyAction, m, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(t->viewport(), &enter);
    QDragMoveEvent move(p, Qt::CopyAction, m, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(t->viewport(), &move);
    QDropEvent drop(p, Qt::CopyAction, m, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(t->viewport(), &drop);
    pump();
}

// The disc's filesystem on a side (through the kit's document), and the open CP/M windows (the kit's list).
static Cpm::Store &V(MainWindow &w, int side = 0) { return *w.document()->store(side); }
static QList<MainWindow *> openWindows() {
    QList<MainWindow *> l;
    for (dw::ui::DiscWindow *w : dw::ui::DiscWindow::all()) if (auto *m = qobject_cast<MainWindow *>(w)) l << m;
    return l;
}

// The window's tree (its one pane).
static DropTree *Tree(MainWindow &w) { return static_cast<DropTree *>(w.pane()); }

// A file of a disc as the kit names it.
static dw::ui::DiscWindow::Item ItemOf(int side, int user, const QString &name) {
    return dw::ui::DiscWindow::Item(side, dw::fs::Path({Cpm::CpmVolume::userName(user), name}));
}

// What Tools > Check disc shows.
static QString checkSays(MainWindow &w) {
    QString text;
    QTimer t;
    t.setInterval(20);
    QObject::connect(&t, &QTimer::timeout, [&text] {
        if (auto *m = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) { text = m->text(); m->accept(); }
    });
    const bool was = MainWindow::autoAnswer;
    MainWindow::autoAnswer = false;
    t.start();
    QMetaObject::invokeMethod(&w, "checkDisc", Qt::DirectConnection);
    MainWindow::autoAnswer = was;
    return text;
}

static QByteArray fileData(Cpm::Store &v, int user, const QString &name) {
    int i = v.indexOf(user, name);
    if (i < 0) return QByteArray("<missing>");
    QByteArray d;
    QString err;
    v.readFile(v.files()[i], &d, &err);
    return d;
}

static void shot(QWidget *w, const QString &path) {
    w->resize(w->inherits("QDialog") ? 1120 : 1000, 640);
    pump();
    w->grab().save(path);
}

// Answers the next folder question with dir.
static void chooseFolder(const QString &dir) {
    QTimer::singleShot(50, qApp, [dir] {
        auto *f = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
        if (!f) return;
        f->findChild<QLineEdit *>("fileNameEdit")->setText(dir);
        QMetaObject::invokeMethod(f, "accept");
    });
}

// Answers what Extract and New disc image ask: the file dialog with path, the program's own dialog with its OK, a
// question with the button given, its text kept.
class Answers : public QObject {
public:
    QString path, asked;
    QMessageBox::StandardButton button = QMessageBox::No;
    Answers() {
        connect(&m_tick, &QTimer::timeout, this, [this] {
            auto *d = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!d) return;
            if (d->property("answered").toBool()) {          // back at it: it asked, and was told No
                if (qobject_cast<QFileDialog *>(d)) d->reject();
                return;
            }
            d->setProperty("answered", true);
            if (auto *f = qobject_cast<QFileDialog *>(d)) {
                f->findChild<QLineEdit *>("fileNameEdit")->setText(path);
                QMetaObject::invokeMethod(f, "accept", Qt::QueuedConnection);     // it may ask: not in the timer's slot
            } else if (auto *b = qobject_cast<QMessageBox *>(d)) {
                asked += b->text();
                if (QAbstractButton *x = b->button(button)) x->click(); else b->reject();
            } else {
                d->accept();
            }
        });
        m_tick.start(30);
    }
private:
    QTimer m_tick;
};

static QByteArray slurp(const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("<missing>");
}

static bool spit(const QString &path, const QByteArray &bytes) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
}

// Extract never overwrites a file without asking (deliberate change 26). w: 0:ONE.TXT and 3:TWO.TXT.
static void extractAsks(MainWindow &w) {
    DropTree *t = Tree(w);
    Answers a;
    QTemporaryDir td;
    int n = 0;
    const auto folder = [&] { a.path = td.path() + QString("/out%1").arg(++n); QDir().mkpath(a.path); };
    const auto extract = [&](QMessageBox::StandardButton answer) {
        a.button = answer;
        a.asked.clear();
        w.action(dw::ui::DiscWindow::Act::Extract)->trigger();
        pump();
        return a.asked;
    };
    const auto choose = [&](bool both) {
        t->clearSelection();
        QTreeWidgetItem *one = findRow(t, RowFile, 0, "ONE.TXT"), *two = findRow(t, RowFile, 3, "TWO.TXT");
        CHECK(one && two, "both files are listed");
        if (one) one->setSelected(true);
        if (two && both) two->setSelected(true);
        w.updateUi();
        pump();
    };
    choose(false);
    folder();
    QString asked = extract(QMessageBox::No);
    const QByteArray one = slurp(a.path + "/one.txt");
    CHECK(asked.isEmpty() && one.startsWith("one"), "nothing there: extracted, not asked: " + asked);
    CHECK(spit(a.path + "/one.txt", "mine"), "a file of that name there");
    asked = extract(QMessageBox::No);
    CHECK(asked == "one.txt already exists in that folder. Overwrite it?", "asked: " + asked);
    CHECK(slurp(a.path + "/one.txt") == "mine", "No: it is as it was");
    CHECK(!extract(QMessageBox::Yes).isEmpty() && slurp(a.path + "/one.txt") == one, "Yes: overwritten");
#ifdef Q_OS_UNIX
    folder();
    CHECK(QFile::link(td.path() + "/nowhere", a.path + "/one.txt"), "a broken link of that name");
    CHECK(!extract(QMessageBox::No).isEmpty() && QFileInfo(a.path + "/one.txt").isSymLink(),
          "asked; No leaves the link");
#endif
    choose(true);
    folder();
    CHECK(spit(a.path + "/user3/two.txt", "mine"), "a file in one user's folder");
    asked = extract(QMessageBox::No);
    CHECK(asked == "user3/two.txt already exists in that folder. Overwrite it?", "asked: " + asked);
    CHECK(slurp(a.path + "/user3/two.txt") == "mine" && !QFileInfo::exists(a.path + "/user0/one.txt"),
          "No: nothing of the others written either");
    CHECK(!extract(QMessageBox::Yes).isEmpty() && slurp(a.path + "/user3/two.txt").startsWith("two") &&
              slurp(a.path + "/user0/one.txt") == one, "Yes: all of them written");
}

// New disc image, a name typed without its extension: added, and a file of that name asked about (deliberate change
// 26).
static void newImageAsks(MainWindow &w) {
    Answers a;
    QTemporaryDir td;
    a.path = td.path() + "/untitled";
    QStringList made;
    const auto create = [&](QMessageBox::StandardButton answer) {
        a.button = answer;
        a.asked.clear();
        QMetaObject::invokeMethod(&w, "newImageDialog", Qt::DirectConnection);
        pump();
        made = QDir(td.path()).entryList(QDir::Files);
    };
    create(QMessageBox::No);
    CHECK(a.asked.isEmpty() && made.size() == 1 && made.first().startsWith("untitled."), "made as " + made.join(","));
    const QString file = td.path() + "/" + made.value(0);
    const QByteArray blank = slurp(file);
    for (MainWindow *m : openWindows()) if (m != &w && m->document()->path() == file) m->close();
    CHECK(spit(file, "mine"), "another file of that name");
    create(QMessageBox::No);
    CHECK(a.asked == made.value(0) + " already exists in that folder. Overwrite it?", "asked: " + a.asked);
    CHECK(made.size() == 1 && slurp(file) == "mine", "No: it is as it was");
    create(QMessageBox::Yes);
    CHECK(!a.asked.isEmpty() && made.size() == 1 && slurp(file).size() == blank.size(), "Yes: the new image");
    for (MainWindow *m : openWindows()) if (m != &w && m->document()->path() == file) m->close();
}

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    QApplication::setOrganizationName("cpmdiskwrangler-test");
    QStringList a = app.arguments().mid(1);
    QString adwDir, rmImage;
    int ai = a.indexOf("--adw");
    if (ai >= 0 && ai + 1 < a.size()) { adwDir = a[ai + 1]; a.removeAt(ai); a.removeAt(ai); }
    ai = a.indexOf("--rm");
    if (ai >= 0 && ai + 1 < a.size()) { rmImage = a[ai + 1]; a.removeAt(ai); a.removeAt(ai); }
    if (a.isEmpty()) { printf("usage: guitest <workdir> [osborne.imd [teledisk.td0]] [--adw dir]\n"); return 2; }
    QString wd = a[0];
    QDir(wd).removeRecursively();
    QDir().mkpath(wd + "/shots");
    MainWindow::autoAnswer = true;
    QString err;

    printf("== new discs\n");
    MainWindow A, B;
    A.show(); B.show();
    CHECK(A.newImage(wd + "/a.dsk", dw::device::Kind::Edsk, *Cpm::findFormat("pcw"), true, "DISCA"), "new PCW disc (EDSK, CP/M 3 stamps)");
    CHECK(B.newImage(wd + "/b.imd", dw::device::Kind::Imd, *Cpm::findFormat("ibm-3740"), false, QString()), "new IBM 3740 disc (IMD)");
    CHECK(A.writable(0) && B.writable(0), "new discs are writable");
    CHECK(V(A).label().name == "DISCA", "label on the new CP/M 3 disc");

    printf("== new Research Machines double-sided disc: a separate filesystem on each side\n");
    {
        NewDiscDialog nd;
        QCheckBox *two = nullptr;
        for (QCheckBox *c : nd.findChildren<QCheckBox *>()) if (c->text().startsWith("Double-sided")) two = c;
        CHECK(two, "the new-disc dialog has a double-sided box");
        if (two) {
            CHECK(nd.selectFormat("ibm-3740") && !two->isEnabled(), "not offered for a format with no double-sided disc");
            CHECK(nd.selectFormat("rm-qd") && two->isEnabled() && !two->isChecked(), "offered for rm-qd, unticked");
            CHECK(!nd.format().separateSides && nd.format().physHeads == 1, "unticked: a single-sided disc");
            two->setChecked(true);
            Cpm::Format g = nd.format();
            CHECK(g.separateSides && g.physHeads == 2 && g.cylinders == 80, "ticked: two sides of 80 cylinders, a disc on each");
            nd.selectFormat("ibm-3740");
            CHECK(!two->isChecked(), "choosing a format with no double-sided disc unticks it");
            CHECK(nd.selectFormat("rm-sd") && two->isEnabled(), "offered for rm-sd (single density, issue #6)");
            two->setChecked(true);
            g = nd.format();
            CHECK(g.separateSides && g.physHeads == 2 && g.cylinders == 40 && g.t0sectrk == 0, "rm-sd ticked: two sides of 40 cylinders, every track alike");
            two->setChecked(false);
        }
        Cpm::Format ds = *Cpm::findFormat("rm-qd");
        ds.separateSides = true; ds.heads = 2; ds.derived = false;
        CHECK(ds.derive(&err), err);
        for (dw::device::Kind k : {dw::device::Kind::Imd, dw::device::Kind::Raw}) {
            const QString p = wd + (k == dw::device::Kind::Imd ? "/rmds.imd" : "/rmds.img");
            MainWindow R;
            R.show();
            CHECK(R.newImage(p, k, ds, false, QString()), "new double-sided rm-qd disc");
            CHECK(R.document()->sides() == 2 && R.writable(0), "two filesystems, writable");
            QFile::remove(wd + "/side1.txt");
            QFile f1(wd + "/side1.txt"); f1.open(QIODevice::WriteOnly); f1.write("on the second side\r\n"); f1.close();
            CHECK(V(R, 0).files().isEmpty() && V(R, 1).files().isEmpty(), "both sides empty");
            CHECK(V(R, 1).addFile(0, "SIDE1.TXT", "on the second side\r\n", 0, QDateTime(), false, &err), "a file on side 1: " + err);
            CHECK(V(R, 0).files().isEmpty() && V(R, 1).files().size() == 1, "side 0 untouched by it");
            CHECK(R.save(), "save");
            MainWindow R2;
            CHECK(R2.openFile(p), "reopen it");
            CHECK(R2.document()->sides() == 2 && V(R2, 0).files().isEmpty() && V(R2, 1).files().size() == 1, "reopened: a disc on each side, the file on side 1");
        }
    }

    printf("== the system tracks: the label, the System window, Extract and the archive\n");
    {
        qputenv("XDG_DATA_HOME", (wd + "/data").toLocal8Bit());
        QDir(wd + "/data").removeRecursively();
        const QString p = wd + "/system.imd";
        MainWindow R;
        R.show();
        CHECK(R.newImage(p, dw::device::Kind::Imd, *Cpm::findFormat("ibm-3740"), false, QString()), "a new disc");
        auto *label = R.findChild<QToolButton *>("system");
        const auto item = [&R] {
            for (QAction *x : R.findChildren<QAction *>()) if (x->text() == "&System...") return x;
            return static_cast<QAction *>(nullptr);
        };
        CHECK(label && label->isVisible() && label->text() == "System: none" && item() && item()->isEnabled(),
              "a new disc: System: none");
        CHECK(R.document()->container().write(0, 0, 3, "Not a system disc", &err), err);
        R.refresh();
        CHECK(label->text() == "System: other", "something on the system tracks: " + label->text());
        const Cpm::Format f = V(R).format();
        const Cpm::System s = Cpm::readSystem(R.document()->container(), f);
        CHECK(s.state == Cpm::System::Other && s.bdos.isEmpty() && Cpm::systemFiles(s, "a.b.imd").size() == 1 &&
              Cpm::systemFiles(s, "a.b.imd")[0].first == "a.b-system.bin", "only the whole tracks to extract");
        CHECK(Cpm::archiveSystem(R.document()->container(), f, s, "One", "a note", &err), "kept: " + err);
        CHECK(Cpm::sameArchivedSystem(R.document()->container(), f, s, Cpm::archivedSystems()) == "One",
              "known to be there, with the change not saved yet");
        CHECK(QFile::rename(Cpm::systemArchive() + "/One.imd", Cpm::systemArchive() + "/Two.imd") &&
              Cpm::sameArchivedSystem(R.document()->container(), f, s, Cpm::archivedSystems()) == "Two",
                  "and when its file is renamed by hand");
        dw::device::Container c;
        CHECK(c.open(Cpm::systemArchive() + "/Two.imd", &err) && c.cylinders() == 2 &&
              c.comment().contains("Note: a note"), "its two tracks, and the note");
        CHECK(Cpm::archivedSystemPath("a/b", &err).isEmpty() && Cpm::archivedSystemPath(" ", &err).isEmpty(),
              "names that can't be files");
        SystemDialog d(R.systemOf(0));
        auto *text = d.findChild<QLabel *>("system");
        auto *tree = d.findChild<QTreeWidget *>("archive");
        CHECK(text && text->text().contains("not recognised as CP/M") && text->text().contains("as &quot;Two&quot;"),
              "the window says what it is");
        CHECK(tree->topLevelItemCount() == 1 && tree->topLevelItem(0)->childCount() == 1 && !d.selected(),
              "one kept, under its system");
        QMetaObject::invokeMethod(&R, "revert", Qt::DirectConnection);
        CHECK(label->text() == "System: none", "reverted: none again");
        SystemDialog e(R.systemOf(0));
        tree = e.findChild<QTreeWidget *>("archive");
        tree->topLevelItem(0)->child(0)->setSelected(true);
        const auto greyed = [](QTreeWidget *t) {
            const QTreeWidgetItem *it = t->topLevelItem(0)->child(0);
            return it->foreground(0).color() == t->palette().color(QPalette::Disabled, QPalette::Text);
        };
        e.findChild<QCheckBox *>("fits")->setChecked(true);
        CHECK(tree->topLevelItemCount() == 1 && !greyed(tree),
              "it fits, so it is shown as usual, with only those that fit too");
        tree->topLevelItem(0)->child(0)->setSelected(true);
        CHECK(e.selected() && e.selected()->note == "a note" && e.selected()->format == "ibm-3740",
              "its note and format");
        CHECK(e.putSelected(false, &err) && label->text() == "System: other" && R.document()->dirty(),
              "put on the disc, not saved yet: " + err);
        CHECK(Cpm::sameArchivedSystem(R.document()->container(), f, Cpm::readSystem(R.document()->container(), f),
              Cpm::archivedSystems()) == "Two",
              "exactly as it was kept");
        CHECK(R.save() && R.openFile(p) && label->text() == "System: other", "saved, and there when opened again");
        auto *filter = e.findChild<QLineEdit *>("filter");
        filter->setText("nothing like it");
        CHECK(tree->topLevelItemCount() == 0, "filtered out");
        filter->setText("A NOTE");
        CHECK(tree->topLevelItemCount() == 1, "found by its note");
        const Cpm::ArchivedSystem two = Cpm::archivedSystems().value(0);
        CHECK(Cpm::editArchivedSystem(two, "Three", "another", &err) && Cpm::archivedSystems().size() == 1 &&
              Cpm::archivedSystems()[0].name == "Three" && Cpm::archivedSystems()[0].note == "another" &&
              Cpm::archivedSystems()[0].checksum == two.checksum, "another name and note, the same tracks: " + err);
        {   // someone else's ImageDisk file: only the note's line changes
            const QString theirs = Cpm::systemArchive() + "/Theirs.imd";
            QFile in(Cpm::archivedSystems()[0].path);
            CHECK(in.open(QIODevice::ReadOnly), "read");
            QByteArray b = in.readAll();
            b = "IMD 1.17: 01/02/1998 10:11:12\r\nKaypro disc, \x82 from the master\r\nsecond line\r\n" +
                b.mid(b.indexOf(char(0x1A)));
            QFile o(theirs);
            CHECK(o.open(QIODevice::WriteOnly) && o.write(b) == b.size(), "written");
            o.close();
            const auto there = [] {
                const auto all = Cpm::archivedSystems();
                for (const Cpm::ArchivedSystem &x : all) if (x.name.compare("theirs",
                    Qt::CaseInsensitive) == 0) return x;
                return Cpm::ArchivedSystem();
            };
            const QString sum = there().checksum;
            CHECK(!sum.isEmpty() && Cpm::editArchivedSystem(there(), "theirs", "mine", &err) &&
                  there().name == "theirs", "edited: " + err);
            QFile n(there().path);
            CHECK(n.open(QIODevice::ReadOnly) && n.readAll() == QByteArray(b).insert(b.indexOf(char(0x1A)),
                  "Note: mine\r\n"),
                  "its header and comment as they were, and the note");
            n.close();
            CHECK(Cpm::editArchivedSystem(there(), "theirs", "", &err) && n.open(QIODevice::ReadOnly) &&
                  n.readAll() == b &&
                  there().checksum == sum, "the note taken out: the very file it was");
            n.close();
            QVector<Cpm::ArchivedSystem> three(3);
            three[0].name = "FIRST"; three[1].name = "First"; three[2].name = "first";
            CHECK(Cpm::findArchived(three, "first") == &three[2] && !Cpm::findArchived(three, "fIRST"),
                  "the exact name before any other");
            CHECK(QFile::remove(there().path), "taken out");
        }
        {   // changed by something else and opened again: the label is worked out afresh
            Cpm::OpenedDisc other;
            CHECK(other.open(p, &err), err);
            for (int c = 0; c < 2; ++c) for (int i = 0; i < 26; ++i) other.container().write(c, 0, i, QByteArray(128,
                char(0xE5)), &err);
            CHECK(other.save(&err), "changed outside the window: " + err);
            CHECK(label->text() == "System: other" && R.openFile(p) && label->text() == "System: none",
                  "opened again: " + label->text());
        }
        const QString q = wd + "/system-dd.imd";
        MainWindow O;
        CHECK(O.newImage(q, dw::device::Kind::Imd, *Cpm::findFormat("rm-dd"), false, QString()),
              "a disc of another shape");
        SystemDialog o(O.systemOf(0));
        tree = o.findChild<QTreeWidget *>("archive");
        tree->topLevelItem(0)->child(0)->setSelected(true);
        CHECK(greyed(tree), "one that doesn't fit is grey");
        CHECK(!o.putSelected(false, &err) && o.findChild<QLabel *>("why")->text().contains("aren't the same shape"),
              "it won't go on one of another shape");
        CHECK(!Cpm::putSystem(&O.document()->container(), V(O).format(), *o.selected(), &err) &&
              !O.document()->container().hasPending(), "nor by the back door: " + err);
        o.findChild<QCheckBox *>("fits")->setChecked(true);
        CHECK(tree->topLevelItemCount() == 0, "only those that fit: none");
        SystemDialog alone{SystemDialog::Disc()};
        CHECK(alone.findChild<QTreeWidget *>("archive")->topLevelItemCount() == 1, "with no disc open, the archive");
        tree = alone.findChild<QTreeWidget *>("archive");
        tree->topLevelItem(0)->child(0)->setSelected(true);
        const auto pressDelete = [&alone](bool enter) {               // answers each question: Enter, or its own button
            QString first, byDefault;
            QTimer t;
            t.setInterval(20);
            QObject::connect(&t, &QTimer::timeout, [&] {
                auto *m = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
                if (!m) return;
                if (first.isEmpty()) { first = m->text(); byDefault = m->defaultButton() ? m->defaultButton()->text()
                    : QString(); }
                if (enter) { m->defaultButton()->click(); return; }
                for (QAbstractButton *b
                    : m->buttons()) if (m->buttonRole(b) == QMessageBox::DestructiveRole) { b->click(); return; }
            });
            t.start();
            for (QPushButton *b : alone.findChildren<QPushButton *>()) if (b->text() == "Delete...") b->click();
            return QStringList{first, byDefault};
        };
        const QStringList asked = pressDelete(true);
        CHECK(asked[0].contains("Are you sure") && asked[0].contains("Three") &&
              QString(asked[1]).remove(QChar(0x26)) == "Cancel" &&
              Cpm::archivedSystems().size() == 1, "Delete asks, and Enter doesn't delete: " + asked.join(" / "));
        pressDelete(false);
        CHECK(Cpm::archivedSystems().isEmpty() && tree->topLevelItemCount() == 0, "its own button does");
    }

    printf("== a disc whose sides are formatted differently: two CP/M discs, each in its own format\n");
    {
        const QString p = wd + "/sides-apart.imd";
        dw::device::RawLayout l;
        l.cyls = 40; l.heads = 2; l.sectrk = 16; l.seclen = 128; l.firstId = 1;
        dw::device::Container c;
        c.createBlank(dw::device::Kind::Imd, l, "two formats");
        for (int cyl = 0; cyl < 40; ++cyl) CHECK(c.reshapeTrack(cyl, 1, 10, 512, 0, 5, &err), "side 1's tracks: " + err);
        for (int side = 0; side < 2; ++side) {
            Cpm::Format f = *Cpm::findFormat(side ? "kpii" : "rm-sd");
            f.fixedHead = side;
            f.derived = false;
            const std::unique_ptr<Cpm::Store> v = Cpm::openStore(&c, f, &err);
            CHECK(v, "side opened: " + err);
            for (int i = 0; v && i < 3; ++i)
                CHECK(static_cast<Cpm::Volume *>(v.get())->addFile(0, QString("S%1F%2.TXT").arg(side).arg(i),
                          QString("side %1, file %2, some text.\r\n").arg(side).arg(i).repeated(90).toLatin1(), 0, QDateTime(), false, &err), err);
        }
        CHECK(c.saveAs(p, dw::device::Kind::Imd, &err), "made: " + err);
        MainWindow R;
        R.show();
        CHECK(R.openFile(p) && R.document()->sides() == 2, "opened with both sides: " + R.detection().why);
        CHECK(R.document()->store(0)->format().name == "rm-sd" && R.document()->store(1)->format().name == "kpii", "each in its own format");
        CHECK(V(R, 0).files().size() == 3 && V(R, 1).files().size() == 3 && R.writable(1), "both sides' files, writable");
        const QString info = R.formatInfo().join("\n");
        CHECK(info.contains("Format of side 0") && info.contains("Format of side 1") && info.contains("10 x 512"), "Disc information has both formats");
        // files with parts never written: said by Check disc and Disc information, and when one is viewed
        CHECK(R.document()->disc().validateAll().info.isEmpty(), "nothing to say of files that are whole");
        const QByteArray gap = QByteArray(1024, 'x') + QByteArray(1024, char(0xE5)) + QByteArray(1024, 'x');
        CHECK(V(R, 1).addFile(0, "GAP.TXT", gap, 0, QDateTime(), false, &err), err);
        const QStringList said = R.document()->disc().validateAll().info;
        CHECK(said.size() == 1 && said[0].startsWith("side 1: 1 file has parts that were never written: 0:GAP.TXT. "),
              "the file with a gap is named: " + said.join("; "));
        const QString box = checkSays(R);
        CHECK(box.contains("Side 1:\nNo problems found.\n1 file has parts that were never written: 0:GAP.TXT. "),
              "Check disc: " + box);
        const auto noteOf = [&R](const QString &name) {
            R.refresh();
            pump();
            Tree(R)->clearSelection();
            for (QTreeWidgetItemIterator it(Tree(R)); *it; ++it)
                if ((*it)->data(0, RoleKind).toInt() == RowFile && (*it)->data(0, RoleName).toString() == name)
                    (*it)->setSelected(true);
            QMetaObject::invokeMethod(&R, "viewSelected", Qt::DirectConnection);
            const QList<ViewerDialog *> views = R.findChildren<ViewerDialog *>();
            const QLabel *l = views.isEmpty() ? nullptr : views.last()->findChild<QLabel *>("note");
            const QString text = views.size() != 1 ? QString("no view") : l ? l->text() : QString();
            qDeleteAll(views);
            return text;
        };
        CHECK(noteOf("GAP.TXT").contains("the 1024 bytes from byte 1024 on are blank (all E5). "),
              "viewing it says where: " + noteOf("GAP.TXT"));
        CHECK(noteOf("S1F0.TXT").isEmpty(), "viewing a whole file says nothing: " + noteOf("S1F0.TXT"));
        CHECK(V(R, 1).deleteFile(0, "GAP.TXT", &err), "taken off again: " + err);
        CHECK(!checkSays(R).contains("never written") && !checkSays(R).contains("both sides"),
              "Check disc: nothing more to say");
        CHECK(V(R, 1).addFile(0, "NEW.TXT", "on side 1\r\n", 0, QDateTime(), false, &err) && R.save(), "a file added to side 1, saved: " + err);
        MainWindow R2;
        CHECK(R2.openFile(p) && R2.document()->sides() == 2 && V(R2, 0).files().size() == 3 && V(R2, 1).files().size() == 4, "reopened with the new file");
        CHECK(R2.document()->saveAs(wd + "/sides-apart.dsk", dw::device::Kind::Edsk, &err), "Save As extended DSK: " + err);
        MainWindow R3;
        CHECK(R3.openFile(wd + "/sides-apart.dsk") && R3.document()->sides() == 2 && V(R3, 1).files().size() == 4, "both sides in the copy");
        CHECK(!R3.document()->saveAs(wd + "/sides-apart.img", dw::device::Kind::Raw, &err) && !QFile::exists(wd + "/sides-apart.img"), "not as a raw image: " + err);
    }

    printf("== host files and folders\n");
    QDir().mkpath(wd + "/host/user3");
    QDir().mkpath(wd + "/host/misc");
    auto put = [&](const QString &p, const QByteArray &d) { QFile f(wd + "/host/" + p); f.open(QIODevice::WriteOnly); f.write(d); };
    put("readme.txt", "Read me first\r\n");
    put("A very long name.document", QByteArray(5000, 'x'));
    put("user3/game.com", QByteArray::fromHex("c30001") + QByteArray(2000, '\0'));
    put("misc/notes.txt", "notes\r\n");
    put("prog.inf", "PROG FFFF1900 FFFF8023\n");        // an Acorn sidecar: must be ignored
    A.importPaths({wd + "/host/readme.txt", wd + "/host/A very long name.document", wd + "/host/user3",
                   wd + "/host/misc", wd + "/host/prog.inf"}, -1);
    Cpm::Store &va = V(A);
    CHECK(va.indexOf(0, "README.TXT") >= 0, "readme.txt -> 0:README.TXT");
    CHECK(va.indexOf(0, "AVERYLON.DOC") >= 0, "a long host name becomes AVERYLON.DOC");
    CHECK(va.indexOf(3, "GAME.COM") >= 0, "a host folder called user3 puts its files in user 3");
    CHECK(va.indexOf(0, "NOTES.TXT") >= 0, "other folders are flattened into the target user");
    CHECK(va.indexOf(0, "PROG.INF") < 0, ".inf sidecars are not copied");
    CHECK(fileData(va, 0, "README.TXT") == "Read me first\r\n", "README.TXT content (exact size kept)");
    int i = va.indexOf(0, "README.TXT");
    CHECK(i >= 0 && va.files()[i].updated.isValid(), "CP/M 3 update stamp set on an added file");
    // drop onto the user 3 group
    put("drop.txt", "dropped\r\n");
    auto *m = new QMimeData;
    m->setUrls({QUrl::fromLocalFile(wd + "/host/drop.txt")});
    dropOn(Tree(A), findRow(Tree(A), RowUser, 3), m);
    pump();
    CHECK(va.indexOf(3, "DROP.TXT") >= 0, "a file dropped on the User 3 row lands in user 3");
    delete m;

    printf("== attributes and users\n");
    CHECK(va.setAttrs(3, "GAME.COM", Cpm::AttrRO | Cpm::AttrSYS, &err), "set R/O SYS on GAME.COM");
    CHECK(va.rename(0, "NOTES.TXT", 7, "NOTES.TXT", &err), "move NOTES.TXT to user 7");
    A.refresh();
    QString e2;
    CHECK(!A.deleteFiles({ItemOf(0, 3, "GAME.COM")}, &e2), "deleting a read-only file is refused: " + e2);
    CHECK(A.save(), "save disc A");
    CHECK(!A.document()->container().hasPending(), "nothing pending after the save");

    printf("== dragging between windows (real drag events)\n");
    Tree(A)->clearSelection();
    findRow(Tree(A), RowUser, 3)->setSelected(true);                 // the whole of user 3
    findRow(Tree(A), RowFile, 0, "README.TXT")->setSelected(true);
    QMimeData *dm = Tree(A)->makeMime(Tree(A)->selectedItems());
    CHECK(dm && DropTree::fromThisProcess(dm), "the drag carries this program's private format");
    dropOn(Tree(B), findRow(Tree(B), RowRoot, -1), dm);             // onto the root: users are kept
    pump();
    Cpm::Store &vb = V(B);
    CHECK(vb.indexOf(3, "GAME.COM") >= 0 && vb.indexOf(3, "DROP.TXT") >= 0 && vb.indexOf(0, "README.TXT") >= 0,
          "files copied with their user numbers");
    int g = vb.indexOf(3, "GAME.COM");
    CHECK(g >= 0 && (vb.files()[g].attrs & (Cpm::AttrRO | Cpm::AttrSYS)) == (Cpm::AttrRO | Cpm::AttrSYS), "attributes copied");
    CHECK(fileData(vb, 3, "GAME.COM") == fileData(va, 3, "GAME.COM"), "content copied exactly");
    CHECK(fileData(vb, 0, "README.TXT") == "Read me first\r\n", "exact size survives a CP/M 2.2 disc too");
    delete dm;
    // dropping again onto user 5 puts copies in user 5
    Tree(A)->clearSelection();
    findRow(Tree(A), RowFile, 0, "README.TXT")->setSelected(true);
    dm = Tree(A)->makeMime(Tree(A)->selectedItems());
    findRow(Tree(B), RowRoot, -1)->setExpanded(true);
    dropOn(Tree(B), findRow(Tree(B), RowUser, 3), dm);
    pump();
    CHECK(vb.indexOf(3, "README.TXT") >= 0, "a drop on the User 3 row overrides the source's user");
    delete dm;

    printf("== dragging out: files and retro-files JSON\n");
    Tree(A)->clearSelection();
    findRow(Tree(A), RowRoot, -1)->setSelected(true);                 // everything
    QMimeData *out = Tree(A)->makeMime(Tree(A)->selectedItems());
    QByteArray json = out->data(RetroFiles::MimeType);
    QList<QUrl> urls = out->urls();
    QJsonObject o = QJsonDocument::fromJson(json).object();
    CHECK(o["format"].toString() == "retro-files" && o["version"].toInt() == 1, "retro-files version 1 document");
    CHECK(o["source"].toObject()["filesystem"].toString() == "cpm", "source filesystem is cpm");
    CHECK(o["generator"].toString() == "CP/M Disk Wrangler", "generator");
    int nItems = o["items"].toArray().size();
    CHECK(nItems == va.files().size(), QString("one item per file (%1)").arg(nItems));
    CHECK(urls.size() == va.files().size(), "text/uri-list lists the files");
    bool userOk = false, sizeOk = true;
    for (const QJsonValue &v : o["items"].toArray()) {
        QJsonObject it = v.toObject();
        QJsonObject c = it["attributes"].toObject()["cpm"].toObject();
        if (it["name"].toString() == "GAME.COM")
            userOk = c["user"].toInt() == 3 && c["readonly"].toBool() && c["system"].toBool() && !c["archive"].toBool();
        QFile f(QUrl(o["base"].toString()).toLocalFile() + "/" + it["path"].toString());
        if (f.size() != qint64(it["size"].toDouble())) sizeOk = false;
    }
    CHECK(userOk, "GAME.COM carries user 3, readonly and system in the cpm namespace");
    CHECK(sizeOk, "every listed file exists at its stated size");
    // the drag's folder goes when this program exits (as the format says): keep a copy for interop_adw
    QString keep = wd + "/outfiles";
    QDir().mkpath(keep);
    QString base = QUrl(o["base"].toString()).toLocalFile();
    for (const QString &n : QDir(base).entryList(QDir::Files)) QFile::copy(base + "/" + n, keep + "/" + n);
    o["base"] = QUrl::fromLocalFile(keep).toString();
    QFile jf(wd + "/out.json");
    jf.open(QIODevice::WriteOnly);
    jf.write(QJsonDocument(o).toJson());
    jf.close();
    delete out;

    printf("== a retro-files drop from another program (not this process)\n");
    MainWindow C;
    C.show();
    CHECK(C.newImage(wd + "/c.img", dw::device::Kind::Raw, *Cpm::findFormat("kpiv"), false, QString()), "new Kaypro 4 raw disc");
    auto *rm = new QMimeData;
    rm->setData(RetroFiles::MimeType, json);
    dropOn(Tree(C), findRow(Tree(C), RowRoot, -1), rm);
    pump();
    CHECK(V(C).indexOf(3, "GAME.COM") >= 0 && V(C).indexOf(7, "NOTES.TXT") >= 0, "JSON drop keeps user numbers");
    delete rm;
    if (!adwDir.isEmpty()) {
        printf("== drops made by Acorn Disk Wrangler's own code\n");
        for (const QString &n : {"adfs", "dfs", "fat"}) {
            QFile f(adwDir + "/" + n + ".json");
            CHECK(f.open(QIODevice::ReadOnly) && C.importRetroFiles(f.readAll(), -1), "import " + n + ".json");
        }
        Cpm::Store &vc = V(C);
        int e = vc.indexOf(0, "ELITE");
        CHECK(e >= 0 && (vc.files()[e].attrs & Cpm::AttrRO), "ADFS Elite (locked) -> 0:ELITE, read-only");
        CHECK(vc.indexOf(0, "README") >= 0, "ADFS directory Games flattened: README");
        CHECK(vc.indexOf(0, "BOOT") >= 0 && vc.indexOf(0, "PROG") >= 0, "DFS $.BOOT and A.PROG lose their directory letters");
        int p = vc.indexOf(0, "PROG");
        CHECK(p >= 0 && (vc.files()[p].attrs & Cpm::AttrRO), "locked DFS file -> read-only");
        int ae = vc.indexOf(0, "AUTOEXEC.BAT");
        CHECK(ae >= 0 && (vc.files()[ae].attrs & (Cpm::AttrRO | Cpm::AttrSYS | Cpm::AttrARC)) == (Cpm::AttrRO | Cpm::AttrSYS | Cpm::AttrARC),
              "DOS R S A -> CP/M R/O SYS ARC");
        CHECK(fileData(vc, 0, "AUTOEXEC.BAT") == "ECHO HI\r\n", "DOS file content and exact size");
    }
    CHECK(C.save(), "save the Kaypro disc");

    printf("== names holding %%1 and %%2: the format dialog's list and the question before replacing\n");
    {
        MainWindow P;
        const Cpm::Format ibm = *Cpm::findFormat("ibm-3740");
        CHECK(P.newImage(wd + "/percent.img", dw::device::Kind::Raw, ibm, false, QString()), "new disc");
        const QString hp = wd + "/host/a%1%2.txt";
        { QFile f(hp); f.open(QIODevice::WriteOnly); f.write("percent"); }
        P.importPaths({hp}, -1);
        P.rescoreReadings();
        FormatDialog fd(&P.document()->container(), P.detection(), 0, true, &P);
        QString listed;
        for (QPlainTextEdit *e : fd.findChildren<QPlainTextEdit *>()) listed += e->toPlainText();
        CHECK(listed.contains("\n   0:A%1%2.TXT           7 -"), "the format dialog lists A%1%2.TXT: " + listed);
        QString question;
        QTimer t;
        QObject::connect(&t, &QTimer::timeout, [&] {
            auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!box) return;
            if (question.isEmpty()) question = box->text();
            box->close();
        });
        t.start(50);
        MainWindow::autoAnswer = false;
        P.importPaths({hp}, -1);
        MainWindow::autoAnswer = true;
        t.stop();
        CHECK(question == "A%1%2.TXT already exists in user 0. Replace it?", "the question: " + question);
    }

    printf("== a format chosen by hand for a raw disc kept side after side\n");
    {
        MainWindow Z;
        QVector<QByteArray> tracks;
        const Cpm::Format &z80 = *Cpm::findFormat("acorn-z80");
        CHECK(Z.newImage(wd + "/zi.img", dw::device::Kind::Raw, z80, false, QString()), "new Acorn Z80 raw disc");
        Z.importPaths({wd + "/host/readme.txt"}, -1);
        const int n = V(Z).files().size();
        CHECK(n > 0 && Z.save(), "add a file and save");
        QFile f(wd + "/zi.img");
        CHECK(f.open(QIODevice::ReadOnly), "read it back");
        while (!f.atEnd()) tracks << f.read(2560);
        QFile o(wd + "/zs.img");
        CHECK(o.open(QIODevice::WriteOnly), "the same disc, side 0 then side 1");
        for (int side = 0; side < 2; ++side) for (int t = side; t < tracks.size(); t += 2) o.write(tracks[t]);
        o.close();
        MainWindow S;
        CHECK(S.openFile(wd + "/zs.img") && V(S).files().size() == n, "it opens with the same files");
        FormatDialog fd(&S.document()->container(), S.detection(), 0, false, &S);
        QString err;
        CHECK(fd.tryDiskdef(z80.toDiskdef(), &err) && fd.chosen().files == n && fd.chosen().badEntries == 0,
              QString("its format chosen by hand reads its files (%1 of %2) ").arg(fd.chosen().files).arg(n) + err);
        CHECK(fd.chosen().raw.sideBySide, "side after side, as the file is");
        CHECK(S.useFormat(fd.chosen(), true) && V(S).files().size() == n && S.writable(0),
              "and the window uses that reading");
    }

    printf("== the order of a raw image's sides: New disc image, reopened, and the format window\n");
    {
        NewDiscDialog nd;
        const auto findCombo = [](QWidget &d, const QString &item) {
            for (QComboBox *c : d.findChildren<QComboBox *>()) for (int i = 0; i < c->count(); ++i) if (c->itemText(i).startsWith(item)) return c;
            return static_cast<QComboBox *>(nullptr);
        };
        QComboBox *sides = findCombo(nd, "Usual for this format"), *kind = findCombo(nd, "Raw sector image");
        QCheckBox *two = nullptr;
        for (QCheckBox *c : nd.findChildren<QCheckBox *>()) if (c->text().startsWith("Double-sided")) two = c;
        CHECK(sides && kind && two, "the new-disc dialog offers the order of the sides");
        CHECK(nd.selectFormat("kpiv") && !sides->isEnabled(), "but not for an ImageDisk file, which records it");
        kind->setCurrentIndex(kind->findText("Raw sector image (.IMG)"));
        CHECK(sides->isEnabled() && sides->currentText().endsWith("sides in turn"), "usual for a Kaypro: " + sides->currentText());
        sides->setCurrentIndex(2);
        CHECK(nd.rawSides() == Cpm::RawSides::Sequential, "side 0, then side 1 chosen");
        CHECK(nd.selectFormat("rm-dd") && !sides->isEnabled() && nd.rawSides() == Cpm::RawSides::Auto, "a one-sided disc has no order");
        two->setChecked(true);
        CHECK(sides->isEnabled() && sides->currentIndex() == 0 && sides->currentText().endsWith("side 0, then side 1"),
              "another format goes back to its usual order: " + sides->currentText());
        nd.show();
        pump();
        nd.grab().save(wd + "/shots/new-disc-sides.png");
        nd.hide();

        const Cpm::Format &kp = *Cpm::findFormat("kpiv");
        const QString path = wd + "/sides.img";
        const auto sequential = [](MainWindow &w) { return w.document()->container().rawLayout().sideBySide; };
        MainWindow N;
        CHECK(N.newImage(path, dw::device::Kind::Raw, kp, false, QString(), Cpm::Track0Raw::Own, Cpm::RawSides::Sequential) && sequential(N),
              "a new Kaypro disc, side 0 then side 1");
        MainWindow R;
        CHECK(R.openFile(path) && sequential(R) && R.writable(0), "still empty, it opens again as it was made");
        const auto bytes = [](const QString &p) { QFile f(p); return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray(); };
        R.importPaths({wd + "/host/readme.txt"}, -1);
        CHECK(R.save() && R.saveAs(wd + "/sides-same.img", dw::device::Kind::Raw) && sequential(R) && bytes(wd + "/sides-same.img") == bytes(path),
              "saved as another raw file, it keeps its order");
        R.document()->setRawSides(Cpm::RawSides::Interleaved);                  // as Save As's other raw kind does
        CHECK(R.saveAs(wd + "/sides-turn.img", dw::device::Kind::Raw) && !sequential(R) && V(R).files().size() == 1 &&
                  bytes(wd + "/sides-turn.img") != bytes(path), "saved in the other order, its file is there");
        CHECK(R.saveAs(wd + "/sides.imd", dw::device::Kind::Imd) && V(R).files().size() == 1, "and as ImageDisk");

        CHECK(N.newImage(path, dw::device::Kind::Raw, kp, false, QString()) && !sequential(N), "made again in the usual order");
        MainWindow S;
        CHECK(S.openFile(path) && !sequential(S), "opens so: the order chosen before is forgotten");
        FormatDialog fd(&S.document()->container(), S.detection(), 0, true, &S);
        QComboBox *order = findCombo(fd, "Work it out");
        QString err;
        CHECK(order && order->isEnabled(), "the format window asks for the order of a raw image's sides");
        order->setCurrentIndex(2);
        CHECK(fd.tryDiskdef(kp.toDiskdef(), &err) && fd.chosen().raw.sideBySide, "said to be side 0, then side 1, it is read so " + err);
        fd.show();
        pump();
        fd.grab().save(wd + "/shots/format-sides.png");
        CHECK(S.useFormat(fd.chosen(), true) && sequential(S), "the window uses it");
        MainWindow T;
        CHECK(T.openFile(path) && sequential(T), "and remembers it for the file");
    }

    printf("== format dialog on a disc made here and filled since (Acorn Z80: side 1 runs back)\n");
    {
        MainWindow Z;
        CHECK(Z.newImage(wd + "/z.img", dw::device::Kind::Raw, *Cpm::findFormat("acorn-z80"), false, QString()), "new Acorn Z80 raw disc");
        Z.importPaths({wd + "/host/readme.txt"}, -1);
        int n = V(Z).files().size();
        CHECK(n > 0 && Z.save(), "add a file and save");
        CHECK(Z.detection().ranked.first().files == 0, "the reading was scored when the disc was empty");
        Z.rescoreReadings();
        CHECK(Z.detection().ranked.first().files == n, QString("scored again it lists the files (%1 of %2)").arg(Z.detection().ranked.first().files).arg(n));
        FormatDialog fd(&Z.document()->container(), Z.detection(), 0, true, &Z);
        {   // "How scoring works": the help covers the search, the tie-breaks and the Sharp inversion
            QPushButton *help = nullptr;
            for (QPushButton *b : fd.findChildren<QPushButton *>()) if (b->text().contains("How scoring works")) help = b;
            CHECK(help, "the format dialog has a How scoring works button");
            QString text;
            QTimer t;
            QObject::connect(&t, &QTimer::timeout, [&] {
                QWidget *m = QApplication::activeModalWidget();
                if (m && m != &fd) {
                    if (auto *tb = m->findChild<QTextBrowser *>()) {
                        text = tb->toPlainText();
                        m->resize(640, 900);
                        pump();
                        m->grab().save(wd + "/shots/scoring-help.png");
                    }
                    m->close();
                }
            });
            t.start(100);
            if (help) help->click();
            t.stop();
            for (const char *want : {"Where the layouts come from", "When as many files look right", "outback", "inverted", "never-written"})
                CHECK(text.contains(want), QString("the scoring help mentions: %1").arg(want));
        }
        QSpinBox *heads = nullptr;
        QComboBox *order = nullptr;
        QPushButton *tryBtn = nullptr;
        for (QFormLayout *fl : fd.findChildren<QFormLayout *>())
            for (int r = 0; r < fl->rowCount(); ++r) {
                QLayoutItem *li = fl->itemAt(r, QFormLayout::LabelRole), *fi = fl->itemAt(r, QFormLayout::FieldRole);
                auto *lab = li ? qobject_cast<QLabel *>(li->widget()) : nullptr;
                if (lab && lab->text() == "Sides" && fi && fi->layout()) {
                    heads = qobject_cast<QSpinBox *>(fi->layout()->itemAt(0)->widget());
                    order = qobject_cast<QComboBox *>(fi->layout()->itemAt(2)->widget());
                }
            }
        for (QPushButton *b : fd.findChildren<QPushButton *>()) if (b->text() == "Try these settings") tryBtn = b;
        CHECK(heads && order && tryBtn, "found the hand-made format form");
        if (heads && order && tryBtn) {
            heads->setValue(1);
            tryBtn->click();
            CHECK(fd.chosen().files == 0 && order->currentText() == "outback", "one side: nothing read, the side order shown is kept");
            heads->setValue(2);
            tryBtn->click();
            CHECK(fd.chosen().files == n, QString("back to two sides: the files again (%1)").arg(fd.chosen().files));
        }
    }

    printf("== read-only rules\n");
    printf("== system tracks of their own shapes (systrack): New disc image, and the format window keeps them\n");
    {
        NewDiscDialog nd;
        QComboBox *kind = nullptr;
        for (QComboBox *c : nd.findChildren<QComboBox *>()) if (c->findText("Raw sector image (.IMG)") >= 0) kind = c;
        QCheckBox *pad = nullptr;
        for (QCheckBox *c : nd.findChildren<QCheckBox *>()) if (c->text().startsWith("Pad ")) pad = c;
        CHECK(kind && pad && nd.selectFormat("rm-dd") && pad->text().contains("track 0"), "one odd track: track 0 is padded");
        CHECK(!nd.selectFormat("atr8000-ds") && nd.selectFormat("epson-qx10") && pad->text().contains("system tracks"),
              "the QX-10 is offered, the ATR8000's boot disc isn't: " + pad->text());
        kind->setCurrentIndex(kind->findText("Raw sector image (.IMG)"));
        CHECK(pad->isEnabled(), "its system tracks can be padded in a raw image");
        shot(&nd, wd + "/shots/new-disc-systracks.png");

        const Cpm::Format &qx = *Cpm::findFormat("epson-qx10");
        const QString path = wd + "/qx.img";
        MainWindow Q;
        CHECK(Q.newImage(path, dw::device::Kind::Raw, qx, false, QString()) && QFileInfo(path).size() == 405504, "a raw QX-10 disc, its tracks at their own size");
        Q.importPaths({wd + "/host/readme.txt"}, -1);
        CHECK(Q.save() && Q.saveAs(wd + "/qx.imd", dw::device::Kind::Imd) && V(Q).files().size() == 1, "saved as ImageDisk with its file");
        const dw::device::Container &c = Q.document()->container();
        CHECK(c.sectorCount(1, 1) == 16 && c.sectorCount(2, 0) == 10, "two cylinders of 16 sectors, then 10");

        FormatDialog fd(&Q.document()->container(), Q.detection(), 0, true, &Q);
        QString err;
        CHECK(fd.tryDiskdef(qx.toDiskdef(), &err) && fd.chosen().fmt.sysTracks.size() == 1, "its diskdef is read with them " + err);
        QLabel *text = nullptr;
        for (QLabel *l : fd.findChildren<QLabel *>()) if (l->text() == "cylinders 0-1: 16 x 256 MFM") text = l;
        QPushButton *tryBtn = nullptr;
        for (QPushButton *b : fd.findChildren<QPushButton *>()) if (b->text() == "Try these settings") tryBtn = b;
        CHECK(text && tryBtn, "the form shows the system tracks");
        if (text && tryBtn) {
            shot(&fd, wd + "/shots/format-systracks.png");
            tryBtn->click();
            CHECK(fd.chosen().fmt.sysTracks.size() == 1, "trying the form keeps them");
            QSpinBox *t0 = nullptr;
            for (QSpinBox *b : fd.findChildren<QSpinBox *>()) if (b->specialValueText() == "like the others") t0 = b;
            CHECK(t0 && t0->value() == 16, "track 0's row has its shape");
            if (t0) t0->setValue(0);
            CHECK(text->text().isEmpty(), "changing track 0's row by hand replaces them");
            for (QSpinBox *b : fd.findChildren<QSpinBox *>()) if (b->value() == 4) b->setValue(6);      // (boot tracks: no known format's layout)
            tryBtn->click();
            CHECK(fd.chosen().fmt.boottrk == 6 && !fd.chosen().fmt.hasOwnTracks(), "and the reading has none");
        }
    }

    if (a.size() >= 2) {
        QFile::copy(a[1], wd + "/osborne.imd");
        MainWindow D;
        CHECK(D.openFile(wd + "/osborne.imd"), "open a real Osborne single-density IMD");
        CHECK(V(D).format().name == "osb1sssd" && D.writable(0), "detected as osb1sssd and writable: " + D.readOnlyReason(0));
        shot(&D, wd + "/shots/osborne.png");
        // try a wrong format by hand in the format dialog: the reading is different and not writable
        FormatDialog fd(&D.document()->container(), D.detection(), 0, false, &D);
        CHECK(fd.tryDiskdef("diskdef wrong\n seclen 256\n tracks 40\n sectrk 10\n blocksize 2048\n maxdir 64\n skew 0\n boottrk 3\nend\n", &err),
              "the format dialog evaluates a hand-made format");
        Detect::Candidate wrong = fd.chosen();
        CHECK(wrong.score() < D.detection().ranked.first().score(), QString("the hand-made (no skew) reading scores lower (%1 vs %2)")
              .arg(wrong.score()).arg(D.detection().ranked.first().score()));
        CHECK(D.useFormat(wrong, false) && !D.writable(0), "reading with an unconfirmed format is read-only");
        CHECK(D.useFormat(D.detection().ranked.first(), true) && D.writable(0), "back to the detected format");
        shot(&fd, wd + "/shots/formatdialog.png");
        // the form's "Last block (DSM)" (issue #8): a reading's dsm fills it, trying the form keeps it, and empty
        // ("from the tracks") gives the tracks' count again. 40 tracks x 10 x 256, 3 boot tracks, 2K blocks: DSM 45.
        CHECK(fd.tryDiskdef("diskdef short\n seclen 256\n tracks 40\n sectrk 10\n blocksize 2048\n maxdir 64\n skew 0\n boottrk 3\n dsm 40\nend\n", &err)
                  && fd.chosen().fmt.dsm == 40, "a hand-made diskdef with dsm 40 is read with 41 blocks");
        QSpinBox *dsm = nullptr;
        QPushButton *tryBtn = nullptr;
        for (QFormLayout *fl : fd.findChildren<QFormLayout *>())
            for (int r = 0; r < fl->rowCount(); ++r) {
                QLayoutItem *li = fl->itemAt(r, QFormLayout::LabelRole), *fi = fl->itemAt(r, QFormLayout::FieldRole);
                auto *lab = li ? qobject_cast<QLabel *>(li->widget()) : nullptr;
                if (lab && lab->text() == "Last block (DSM)" && fi) dsm = qobject_cast<QSpinBox *>(fi->widget());
            }
        for (QPushButton *b : fd.findChildren<QPushButton *>()) if (b->text() == "Try these settings") tryBtn = b;
        CHECK(dsm && tryBtn, "the hand-made format form has a Last block (DSM) field");
        if (dsm && tryBtn) {
            CHECK(dsm->value() == 40, QString("the reading's dsm fills the field (%1)").arg(dsm->value()));
            shot(&fd, wd + "/shots/formatdialog-dsm.png");
            tryBtn->click();
            CHECK(fd.chosen().fmt.dsm == 40, QString("trying the form keeps it (dsm %1)").arg(fd.chosen().fmt.dsm));
            dsm->setValue(0);
            CHECK(dsm->text() == "from the tracks", "empty reads \"from the tracks\": " + dsm->text());
            tryBtn->click();
            CHECK(fd.chosen().fmt.dsm == 45, QString("empty: the tracks' count (dsm %1)").arg(fd.chosen().fmt.dsm));
        }
    }
    if (a.size() >= 3) {
        MainWindow T;
        CHECK(T.openFile(a[2]), "open a TeleDisk image");
        CHECK(!T.writable(0) && T.readOnlyReason(0).contains("TeleDisk"), "TeleDisk is read-only: " + T.readOnlyReason(0));
        int before = V(T).files().size();
        T.importPaths({wd + "/host/readme.txt"}, -1);
        CHECK(V(T).files().size() == before && !T.document()->container().hasPending(), "adding to a read-only disc does nothing");
        CHECK(T.saveAs(wd + "/fromtd0.imd", dw::device::Kind::Imd), "Save As ImageDisk from TeleDisk");
        MainWindow T2;
        CHECK(T2.openFile(wd + "/fromtd0.imd") && V(T2).files().size() == before, "the converted image reads the same files");
        CHECK(T2.writable(0), "and is writable: " + T2.readOnlyReason(0));
    }
    if (!rmImage.isEmpty()) {
        printf("== a Research Machines raw image: FM track 0 on each side, a disc on each side\n");
        QFile::copy(rmImage, wd + "/rm.img");
        QFile orig(rmImage);
        orig.open(QIODevice::ReadOnly);
        QByteArray before = orig.readAll();
        MainWindow R;
        R.show();
        auto *om = new QMimeData;
        om->setUrls({QUrl::fromLocalFile(wd + "/rm.img")});
        QDragEnterEvent enter(QPoint(50, 50), Qt::CopyAction, om, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(Tree(R)->viewport(), &enter);
        CHECK(enter.isAccepted(), "an empty window accepts a dropped image");
        QDragMoveEvent mv(QPoint(50, 50), Qt::CopyAction, om, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(Tree(R)->viewport(), &mv);
        QDropEvent dr(QPoint(50, 50), Qt::CopyAction, om, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(Tree(R)->viewport(), &dr);
        pump();
        delete om;
        CHECK(R.document()->container().isOpen() && R.document()->container().path() == wd + "/rm.img", "dropping the image on the empty window opens it");
        CHECK(R.document()->sides() == 2 && V(R, 0).format().name == "rm-qd", QString("two sides of rm-qd (%1 sides, %2)").arg(R.document()->sides()).arg(V(R, 0).format().name));
        CHECK(R.writable(0), "writable: " + R.readOnlyReason(0));
        CHECK(Tree(R)->topLevelItemCount() == 2, "a root row per side");
        int n0 = V(R, 0).files().size(), n1 = V(R, 1).files().size();
        put("rmnote.txt", "added to side 1\r\n");
        auto *rmm = new QMimeData;
        rmm->setUrls({QUrl::fromLocalFile(wd + "/host/rmnote.txt")});
        dropOn(Tree(R), findRow(Tree(R), RowRoot, -1) ? Tree(R)->topLevelItem(1) : nullptr, rmm);
        delete rmm;
        CHECK(V(R, 1).indexOf(0, "RMNOTE.TXT") >= 0 && V(R, 0).indexOf(0, "RMNOTE.TXT") < 0, "a file dropped on side 1 goes to side 1 only");
        // drag BASIC.COM from side 0 onto side 1 in the same window
        Tree(R)->clearSelection();
        QTreeWidgetItem *basic = nullptr;
        for (QTreeWidgetItem *it : Tree(R)->findItems("BASIC.COM", Qt::MatchExactly | Qt::MatchRecursive))
            if (it->data(0, RoleSide).toInt() == 0) basic = it;
        CHECK(basic != nullptr, "BASIC.COM on side 0");
        if (basic) {
            basic->setSelected(true);
            QMimeData *bm = Tree(R)->makeMime(Tree(R)->selectedItems());
            dropOn(Tree(R), Tree(R)->topLevelItem(1), bm);
            delete bm;
            pump();
            CHECK(V(R, 1).indexOf(0, "BASIC.COM") >= 0 && fileData(V(R, 1), 0, "BASIC.COM") == fileData(V(R, 0), 0, "BASIC.COM"),
                  "BASIC.COM copied from side 0 to side 1 within the window");
        }
        CHECK(V(R, 0).files().size() == n0, "side 0 unchanged");
        CHECK(R.save(), "save");
        QFile after(wd + "/rm.img");
        after.open(QIODevice::ReadOnly);
        QByteArray b = after.readAll();
        const int side = 2048 + 79 * 4608;
        CHECK(b.size() == before.size(), "the file is still 732160 bytes");
        CHECK(b.left(2048) == before.left(2048) && b.mid(side, 2048) == before.mid(side, 2048), "both FM track 0s unchanged");
        CHECK(b.left(side) == before.left(side), "side 0 byte-identical (nothing was written to it)");
        MainWindow R2;
        CHECK(R2.openFile(wd + "/rm.img") && R2.document()->sides() == 2 && V(R2, 1).files().size() == n1 + 2, "reopened: side 1 has the two new files");
        shot(&R2, wd + "/shots/rm.png");
    }
    printf("== Torch CP/N: a new disc, files in, a paste from another disc, saved and reopened\n");
    {
        MainWindow T;
        T.show();
        QString tp = wd + "/torch.dsd";
        CHECK(T.newImage(tp, dw::device::Kind::Raw, *Cpm::findFormat("torch-cpn"), false, QString()), "new Torch CP/N disc");
        CHECK(T.writable(0) && V(T).format().torch, "the new Torch disc is writable");
        T.importPaths({wd + "/host/readme.txt", wd + "/host/user3"}, -1);
        CHECK(V(T).indexOf(0, "README.TXT") >= 0 && V(T).indexOf(3, "GAME.COM") >= 0, "host files added, user3 folder into user 3");
        QAction *label = nullptr;
        for (QAction *x : T.findChildren<QAction *>()) if (x->text() == "Disc &label...") label = x;
        CHECK(label && !label->isEnabled(), "Torch discs have no label: Disc label is off");
        Tree(B)->clearSelection();
        findRow(Tree(B), RowFile, 0, "README.TXT")->setSelected(true);
        QMetaObject::invokeMethod(&B, "copySelected", Qt::DirectConnection);
        QString e2;
        CHECK(T.deleteFiles({ItemOf(0, 0, "README.TXT")}, &e2), "delete README.TXT from the Torch disc: " + e2);
        Tree(T)->clearSelection();
        QMetaObject::invokeMethod(&T, "paste", Qt::DirectConnection);
        CHECK(V(T).indexOf(0, "README.TXT") >= 0, "pasted from the IBM 3740 disc onto the Torch disc");
        CHECK(V(T).check().ok(), "the Torch disc checks clean: " + V(T).check().errors.join("; "));
        CHECK(T.save(), "saved");
        MainWindow T2;
        CHECK(T2.openFile(tp) && V(T2).format().torch && T2.writable(0), "reopened by detection as Torch CP/N, writable");
        CHECK(V(T2).files().size() == 2, QString("2 files after reopening (README.TXT, 3:GAME.COM), %1 found").arg(V(T2).files().size()));
        QMetaObject::invokeMethod(&T2, "discInfo", Qt::DirectConnection);      // autoAnswer: no dialog, just no crash
        shot(&T2, wd + "/shots/torch.png");
    }

    printf("== menus and buttons: the same order as Acorn Disk Wrangler's\n");
    {   // (Acorn Disk Wrangler has a few more items in between; with them taken out, both list the same things in the same order)
        QStringList edit, buttons, common;
        for (QAction *mm : A.menuBar()->actions())
            if (mm->menu() && mm->text() == "&Edit")
                for (QAction *x : mm->menu()->actions()) edit << (x->isSeparator() ? QString("-") : x->text().remove('&'));
        for (QToolBar *tb : A.findChildren<QToolBar *>()) for (QPushButton *b : tb->findChildren<QPushButton *>()) buttons << b->text();
        printf("  Edit: %s\n  buttons: %s\n", qPrintable(edit.join(" | ")), qPrintable(buttons.join(" | ")));
        CHECK(edit == QStringList({"View (text / hex)", "Extract to folder...", "-", "Add files...", "-", "Copy", "Paste", "-",
                                   "Rename...", "Properties (attributes, user)...", "Delete", "Undelete...", "-", "Disc label..."}), "the Edit menu's order");
        QStringList bar;
        for (QAction *mm : A.menuBar()->actions()) if (mm->menu()) bar << mm->text().remove('&');
        CHECK(bar == QStringList({"File", "Edit", "View", "Tools", "Help"}), "the menu bar: File, Edit, View, Tools, Help (core v1.8.0): " + bar.join(" "));
        CHECK(buttons == QStringList({"View", "Extract", "Add files", "Rename", "Properties", "Delete", "Format"}), "the buttons' order");
        for (const QString &b : buttons) if (b != "Format") common << b;
        CHECK(common == QStringList({"View", "Extract", "Add files", "Rename", "Properties", "Delete"}), "the buttons both programs have, in the same order");
    }

    printf("== the disc map and Clear unused space (series map-cpm)\n");
    {
        using Act = dw::ui::DiscWindow::Act;
        QStringList tools;
        for (QAction *mm : A.menuBar()->actions())
            if (mm->menu() && mm->text() == "&Tools")
                for (QAction *x : mm->menu()->actions()) tools << (x->isSeparator() ? QString("-") : x->text().remove('&'));
        CHECK(tools.mid(0, 3) == QStringList({"Check disc", "Disc map...", "Clear unused space..."}),
              "Tools: Check disc, then Disc map... and Clear unused space... (as in Acorn and FLEX Disk Wrangler)");
        auto count = [](const dw::fs::UsageMap &m, dw::fs::Use u) { int n = 0; for (const dw::fs::UsageCell &c : m.cells) if (c.use == u) ++n; return n; };
        auto ownerOf = [](const dw::fs::UsageMap &m, const dw::fs::Path &p) { for (int i = 0; i < m.owners.size(); ++i) if (m.owners[i].path == p) return i; return -1; };
        auto mapOf = [](MainWindow &w) { w.action(Act::DiscMap)->trigger(); pump(); return w.discMapWindow(); };
        auto clearFromMap = [](dw::ui::DiscMapWindow *m) {
            const bool before = dw::ui::DiscWindow::autoAnswer;
            dw::ui::DiscWindow::autoAnswer = true;
            QPushButton *clear = nullptr;
            for (QPushButton *b : m->findChildren<QPushButton *>()) if (b->text().startsWith("Clear unused")) clear = b;
            if (clear && clear->isEnabled()) clear->click();
            pump();
            dw::ui::DiscWindow::autoAnswer = before;
            return clear != nullptr;
        };
        auto notFill = [](MainWindow &w, const dw::fs::UsageMap &m) {
            int n = 0;
            for (int i = 0; i < m.cells.size(); ++i)
                if (dw::fs::useIsFree(m.cells[i].use)) {
                    QByteArray b;
                    w.document()->disc().sectorBytes(m, i, &b);
                    if (b.count(char(0xE5)) != b.size()) ++n;
                }
            return n;
        };

        // CP/M: an IBM 3740 disc, two files added, one deleted (E5 in byte 0, the rest of its entry kept, as ERA does)
        MainWindow M;
        M.show();
        CHECK(M.newImage(wd + "/map.img", dw::device::Kind::Raw, *Cpm::findFormat("ibm-3740"), false, QString()), "new IBM 3740 disc for the map");
        M.importPaths({wd + "/host/readme.txt", wd + "/host/user3"}, -1);
        const QByteArray readme = fileData(V(M), 0, "README.TXT");
        QString e;
        CHECK(M.deleteFiles({ItemOf(0, 3, "GAME.COM")}, &e), "3:GAME.COM deleted: " + e);
        dw::ui::DiscMapWindow *m = mapOf(M);
        CHECK(m && m->isVisible() && M.action(Act::DiscMap)->isEnabled() && M.action(Act::ClearUnused)->isEnabled(), "the map opens");
        if (m) {
            const dw::fs::UsageMap &mp = m->map();
            printf("  %d cells, %d tracks; system %d, directory %d, file %d, deleted %d, free %d\n", int(mp.cells.size()), int(mp.tracks.size()),
                   count(mp, dw::fs::Use::System), count(mp, dw::fs::Use::Directory), count(mp, dw::fs::Use::File),
                   count(mp, dw::fs::Use::Deleted), count(mp, dw::fs::Use::FreeBlank));
            CHECK(mp.tracks.size() == 77 && mp.cells.size() == 77 * 26 && mp.tracks[0].ids.value(0) == 1 && mp.notes.isEmpty() && mp.conflicts == 0,
                  "77 tracks of 26 sectors, IDs from 1, nothing left unsaid");
            CHECK(count(mp, dw::fs::Use::System) == 52 && count(mp, dw::fs::Use::Directory) == 16 && count(mp, dw::fs::Use::Outside) == 6,
                  "the two boot tracks, the directory's two blocks, and the 6 sectors after the last whole block outside");
            const int del = ownerOf(mp, dw::fs::Path({"?", "GAME.COM"})), rd = ownerOf(mp, dw::fs::Path({"user 0", "README.TXT"}));
            CHECK(del >= 0 && mp.owners[del].deleted && count(mp, dw::fs::Use::Deleted) > 0, "the deleted GAME.COM's blocks shown as a deleted file (its user unknown)");
            CHECK(rd >= 0 && mp.units.value(0) == "block", "README.TXT owns its blocks; the unit is the block");
            // a file selected in the window is picked out; a click on a cell of it selects it
            Tree(M)->clearSelection();
            findRow(Tree(M), RowFile, 0, "README.TXT")->setSelected(true);
            pump();
            CHECK(m->grid()->highlight().size() == 1 && m->grid()->highlight().contains(rd), "README.TXT selected: its cells picked out on the map");
            int cell = -1;
            for (int i = 0; i < mp.cells.size() && cell < 0; ++i) if (mp.cells[i].owner == rd) cell = i;
            Tree(M)->clearSelection();
            pump();
            m->showCell(cell);
            emit m->grid()->ownerClicked(rd);
            pump();
            CHECK(M.selectedFiles().size() == 1 && M.selectedFiles()[0].path == dw::fs::Path({"user 0", "README.TXT"}), "a click on its cell selects README.TXT");
            CHECK(m->detailText().contains("README.TXT") && m->detailText().contains("Block\n"), "the sector's details name the file and its block");
            shot(m, wd + "/shots/map.png");
            CHECK(clearFromMap(m), "Clear unused space from the map's button");
            const dw::fs::UsageMap &after = m->map();
            CHECK(M.document()->dirty() && count(after, dw::fs::Use::Deleted) == 0 && count(after, dw::fs::Use::FreeData) == 0 && notFill(M, after) == 0,
                  "cleared: no deleted file left, every free sector E5");
            auto *cv = dynamic_cast<Cpm::Volume *>(&V(M));
            int left = 0;
            if (cv) for (const QByteArray &x : cv->directory()) if (quint8(x[0]) == 0xE5 && x != QByteArray(32, char(0xE5))) ++left;
            CHECK(cv && left == 0 && fileData(V(M), 0, "README.TXT") == readme && V(M).check().ok(), "the deleted entry is E5 throughout; README.TXT the same");
            m->close();
            pump();
        }

        // a hard disc (z80pack-hd, 32640 sectors of 128 bytes in tracks of 128): drawn as a strip, its runs listed
        {
            MainWindow H;
            H.show();
            CHECK(H.newImage(wd + "/maphd.img", dw::device::Kind::Raw, *Cpm::findFormat("z80pack-hd"), false, QString()), "new z80pack-hd hard disc");
            H.importPaths({wd + "/host/readme.txt", wd + "/host/user3"}, -1);
            CHECK(H.deleteFiles({ItemOf(0, 3, "GAME.COM")}, &e), "3:GAME.COM deleted from the hard disc: " + e);
            dw::ui::DiscMapWindow *hm = mapOf(H);
            CHECK(hm != nullptr, "the hard disc's map opens");
            if (hm) {
                const dw::fs::UsageMap &mp = hm->map();
                const int rd = ownerOf(mp, dw::fs::Path({"user 0", "README.TXT"})), del = ownerOf(mp, dw::fs::Path({"?", "GAME.COM"}));
                bool fileRun = false, delRun = false;
                for (const dw::fs::UsageRun &r : hm->runs()) { fileRun |= r.owner == rd && r.use == dw::fs::Use::File; delRun |= r.owner == del && r.use == dw::fs::Use::Deleted; }
                printf("  %d cells, %d runs, %d strip rows\n", int(mp.cells.size()), int(hm->runs().size()), hm->grid()->rows());
                CHECK(mp.cells.size() == 32640 && mp.cells.size() > dw::ui::DiscMapGrid::MaxCells && hm->runsList()->topLevelItemCount() == hm->runs().size() &&
                      fileRun && delRun && mp.conflicts == 0, "drawn as runs: README.TXT's and the deleted GAME.COM's among them");
                if (hm->runs().size() > 2) {
                    hm->runsList()->setCurrentItem(hm->runsList()->topLevelItem(1));
                    CHECK(hm->grid()->current() == hm->runs()[1].first, "a row of the runs list goes to its first sector");
                }
                hm->close();
                pump();
            }
        }

        // Torch CP/N: a deleted file's index address is gone; its old index sector, still free, finds its data
        MainWindow T;
        T.show();
        CHECK(T.newImage(wd + "/map.dsd", dw::device::Kind::Raw, *Cpm::findFormat("torch-cpn"), false, QString()), "new Torch CP/N disc for the map");
        T.importPaths({wd + "/host/readme.txt", wd + "/host/user3"}, -1);
        const QByteArray treadme = fileData(V(T), 0, "README.TXT");
        const int gameSectors = V(T).files()[V(T).indexOf(3, "GAME.COM")].blocks;
        CHECK(T.deleteFiles({ItemOf(0, 3, "GAME.COM")}, &e), "3:GAME.COM deleted from the Torch disc: " + e);
        m = mapOf(T);
        CHECK(m != nullptr, "the Torch disc's map opens");
        if (m) {
            const dw::fs::UsageMap &mp = m->map();
            const int del = ownerOf(mp, dw::fs::Path({"user 3", "GAME.COM"}));
            CHECK(count(mp, dw::fs::Use::Directory) == 16 && count(mp, dw::fs::Use::Map) == 2 && count(mp, dw::fs::Use::System) == 2 &&
                  mp.cells.size() == 1600 && mp.units.value(0) == "sector", "Torch: 16 directory sectors, the map's 2, the formatter's 2; 1600 sectors");
            CHECK(del >= 0 && mp.owners[del].deleted && mp.owners[del].label == "3:GAME.COM (deleted)" && count(mp, dw::fs::Use::Deleted) == gameSectors,
                  QString("the deleted 3:GAME.COM found by its old index sector: %1 sectors (%2 expected)").arg(count(mp, dw::fs::Use::Deleted)).arg(gameSectors));
            CHECK(clearFromMap(m), "cleared from the map's button");
            const dw::fs::UsageMap &after = m->map();
            auto *tv = dynamic_cast<Torch::Fs *>(&V(T));
            int left = 0;
            // (before a live entry it keeps its FFFF mark, the rest zeroed; after the last one, all zero)
            if (tv) for (const QByteArray &x : tv->directory()) if (Torch::entryIsDeleted(x) && x.mid(2).count('\0') != Torch::EntrySize - 2) ++left;
            CHECK(count(after, dw::fs::Use::Deleted) == 0 && count(after, dw::fs::Use::FreeData) == 0 && notFill(T, after) == 0 && tv && left == 0 &&
                  fileData(V(T), 0, "README.TXT") == treadme && V(T).check().ok(), "cleared: every free sector E5, the deleted entry never used, README.TXT the same");
            m->close();
            pump();
        }
    }

    printf("== undelete (series undelete): View > Show deleted files, Edit > Undelete, the map's button\n");
    {
        using Act = dw::ui::DiscWindow::Act;
        QString e;
        auto deletedRows = [](MainWindow &w) {
            QVector<QTreeWidgetItem *> out;
            QList<QTreeWidgetItem *> q;
            for (int i = 0; i < Tree(w)->topLevelItemCount(); ++i) q << Tree(w)->topLevelItem(i);
            while (!q.isEmpty()) {
                QTreeWidgetItem *it = q.takeFirst();
                if (it->data(0, RoleKind).toInt() == RowDeleted) out << it;
                for (int i = 0; i < it->childCount(); ++i) q << it->child(i);
            }
            return out;
        };
        auto choose = [](MainWindow &w, QTreeWidgetItem *it) {
            Tree(w)->clearSelection();
            it->setSelected(true);
            Tree(w)->setCurrentItem(it);
            pump();
        };
        QStringList view;
        for (QAction *mm : A.menuBar()->actions())
            if (mm->menu() && mm->text() == "&View")
                for (QAction *x : mm->menu()->actions()) view << x->text().remove('&');
        CHECK(view == QStringList({"Show deleted files"}), "View: Show deleted files");
        MainWindow U;
        U.show();
        CHECK(U.newImage(wd + "/undel.imd", dw::device::Kind::Imd, *Cpm::findFormat("ibm-3740"), false, QString()), "new IBM 3740 disc for undelete");
        U.importPaths({wd + "/host/readme.txt", wd + "/host/user3"}, -1);
        CHECK(U.save(), "saved with README.TXT and 3:GAME.COM");
        const QByteArray game = fileData(V(U), 3, "GAME.COM"), readme = fileData(V(U), 0, "README.TXT");
        CHECK(U.deleteFiles({ItemOf(0, 3, "GAME.COM")}, &e) && U.save(), "3:GAME.COM deleted, saved: " + e);
        QAction *show = U.action(Act::ShowDeleted), *und = U.action(Act::Undelete);
        CHECK(show && und && show->isEnabled() && !show->isChecked() && !und->isEnabled() && deletedRows(U).isEmpty(),
              "Show deleted files off: no deleted rows; Undelete greyed");
        if (show && und) {
            show->trigger();
            pump();
            QVector<QTreeWidgetItem *> rows = deletedRows(U);
            CHECK(rows.size() == 1 && rows[0]->text(0) == "?:GAME.COM  (deleted)" && rows[0]->parent() && rows[0]->parent()->data(0, RoleKind).toInt() == RowRoot &&
                      rows[0]->toolTip(0) == "Deleted: it can be undeleted" && rows[0]->font(0).italic(),
                  QString("on: GAME.COM greyed under the disc (its user number is lost), %1").arg(rows.size() ? rows[0]->toolTip(0) : QString()));
            shot(&U, wd + "/shots/undelete_rows.png");
            if (!rows.isEmpty()) {
                choose(U, rows[0]);
                CHECK(und->isEnabled() && !U.action(Act::Delete)->isEnabled() && U.action(Act::Extract)->isEnabled(),
                      "chosen: Undelete and Extract enabled; Delete not (it is no file)");
                QTemporaryDir td;            // Extract: that file alone, the disc unchanged (deliberate change 25)
                chooseFolder(td.path());
                U.action(Act::Extract)->trigger();
                pump();
                const QStringList got = QDir(td.path()).entryList(QDir::Files);
                QFile f(td.path() + "/game.com");
                CHECK(got == QStringList("game.com") && f.open(QIODevice::ReadOnly) && f.readAll() == game &&
                          !U.document()->dirty() && V(U).indexOf(0, "GAME.COM") < 0,
                      "Extract: the deleted file and no other, its bytes: " + got.join(","));
                und->trigger();          // autoAnswer: the dialog's offer, user 0
                pump();
                CHECK(V(U).indexOf(0, "GAME.COM") >= 0 && fileData(V(U), 0, "GAME.COM").left(game.size()) == game && V(U).check().ok() &&
                          U.document()->dirty(), "restored as 0:GAME.COM (user 0 offered), the same bytes, staged");
                CHECK(deletedRows(U).isEmpty(), "no deleted row left");
                U.action(Act::Revert)->trigger();
                pump();
                CHECK(V(U).indexOf(0, "GAME.COM") < 0 && !U.document()->dirty() && deletedRows(U).size() == 1, "Revert: deleted again");
            }
            // the map: a deleted file's sector offers Undelete
            U.action(Act::DiscMap)->trigger();
            pump();
            dw::ui::DiscMapWindow *m = U.discMapWindow();
            int cell = -1;
            if (m)
                for (int i = 0; i < m->map().cells.size() && cell < 0; ++i) {
                    const int o = m->map().cells[i].owner;
                    if (o >= 0 && m->map().owners[o].path == dw::fs::Path({"?", "GAME.COM"})) cell = i;
                }
            CHECK(m && cell >= 0, "the map shows ?:GAME.COM");
            if (m && cell >= 0) {
                m->showCell(cell);
                CHECK(m->undeleteShown(), "its sector: an Undelete button");
                m->requestUndelete();
                pump();
                CHECK(V(U).indexOf(0, "GAME.COM") >= 0 && fileData(V(U), 0, "GAME.COM").left(game.size()) == game, "undeleted from the map");
                m->close();
                pump();
            }
            CHECK(U.save(), "saved");
            MainWindow U2;
            CHECK(U2.openFile(wd + "/undel.imd") && fileData(V(U2), 0, "GAME.COM").left(game.size()) == game &&
                      fileData(V(U2), 0, "README.TXT") == readme && V(U2).check().ok(), "reopened: GAME.COM and README.TXT read the same");
            // one whose blocks have been used again: refused, why said, nothing changed
            // (a new file takes the first free slot: README.TXT's, before GAME.COM's, so GAME.COM's entry stays)
            CHECK(U.deleteFiles({ItemOf(0, 0, "README.TXT"), ItemOf(0, 0, "GAME.COM")}, &e), "README.TXT and GAME.COM deleted: " + e);
            CHECK(V(U).addFile(1, "TAKER.BIN", QByteArray(2000, 't'), 0, QDateTime(), false, &e), "a new file takes README.TXT's slot and their blocks: " + e);
            U.refresh();
            rows = deletedRows(U);
            CHECK(rows.size() == 1 && rows[0]->toolTip(0).startsWith("Deleted: it can't be undeleted: ") && rows[0]->toolTip(0).contains("now part of 1:TAKER.BIN"),
                  "its row says why: " + (rows.isEmpty() ? QString() : rows[0]->toolTip(0)));
            if (!rows.isEmpty()) {
                const dw::device::Container::Snapshot snap = U.document()->disc().container()->snapshot();
                choose(U, rows[0]);
                und->trigger();
                pump();
                CHECK(U.document()->disc().container()->snapshot() == snap && V(U).indexOf(0, "GAME.COM") < 0, "Undelete refused it; nothing changed");
            }
            show->trigger();
            pump();
            CHECK(deletedRows(U).isEmpty(), "Show deleted files off again: the rows go");
        }

        // Torch CP/N: the user number is kept; offered when one old index sector fits
        MainWindow T;
        T.show();
        CHECK(T.newImage(wd + "/undel.dsd", dw::device::Kind::Raw, *Cpm::findFormat("torch-cpn"), false, QString()), "new Torch CP/N disc for undelete");
        T.importPaths({wd + "/host/readme.txt", wd + "/host/user3"}, -1);
        const QByteArray tgame = fileData(V(T), 3, "GAME.COM");
        CHECK(T.deleteFiles({ItemOf(0, 3, "GAME.COM")}, &e), "3:GAME.COM deleted: " + e);
        T.action(Act::ShowDeleted)->trigger();
        pump();
        QVector<QTreeWidgetItem *> trows = deletedRows(T);
        CHECK(trows.size() == 1 && trows[0]->text(0) == "3:GAME.COM  (deleted)" && trows[0]->parent() &&
                  trows[0]->parent()->data(0, RoleKind).toInt() == RowRoot && trows[0]->toolTip(0) == "Deleted: it can be undeleted",
              "Torch: 3:GAME.COM under the disc (its user kept), can be undeleted");
        if (!trows.isEmpty()) {
            choose(T, trows[0]);
            T.action(Act::Undelete)->trigger();
            pump();
            CHECK(fileData(V(T), 3, "GAME.COM") == tgame && V(T).check().ok(), "Torch: restored as 3:GAME.COM, the same bytes, the disc checks");
        }
    }

    printf("== copy and paste, with the platform's keys\n");
    {
        auto key = [](MainWindow *w, QKeySequence::StandardKey k) {
            w->activateWindow(); QTest::qWaitForWindowActive(w); Tree(*w)->setFocus(); pump();
            QTest::keySequence(Tree(*w), QKeySequence(k)); pump();
        };
        QClipboard *cb = QApplication::clipboard();
        int ia = V(A).indexOf(0, "AVERYLON.DOC");
        CHECK(ia >= 0 && V(B).indexOf(0, "AVERYLON.DOC") < 0, "0:AVERYLON.DOC is on disc A, not on B");
        QByteArray doc = fileData(V(A), 0, "AVERYLON.DOC");
        Tree(A)->clearSelection();
        findRow(Tree(A), RowFile, 0, "AVERYLON.DOC")->setSelected(true);
        key(&A, QKeySequence::Copy);       // the tree's own Ctrl+C (a row's text) must not get it
        const QMimeData *cm = cb->mimeData();
        CHECK(cm && cm->hasFormat(DW_MIME_CLIP) && cm->hasFormat(RetroFiles::MimeType) && cm->hasUrls() &&
              cm->hasFormat("x-special/gnome-copied-files"), "Ctrl+C puts the files on the clipboard");
        // what was copied is kept: delete it from A, then paste into B
        QString e;
        CHECK(A.deleteFiles({ItemOf(0, 0, "AVERYLON.DOC")}, &e), "delete the copied file from disc A: " + e);
        A.refresh();
        Tree(B)->clearSelection();
        findRow(Tree(B), RowUser, 3)->setSelected(true);
        key(&B, QKeySequence::Paste);
        CHECK(fileData(V(B), 3, "AVERYLON.DOC") == doc, "Ctrl+V pastes it into disc B, into the selected User 3, unchanged");
        Tree(B)->clearSelection();
        // files copied in a file manager: a URL list, or GNOME Files' own list (nothing selected: user 0)
        auto *u = new QMimeData;
        u->setUrls({QUrl::fromLocalFile(wd + "/host/misc/notes.txt")});
        cb->setMimeData(u);
        pump();
        QMetaObject::invokeMethod(&B, "paste", Qt::DirectConnection);
        CHECK(fileData(V(B), 0, "NOTES.TXT") == "notes\r\n", "a file copied in a file manager is pasted");
        auto *g = new QMimeData;
        g->setData("x-special/gnome-copied-files", "copy\n" + QUrl::fromLocalFile(wd + "/host/drop.txt").toEncoded());
        cb->setMimeData(g);
        pump();
        QMetaObject::invokeMethod(&B, "paste", Qt::DirectConnection);
        CHECK(fileData(V(B), 0, "DROP.TXT") == "dropped\r\n", "GNOME Files' list is pasted");
        // copied here, pasted in a file manager: the files are written when it asks, as for a drag
        Tree(B)->clearSelection();
        findRow(Tree(B), RowFile, 3, "AVERYLON.DOC")->setSelected(true);
        QMetaObject::invokeMethod(&B, "copySelected", Qt::DirectConnection);
        QList<QUrl> urls = cb->mimeData() ? cb->mimeData()->urls() : QList<QUrl>();
        QFile out(urls.value(0).toLocalFile());
        CHECK(urls.size() == 1 && QFileInfo(out).fileName() == "averylon.doc" && out.open(QIODevice::ReadOnly) && out.readAll() == doc,
              "a file manager gets averylon.doc (lower case, as Extract writes it) when it asks: " + QFileInfo(out).fileName());
        CHECK(cb->mimeData()->data("x-special/gnome-copied-files").startsWith("copy\nfile://"), "... and GNOME's list of it");
    }

    printf("== national character sets\n");
    {
        MainWindow N;
        CHECK(N.newImage(wd + "/nat.imd", dw::device::Kind::Imd, *Cpm::findFormat("ibm-3740"), false, QString()), "new disc for the character set test");
        CHECK(N.natId() == "ascii", "a new disc starts on plain ASCII");
        N.setNat("dk-no", false);
        QDir().mkpath(wd + "/host/nat");
        { QFile f(wd + "/host/nat/" + QString::fromUtf8("br\xC3\xB8" "d.txt")); f.open(QIODevice::WriteOnly); f.write("m\xC3\xA6lk\r\n"); }
        N.importPaths({wd + "/host/nat/" + QString::fromUtf8("br\xC3\xB8" "d.txt")}, -1);
        CHECK(V(N).indexOf(0, "BR\\D.TXT") >= 0, "brød.txt is stored as BR\\D.TXT with Danish chosen");
        N.setNat("ascii", false);
        QDir().mkpath(wd + "/host/nat2");
        { QFile f(wd + "/host/nat2/" + QString::fromUtf8("br\xC3\xB8" "e.txt")); f.open(QIODevice::WriteOnly); f.write("x\r\n"); }
        N.importPaths({wd + "/host/nat2/" + QString::fromUtf8("br\xC3\xB8" "e.txt")}, -1);
        CHECK(V(N).indexOf(0, "BR-E.TXT") >= 0, "without a set the same sort of name becomes BR-E.TXT as before");
        CHECK(V(N).indexOf(0, "BR\\D.TXT") >= 0, "the earlier file is untouched");
        N.setNat("dk-no", false);
        // retro-files: a name travels as the disc holds it; only the host file takes the national letters
        {
            Tree(N)->clearSelection();
            findRow(Tree(N), RowRoot, -1)->setSelected(true);
            QMimeData *dm = Tree(N)->makeMime(Tree(N)->selectedItems());
            QByteArray dj = dm->data(RetroFiles::MimeType);
            QList<QUrl> du = dm->urls();
            bool rawName = false, hostName = false;
            QString hostPath;
            for (const QJsonValue &v : QJsonDocument::fromJson(dj).object()["items"].toArray()) {
                QJsonObject it = v.toObject();
                if (it["name"].toString() == "BR\\D.TXT") {
                    rawName = true;
                    hostName = it["path"].toString() == QString::fromUtf8("br\xC3\xB8" "d.txt");
                    hostPath = it["path"].toString();
                }
            }
            CHECK(rawName, "retro-files name is BR\\D.TXT, unconverted");
            CHECK(hostName, "...while the file written to the host is brød.txt (" + hostPath + ")");
            CHECK(!du.isEmpty(), "dragged files listed");
            MainWindow P;                                       // a disc using plain ASCII
            CHECK(P.newImage(wd + "/natp.imd", dw::device::Kind::Imd, *Cpm::findFormat("ibm-3740"), false, QString()), "an ASCII disc to drop on");
            CHECK(P.importRetroFiles(dj, -1), "drop on the ASCII disc");
            CHECK(V(P).indexOf(0, "BR\\D.TXT") >= 0, "a name moved between CP/M discs stays exactly as it was");
            MainWindow Q;
            CHECK(Q.newImage(wd + "/natq.imd", dw::device::Kind::Imd, *Cpm::findFormat("ibm-3740"), false, QString()), "a Swedish disc to drop on");
            Q.setNat("se-fi", false);
            CHECK(Q.importRetroFiles(dj, -1) && V(Q).indexOf(0, "BR\\D.TXT") >= 0, "...and the same on a disc with another set chosen");
            delete dm;
        }
        // dropping a host file whose name has letters ASCII can't hold offers the national set (answered here by a timer)
        {
            MainWindow H;
            CHECK(H.newImage(wd + "/nath.imd", dw::device::Kind::Imd, *Cpm::findFormat("rm-dd"), false, QString()), "an RM disc to drop a Danish name on");
            QDir().mkpath(wd + "/host/nat3");
            const QString hp = wd + "/host/nat3/" + QString::fromUtf8("l\xC3\xB8nsedd.l");
            { QFile f(hp); f.open(QIODevice::WriteOnly); f.write("x"); }
            bool asked = false, offered = false;
            QTimer t;
            QObject::connect(&t, &QTimer::timeout, [&] {
                QWidget *m = QApplication::activeModalWidget();
                if (auto *box = qobject_cast<QMessageBox *>(m)) {
                    asked = true;
                    for (QAbstractButton *b : box->buttons()) if (b->text().startsWith("Choose")) { b->click(); break; }
                } else if (auto *d = qobject_cast<Nat::Dialog *>(m)) {
                    offered = d->chosen() == "dk-no";
                    d->accept();
                }
            });
            t.start(50);
            MainWindow::autoAnswer = false;
            {   // as a file manager drags it: a text/uri-list dropped on the tree
                auto *um = new QMimeData;
                um->setUrls({QUrl::fromLocalFile(hp)});
                H.show();
                dropOn(Tree(H), findRow(Tree(H), RowRoot, -1), um);
                for (int i = 0; i < 40 && V(H).files().isEmpty(); ++i) { QTest::qWait(50); pump(); }
                delete um;
            }
            MainWindow::autoAnswer = true;
            t.stop();
            CHECK(asked && offered, "it asked, and offered Danish/Norwegian as the likely set");
            CHECK(H.natId() == "dk-no" && V(H).indexOf(0, "L\\NSEDD.L") >= 0, "lønsedd.l comes onto the disc as L\\NSEDD.L");
        }
        // Tools > Allow lower-case file names: off for a new disc, so names are made upper case; on, they keep their case
        {
            MainWindow L;
            CHECK(L.newImage(wd + "/natl.imd", dw::device::Kind::Imd, *Cpm::findFormat("ibm-3740"), false, QString()), "a disc for lower-case names");
            L.setNat("dk-no", false);
            CHECK(!L.lowerNames(), "lower-case names are not allowed on a new disc");
            QDir().mkpath(wd + "/host/low");
            const QString lp = wd + "/host/low/" + QString::fromUtf8("l\xC3\xB8nsedde.l");
            { QFile f(lp); f.open(QIODevice::WriteOnly); f.write("again"); }
            MainWindow::autoAnswer = true;
            L.importPaths({lp}, -1, 0);
            CHECK(V(L).indexOf(0, "L\\NSEDDE.L") >= 0 && V(L).indexOf(0, "l|nsedde.l") < 0, "unticked: lønsedde.l becomes L\\NSEDDE.L");
            L.setLowerNames(true, false);
            L.importPaths({lp}, -1, 0);
            CHECK(V(L).indexOf(0, "l|nsedde.l") >= 0 && V(L).files().size() == 2, "ticked: lønsedde.l is written as l|nsedde.l, in lower case");
            QString e;
            CHECK(V(L).rename(0, "l|nsedde.l", 0, "l|nsede2.l", &e) && V(L).indexOf(0, "l|nsede2.l") >= 0, "a rename keeps lower case when allowed: " + e);
            CHECK(V(L).rename(0, "l|nsede2.l", 0, "l|nsedde.l", &e), "...and back: " + e);
            Tree(L)->clearSelection();
            findRow(Tree(L), RowRoot, -1)->setSelected(true);
            QMimeData *lm = Tree(L)->makeMime(Tree(L)->selectedItems());
            QByteArray lj = lm->data(RetroFiles::MimeType);
            bool lowName = false, lowPath = false;
            for (const QJsonValue &v : QJsonDocument::fromJson(lj).object()["items"].toArray())
                if (v.toObject()["name"].toString() == "l|nsedde.l") { lowName = true; lowPath = v.toObject()["path"].toString().startsWith(QString::fromUtf8("l\xC3\xB8nsedde")); }   // (L\\NSEDDE.L is on the disc too, so this may be lønsedde_1.l)
            CHECK(lowName && lowPath, "dragged out: name l|nsedde.l, host file lønsedde.l");
            delete lm;
            shot(&L, wd + "/shots/lowercase.png");
            L.resize(430, 300); pump(); L.grab().save(wd + "/shots/narrow.png");
            CHECK(L.save(), "save the disc with a lower-case name");
            MainWindow L2;
            CHECK(L2.openFile(wd + "/natl.imd") && L2.lowerNames(), "reopened: ticked automatically because a name is lower case");
            L2.setLowerNames(false, true);
            MainWindow L3;
            CHECK(L3.openFile(wd + "/natl.imd") && !L3.lowerNames(), "an untick is remembered for that disc");
            L3.setLowerNames(true, true);
            MainWindow L4;
            CHECK(L4.openFile(wd + "/natl.imd") && L4.lowerNames(), "...and so is ticking it again");
            QAction *act = nullptr;
            for (QAction *x : L4.findChildren<QAction *>()) if (x->text().contains("lower-case file names")) act = x;
            CHECK(act && act->isCheckable() && act->isChecked(), "the Tools menu has the ticked 'Allow lower-case file names'");
            QToolButton *nb4 = nullptr;
            for (QToolButton *b : L4.findChildren<QToolButton *>()) if (b->text().startsWith("Names:")) nb4 = b;
            CHECK(nb4 && nb4->text().contains("any case"), "the status bar button says names keep their case (lower case is allowed on this disc): " + (nb4 ? nb4->text() : QString()));
            QMenu *nm = nb4 ? nb4->menu() : nullptr;
            bool hasLower = false, hasSet = false;
            if (nm) for (QAction *x : nm->actions()) { hasLower |= x == act; hasSet |= x->text().contains("Character set"); }
            CHECK(hasLower && hasSet, "its menu has the lower-case option and the character set dialog");
            if (act && nb4) { act->trigger(); CHECK(!L4.lowerNames() && nb4->text().contains("upper case"), "unticking it changes the setting and the button's text"); }
        }
        // two names that differ only in case, written to the host and dropped back
        {
            QVector<dw::TransferItem> xi;
            auto mk = [&](const QString &name, const QString &host) {
                dw::TransferItem x; x.name = name; x.hostName = host; x.sourceFs = "cpm"; x.data = "z";
                QJsonObject a; a["user"] = 0; x.attrs["cpm"] = a;
                return x;
            };
            xi << mk("L\\NSEDDE.L", QString::fromUtf8("L\xC3\x98NSEDDE.L")) << mk("l|nsedde.l", QString::fromUtf8("l\xC3\xB8nsedde.l")) << mk("PLAIN.TXT", "PLAIN.TXT");
            QDir().mkpath(wd + "/host/out");
            QStringList top, errs;
            QJsonArray ja;
            dw::xfer::writeHost(xi, wd + "/host/out", RetroFiles::CpmPolicy(false, false), &top, &ja, &errs);
            QDir od(wd + "/host/out");
            const QStringList got = od.entryList(QDir::Files, QDir::Name);
            const bool sensitive = got.size() == 3 && got.contains(QString::fromUtf8("l\xC3\xB8nsedde.l")) && got.contains(QString::fromUtf8("L\xC3\x98NSEDDE.L"));
            printf("  host file names: %s\n", qPrintable(got.join(" | ")));
            CHECK(errs.isEmpty() && got.contains("plain.txt") && got.contains(QString::fromUtf8("l\xC3\xB8nsedde.l")), "the lower-case name keeps its case; an upper-case name with no clash is lower-cased");
            CHECK(sensitive || got.contains(QString::fromUtf8("L\xC3\x98NSEDDE_2.L")), "the upper-case one keeps its case too, and gets _2 only if the host can't tell them apart");
            // dropped back with the suffix the host needed
            MainWindow B2;
            CHECK(B2.newImage(wd + "/natsuf.imd", dw::device::Kind::Imd, *Cpm::findFormat("ibm-3740"), false, QString()), "a disc for the dropped-back names");
            B2.setNat("dk-no", false);
            B2.setLowerNames(true, false);
            const QString p1 = wd + "/host/out/" + QString::fromUtf8("l\xC3\xB8nsedde.l");
            QDir().mkpath(wd + "/host/out2");
            { QFile f(p1); QFile g(wd + "/host/out2/" + QString::fromUtf8("l\xC3\xB8nsedde.l")); f.copy(g.fileName()); }
            { QFile f(wd + "/host/out2/" + QString::fromUtf8("L\xC3\x98NSEDDE_2.L")); f.open(QIODevice::WriteOnly); f.write("z"); }
            { QFile f(wd + "/host/out2/foo_1.txt"); f.open(QIODevice::WriteOnly); f.write("z"); }
            MainWindow::autoAnswer = true;
            B2.importPaths({wd + "/host/out2/" + QString::fromUtf8("l\xC3\xB8nsedde.l"), wd + "/host/out2/" + QString::fromUtf8("L\xC3\x98NSEDDE_2.L"), wd + "/host/out2/foo_1.txt"}, -1, 0);
            CHECK(V(B2).indexOf(0, "l|nsedde.l") >= 0 && V(B2).indexOf(0, "L\\NSEDDE.L") >= 0, "the _2 is taken off again and the case kept: l|nsedde.l and L\\NSEDDE.L");
            CHECK(V(B2).indexOf(0, "foo-1.txt") >= 0, "a real foo_1.txt is left alone (becomes foo-1.txt)");
        }
        N.setNat("dk-no", true);
        {
            QToolButton *nb = nullptr;
            for (QToolButton *b : N.findChildren<QToolButton *>()) if (b->text().startsWith("Names:")) nb = b;
            {   // the character set dialog: the list is as wide as its entries, the preview takes the rest
                QVector<const Cpm::Store *> vs{&V(N)};
                Nat::Dialog dlg(vs, "dk-no");
                shot(&dlg, wd + "/shots/natdialog.png");
                QListWidget *lw = dlg.findChild<QListWidget *>();
                CHECK(lw && lw->width() < 340 && lw->horizontalScrollBar()->maximum() == 0, "character set list fits its entries, no sideways scrolling");
            }
            {   // adding lønsedde.l: the dialog names the likely set, selects it, and previews the name on the disc
                QVector<const Cpm::Store *> vs{&V(N)};
                Nat::Dialog dlg(vs, "ascii", nullptr, {QString::fromUtf8("l\xC3\xB8nsedde.l")});
                QListWidget *lw = dlg.findChild<QListWidget *>();
                QPlainTextEdit *pv = dlg.findChild<QPlainTextEdit *>();
                CHECK(dlg.chosen() == "dk-no" && lw && lw->currentItem()->text().startsWith("Danish"), "the letter ø selects Danish/Norwegian");
                CHECK(pv && pv->toPlainText().contains("L\\NSEDDE.L") && pv->toPlainText().contains(QString::fromUtf8("L\xC3\x98NSEDDE.L")),
                      "the preview shows lønsedde.l written as L\\NSEDDE.L and shown as LØNSEDDE.L");
            }
            CHECK(nb && nb->text().contains("Danish"), "the status bar says which character set is in use: " + (nb ? nb->text() : QString("(missing)")));
        }
        shot(&N, wd + "/shots/nat.png");
        CHECK(N.save(), "save");
        MainWindow N2;
        CHECK(N2.openFile(wd + "/nat.imd"), "reopen it");
        CHECK(N2.natId() == "dk-no", "the choice is remembered for that disc");
        N2.setNat("ascii", true);
        MainWindow N3;
        CHECK(N3.openFile(wd + "/nat.imd") && N3.natId() == "ascii", "choosing ASCII again forgets it");
    }

    printf("== file dialog filters match upper-case names too\n");
    CHECK(dw::anyCase("*.imd *.dsk") == "*.imd *.IMD *.dsk *.DSK", "*.dsk also lists DISK.DSK: " + dw::anyCase("*.imd *.dsk"));
    CHECK(dw::anyCase("*") == "*", "a bare * is left alone");

    printf("== the status line fits its text to the width\n");
    {
        StatusLabel sl;
        sl.setVariants({"rm-dd - 0 files, 164.0 KB free of 296.0 KB", "rm-dd - 0 files, 164.0 KB free", "0 files, 164.0 KB free", "164.0 KB free"});
        const QFontMetrics fm = sl.fontMetrics();
        sl.resize(fm.horizontalAdvance("rm-dd - 0 files, 164.0 KB free of 296.0 KB") + 4, 20);
        CHECK(sl.shown() == "rm-dd - 0 files, 164.0 KB free of 296.0 KB", "wide enough: the whole text");
        sl.resize(fm.horizontalAdvance("rm-dd - 0 files, 164.0 KB free") + 4, 20);
        CHECK(sl.shown() == "rm-dd - 0 files, 164.0 KB free", "a little narrower: without the capacity");
        sl.resize(fm.horizontalAdvance("0 files, 164.0 KB free") + 4, 20);
        CHECK(sl.shown() == "0 files, 164.0 KB free", "narrower: without the format name");
        sl.resize(fm.horizontalAdvance("164.0 KB free") + 4, 20);
        CHECK(sl.shown() == "164.0 KB free" && sl.toolTip().startsWith("rm-dd - 0 files, 164.0 KB free of"), "narrowest: the free space; the tooltip keeps the whole text");
        sl.resize(30, 20);
        CHECK(sl.shown().endsWith(QString::fromUtf8("\xE2\x80\xA6")), "too narrow even for that: cut with an ellipsis");
    }

    printf("== files opened from the Finder (fileopen.h)\n");
    {
        FileOpen::FileOpenFilter<MainWindow> filter;
        qApp->installEventFilter(&filter);
        auto holding = [](const QString &p) {
            QList<MainWindow *> r;
            for (MainWindow *w : openWindows())
                if (w->document()->container().isOpen() && QFileInfo(w->document()->container().path()).canonicalFilePath() == QFileInfo(p).canonicalFilePath()) r << w;
            return r;
        };
        auto finderOpen = [](const QString &p) { QFileOpenEvent ev(p); QCoreApplication::sendEvent(qApp, &ev); pump(); };
        CHECK(QFile::copy(wd + "/b.imd", wd + "/fo1.imd") && QFile::copy(wd + "/b.imd", wd + "/fo2.imd"), "two copies of b.imd to open");
        const int n = openWindows().size();
        finderOpen(wd + "/b.imd");
        CHECK(openWindows().size() == n && holding(wd + "/b.imd").size() == 1, "an image already open is brought forward, not opened twice");
        finderOpen(wd + "/fo1.imd");
        CHECK(openWindows().size() == n + 1 && holding(wd + "/fo1.imd").size() == 1, "with every window holding a disc, it gets a window of its own");
        auto *empty = new MainWindow;
        empty->setAttribute(Qt::WA_DeleteOnClose);
        empty->show();
        pump();
        finderOpen(wd + "/fo2.imd");
        CHECK(openWindows().size() == n + 2 && holding(wd + "/fo2.imd").value(0) == empty, "an empty window takes it");
    }

    printf("== files already there: Extract, New disc image\n");
    {
        CHECK(spit(wd + "/ask/one.txt", "one") && spit(wd + "/ask/user3/two.txt", "two"), "two files to copy in");
        MainWindow X;
        X.show();
        const Cpm::Format &f = *Cpm::findFormat("ibm-3740");
        CHECK(X.newImage(wd + "/ask.imd", dw::device::Kind::Imd, f, false, QString()), "a disc");
        X.importPaths({wd + "/ask/one.txt", wd + "/ask/user3"}, -1);
        MainWindow::autoAnswer = false;
        extractAsks(X);
        newImageAsks(X);
        MainWindow::autoAnswer = true;
        CHECK(X.save(), "saved");
    }

    shot(&A, wd + "/shots/pcw.png");
    shot(&B, wd + "/shots/ibm3740.png");
    printf("%s\n", failures ? qPrintable(QString("%1 FAILURES").arg(failures)) : "all ok");
    return failures ? 1 : 0;
}
