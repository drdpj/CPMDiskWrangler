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

#include "formatdialog.h"
#include "newdisc.h"
#include "viewer.h"

#include <QCheckBox>
#include <QDataStream>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>

namespace {
// What the window reads from each incoming item: the CP/M user, the name and the attributes, from the "cpm", "fat" or
// "acorn" family, whichever the item has.
struct Incoming {
    QString name, srcFs;
    int user = -1;                     // CP/M user number, -1 if the source has none
    bool readOnly = false, system = false, archive = false;
    quint8 interfaceAttrs = 0;         // F1'-F4' as bits 0-3 (CP/M sources)
};

Incoming incomingOf(const dw::TransferItem &t) {
    Incoming x;
    x.name = t.name;
    x.srcFs = t.sourceFs;
    const QJsonObject cpm = t.attrs.value("cpm"), fat = t.attrs.value("fat"), acorn = t.attrs.value("acorn");
    if (!cpm.isEmpty()) {
        x.user = cpm.contains("user") ? cpm["user"].toInt() : -1;
        x.readOnly = cpm["readonly"].toBool();
        x.system = cpm["system"].toBool();
        x.archive = cpm["archive"].toBool();
        for (int k = 0; k < 4; ++k) if (cpm[QString("f%1").arg(k + 1)].toBool()) x.interfaceAttrs |= quint8(1 << k);
    } else if (!fat.isEmpty()) {
        x.readOnly = fat["readonly"].toBool();
        x.system = fat["system"].toBool() || fat["hidden"].toBool();     // CP/M SYS files are hidden from DIR
        x.archive = fat["archive"].toBool();
    } else if (!acorn.isEmpty()) {
        x.readOnly = acorn["access"].toString().contains('L');         // case-sensitive: 'l' is public
    }
    if (t.sourceFs == "dfs" && x.name.size() >= 3 && x.name[1] == '.') x.name = x.name.mid(2);   // "D.NAME": drop D
    return x;
}
} // namespace

// ------------------------------------------------------------------------------------------- copying out

// What View, Copy, a drag and a drop on another window take from the disc: the kit's exportItems (the items `cpmdw get`
// makes), with two things of CP/M Disk Wrangler's. A file that has gone since it was chosen is reported in this window's
// words. And a Torch CP/N file is a "cpm" file for everything that leaves the disc (the retro-files document says
// "cpm", as this window has always sent it), which the kit, being filesystem-blind, doesn't know.
bool MainWindow::exportForCopy(const QVector<Item> &items, QVector<dw::TransferItem> *out, QString *err) const {
    out->clear();
    for (const Item &i : items) {
        const FileRef r = refOf(i);
        if (vol(qBound(0, r.side, 1)).indexOf(r.user, r.name) < 0) {
            *err = QString("%1:%2 is no longer on the disc").arg(r.user).arg(r.name);
            return false;
        }
    }
    if (!exportItems(items, out, err)) return false;
    for (dw::TransferItem &t : *out)
        if (t.sourceFs == "torch") t.sourceFs = "cpm";
    return true;
}

std::shared_ptr<dw::xfer::HostPolicy> MainWindow::hostPolicy(const QVector<dw::TransferItem> &items) const {
    QSet<int> users;
    for (const dw::TransferItem &t : items) users << RetroFiles::CpmPolicy::userOf(t);
    return std::make_shared<RetroFiles::CpmPolicy>(m_optFolders->isChecked() && users.size() > 1, m_optTrim->isChecked());
}

void MainWindow::viewSelected() {
    const QVector<Item> items = selectedFiles();
    if (items.size() != 1) return;
    QVector<dw::TransferItem> files;
    QString err;
    if (!exportForCopy(items, &files, &err)) { message("View", err); return; }
    const FileRef r = refOf(items[0]);
    QString t = QString("%1:%2").arg(r.user).arg(toHostName(r.name));
    if (sides() > 1) t = QString("side %1 ").arg(r.side) + t;
    const int blank = Cpm::neverWrittenIn(r.name, files[0].data, vol(qBound(0, r.side, 1)).format().seclen);
    QString note;
    if (blank >= 0) {
        int end = blank;
        while (end < files[0].data.size() && files[0].data[end] == char(0xE5)) ++end;
        note = QString("Part of this file was never written: the %1 bytes from byte %2 on are blank (all E5). ")
                   .arg(end - blank).arg(blank) + Cpm::neverWrittenWhy();
    }
    auto *v = new ViewerDialog(t, files[0].data, this, m_natId, note);
    v->show();
}

// ------------------------------------------------------------------------------------------- copying in

// Host files dropped on a disc (on a window with nothing read as CP/M, the kit opens them instead): imported, disc
// images too.
void MainWindow::droppedOnDisc(dw::ui::VolumePane *, QTreeWidgetItem *target, const QStringList &paths) {
    QStringList p = paths;
    int u = targetUser(target), side = targetSide(target);
    QTimer::singleShot(0, this, [this, p, u, side] { importPaths(p, u, side); });   // no dialogs inside the drop handler
}

void MainWindow::onRetroFilesDropped(const QByteArray &json, QTreeWidgetItem *target) {
    int u = targetUser(target), side = targetSide(target);
    QTimer::singleShot(0, this, [this, json, u, side] { importRetroFiles(json, u, side); });
}

void MainWindow::onInternalDrop(const QByteArray &payload, QTreeWidgetItem *target) {
    int u = targetUser(target), side = targetSide(target);
    QTimer::singleShot(0, this, [this, payload, u, side] {
        QDataStream ds(payload);
        quint64 src;
        qint32 n;
        ds >> src >> n;
        QVector<FileRef> refs;
        for (int i = 0; i < n; ++i) {
            qint32 s, user;
            QString name;
            ds >> s >> user >> name;
            if (src == id() && s == side) continue;        // within one window: only from one side to the other
            refs << FileRef(s, user, name);
        }
        MainWindow *w = byId(src);
        if (!w || refs.isEmpty()) return;
        QVector<Item> chosen;
        for (const FileRef &r : std::as_const(refs)) chosen << itemOf(r);
        QVector<dw::TransferItem> files;
        QString err;
        if (!w->exportForCopy(chosen, &files, &err)) { message("Copy", err); return; }
        importInto(files, u, side);
    });
}

bool MainWindow::importRetroFiles(const QByteArray &json, int user, int side) {
    QVector<dw::TransferItem> items;
    QString err;
    if (!dw::xfer::readJson(json, &items, &err)) { message("Drop", err); return false; }
    return importInto(items, user, side).errors.isEmpty();
}

// Host files and folders: read by the core's one host reader with this program's rules (RetroFiles::cpmHostRead, as
// cpmdw reads them: .inf sidecars left out, 16 MB at most). What can't be read is reported as "<name>: <reason>", the
// rest imported.
void MainWindow::importPaths(const QStringList &paths, int user, int side) {
    if (!writable()) { message("Add files", "The disc is read-only: " + readOnlyReason()); return; }
    QVector<dw::xfer::HostReadError> problems;
    const QVector<dw::TransferItem> items = dw::xfer::readHost(paths, RetroFiles::cpmHostRead(), &problems);
    QVector<dw::xfer::ImportError> errors;
    for (const dw::xfer::HostReadError &p : std::as_const(problems)) {
        dw::xfer::ImportError e;
        e.kind = dw::xfer::ImportError::Failed;
        e.message = e.why = QFileInfo(p.path).fileName() + ": " +
                            (p.kind == dw::xfer::HostReadError::TooLarge ? QString("too large for a CP/M disc") : p.reason);
        e.from = p.path;
        errors.append(e);
    }
    importInto(items, user, side, errors);
}

dw::xfer::ImportResult MainWindow::importInto(const QVector<dw::TransferItem> &items, int user, int side,
                                              const QVector<dw::xfer::ImportError> &readErrors) {
    side = qBound(0, side, qMax(0, sides() - 1));
    const dw::fs::Path dir = user >= 0 ? dw::fs::Path({Cpm::CpmVolume::userName(user)}) : dw::fs::Path();
    return importItems(side, dir, items, {}, readErrors);
}

// Host file names with letters plain ASCII can't hold (lønseddel.l): offer to choose the national character set for this
// disc first, so the letters are written the way that country's machines wrote them. False if the user cancelled.
static void hostNames(const QVector<dw::TransferItem> &items, QStringList *out) {
    for (const dw::TransferItem &x : items) {
        if (x.isDir) hostNames(x.kids, out);
        else if (x.sourceFs.isEmpty()) *out << x.name;
    }
}

bool MainWindow::askNatForNames(const QVector<dw::TransferItem> &items) {
    if (m_natId != "ascii" || autoAnswer || sides() < 1) return true;
    QStringList names;
    hostNames(items, &names);
    const QString letters = Nat::foreignLetters(names);
    if (letters.isEmpty()) return true;
    const QString shown = QStringList(letters.split("", Qt::SkipEmptyParts)).join(" ");
    QMessageBox box(QMessageBox::Question, "Character set",
                    QString("These file names have letters (%1) that a plain ASCII disc cannot hold, so they would be "
                            "replaced with -.\n\nDiscs from machines sold in some countries wrote such letters using the "
                            "characters [ \\ ] { | }. Choose the character set for this disc and they will be written that way.")
                        .arg(shown), QMessageBox::NoButton, this);
    QPushButton *choose = box.addButton("Choose character set...", QMessageBox::AcceptRole);
    QPushButton *plain = box.addButton("Plain ASCII", QMessageBox::DestructiveRole);
    box.addButton(QMessageBox::Cancel);
    box.setDefaultButton(choose);
    box.exec();
    if (box.clickedButton() == plain) return true;
    if (box.clickedButton() != choose) return false;
    QVector<const Cpm::Store *> vols;
    for (int s = 0; s < sides(); ++s) vols << &vol(s);
    Nat::Dialog d(vols, m_natId, this, names);
    d.setLowerNames(m_lowerOk);
    if (d.exec() != QDialog::Accepted) return false;
    setNat(d.chosen(), true);
    return true;
}

static void withoutClashSuffixesAll(QVector<dw::TransferItem> *items) {      // each folder's list on its own
    RetroFiles::withoutClashSuffixes(items);
    for (dw::TransferItem &x : *items) if (x.isDir) withoutClashSuffixesAll(&x.kids);
}

// The import session's hooks: CP/M Disk Wrangler's own rules where they are not cpmdw's (the volume's placeIncoming).
// The drop target's user area wins over the user an item brings with it; a name made twice in one import is asked
// about, as a file that exists; a file exists only under exactly its name (the directory's bytes, as Store::indexOf
// compares them); a replacing file has the attributes it brings (none, from the host); host folders
// userN are user areas, other folders are flattened; names are made valid with this window's character set and case
// rule, and each one made valid is listed in the summary.
dw::ui::ImportHooks MainWindow::importHooks(int) {
    m_importRenamed.clear();                   // asked once per import, before anything is placed
    dw::ui::ImportHooks h;
    h.options.renameRepeats = false;
    h.options.exactNames = true;
    h.prepare = withoutClashSuffixesAll;
    h.beforeRun = [this](const QVector<dw::TransferItem> &items) { return askNatForNames(items); };
    h.dirHook = [this](const dw::TransferItem &folder, const dw::fs::Path &) {
        dw::xfer::DirChoice c;                 // Flatten, unless it is a user area this disc has
        int u = RetroFiles::userFromFolderName(folder.name);
        if (u > maxUser()) u = -1;
        if (u >= 0) {
            c.action = dw::xfer::DirChoice::Into;
            c.dir = dw::fs::Path({Cpm::CpmVolume::userName(u)});
        }
        return c;
    };
    h.place = [this](const dw::TransferItem &item, const dw::fs::Path &target) { return placeIncoming(item, target); };
    h.attrs = [](const dw::TransferItem &item, const dw::fs::Entry *) {
        const Incoming x = incomingOf(item);      // the attributes the window reads from each source
        dw::fs::AttrValues a{{"readonly", x.readOnly}, {"system", x.system}, {"archive", x.archive}};
        for (int k = 0; k < 4; ++k) a[QString("f%1").arg(k + 1)] = bool(x.interfaceAttrs & (1 << k));
        return a;
    };
    return h;
}

dw::fs::Placement MainWindow::placeIncoming(const dw::TransferItem &item, const dw::fs::Path &target) {
    const Incoming x = incomingOf(item);          // the user and name the window reads from each source
    int user = target.isRoot() ? (x.user >= 0 ? x.user : 0) : Cpm::CpmVolume::userOf(target.parts.value(0));
    if (user > maxUser() || user < 0) user = 0;
    // A name from another CP/M disc is kept exactly (its [ \ ] | were letters there); only a host file name is read as
    // Unicode and put into this disc's national set. Names from other filesystems are bytes: no set applies.
    const bool fromCpm = x.srcFs == "cpm", fromHost = x.srcFs.isEmpty();
    const QString extra = fromCpm ? QStringLiteral("[\\]|") + Nat::lowerLetters() : nameRules();
    const QString want = fromHost ? toDiscName(x.name) : fromCpm ? x.name : x.name.toUpper();
    QString why, name = want;
    if (!Cpm::Volume::validName(name, &why, extra)) {
        name = Cpm::Volume::toCpmName(fromHost ? want : x.name, extra);
        m_importRenamed << QString("%1 -> %2").arg(x.name, name);
    }
    if (!extra.contains('a')) name = name.toUpper();          // as the disc's own rules write it
    dw::fs::Placement p;
    p.dir = dw::fs::Path({Cpm::CpmVolume::userName(user)});
    p.name = name;
    return p;
}

dw::xfer::Conflict MainWindow::askReplace(int side, const dw::fs::Path &target, const dw::fs::Entry &, const dw::TransferItem &) {
    QMessageBox box(QMessageBox::Question, "File exists",
                    QString("%1 already exists in user %2%3. Replace it?")
                        .arg(target.name(), QString::number(Cpm::CpmVolume::userOf(target.parts.value(0))),
                             sides() > 1 ? QString(" on side %1").arg(side) : QString()),
                    QMessageBox::NoButton, this);
    QPushButton *rep = box.addButton("Replace", QMessageBox::AcceptRole);
    QPushButton *repAll = box.addButton("Replace all", QMessageBox::AcceptRole);
    QPushButton *skip = box.addButton("Skip", QMessageBox::RejectRole);
    QPushButton *skipAll = box.addButton("Skip all", QMessageBox::RejectRole);
    box.addButton(QMessageBox::Cancel);
    box.exec();
    if (box.clickedButton() == rep) return dw::xfer::Conflict::Replace;
    if (box.clickedButton() == repAll) return dw::xfer::Conflict::ReplaceAll;
    if (box.clickedButton() == skip) return dw::xfer::Conflict::Skip;
    if (box.clickedButton() == skipAll) return dw::xfer::Conflict::SkipAll;
    return dw::xfer::Conflict::Cancel;
}

void MainWindow::importSummary(const dw::xfer::ImportResult &r) {
    const int files = r.added + r.replaced;
    QString s = QString("Added %1 file%2").arg(files).arg(files == 1 ? "" : "s");
    if (r.replaced) s += QString(" (%1 replaced)").arg(r.replaced);
    if (r.skipped) s += QString(", skipped %1").arg(r.skipped);
    if (r.flattened) s += QString(", %1 folder%2 flattened (CP/M has no folders)").arg(r.flattened).arg(r.flattened == 1 ? "" : "s");
    if (!m_importRenamed.isEmpty()) s += QString(", %1 renamed").arg(m_importRenamed.size());
    m_status->setText(s + ".");
    QStringList detail;
    for (const dw::xfer::ImportError &e : r.errors) detail << e.why;
    if (!m_importRenamed.isEmpty() && m_importRenamed.size() <= 20) detail << "" << "Renamed to CP/M 8.3 names:" << m_importRenamed;
    if (!r.errors.isEmpty()) message("Add files", s + ".\n\n" + detail.join("\n"));
}

void MainWindow::addFilesDialog() {
    QStringList p = QFileDialog::getOpenFileNames(this, "Add files", AppSettings().value("addDir").toString());
    if (p.isEmpty()) return;
    AppSettings().setValue("addDir", QFileInfo(p.first()).absolutePath());
    QList<QTreeWidgetItem *> sel = tree()->selectedItems();
    importPaths(p, sel.isEmpty() ? -1 : targetUser(sel.first()), sel.isEmpty() ? 0 : targetSide(sel.first()));
}

// ------------------------------------------------------------------------------------------- copy and paste

// Edit > Copy takes a copy of the selected files there and then (the kit's publishCopy: a paste in this program gets
// exactly those; the desktop and other programs get the files).
void MainWindow::copySelected() {
    const QVector<Item> chosen = selectedFiles();
    if (chosen.isEmpty()) { m_status->setText("Select the files to copy."); return; }
    QVector<dw::TransferItem> items;
    QString err;
    if (!exportForCopy(chosen, &items, &err)) { message("Copy", err); return; }
    const int n = publishCopy(items, RetroFiles::dragSpec(trimTextOnExtract(), QFileInfo(image().path()).fileName()));
    m_status->setText(QString("Copied %1 file%2 - Edit > Paste puts %3 into another disc, a folder on the desktop or "
                              "another program.").arg(n).arg(n == 1 ? "" : "s").arg(n == 1 ? "it" : "them"));
}

// Edit > Paste: to the user number and side of the selection, as Add files does (no selection: each file keeps its
// own user number).
void MainWindow::paste() {
    if (!sides()) return;
    if (!writable()) { message("Paste", "The disc is read-only: " + readOnlyReason()); return; }
    QList<QTreeWidgetItem *> sel = tree()->selectedItems();
    int user = sel.isEmpty() ? -1 : targetUser(sel.first()), side = sel.isEmpty() ? 0 : targetSide(sel.first());
    PasteTo to;
    to.copied = [this, user, side](const QVector<dw::TransferItem> &items) { importInto(items, user, side); };
    to.retroFiles = [this, user, side](const QByteArray &json) { importRetroFiles(json, user, side); };
    to.paths = [this, user, side](const QStringList &paths) { importPaths(paths, user, side); };
    if (!pasteClipboard(to))
        m_status->setText("Nothing to paste: copy some files first (here, in another window, or in a file manager).");
}

// ------------------------------------------------------------------------------------------- changing files

QString MainWindow::deleteQuestion(const QVector<Item> &items) const {
    return items.size() == 1 ? QString("Delete %1:%2?").arg(Cpm::CpmVolume::userOf(items[0].path.parts.value(0))).arg(items[0].path.name())
                             : QString("Delete %1 files?").arg(items.size());
}

bool MainWindow::canRemove(const Item &item, QString *err) const {        // a read-only file stays
    const Cpm::Store &v = vol(item.mount);
    const int i = v.indexOf(Cpm::CpmVolume::userOf(item.path.parts.value(0)), item.path.name());
    if (i >= 0 && (v.files()[i].attrs & Cpm::AttrRO)) { *err = item.path.name() + " is read-only"; return false; }
    return true;
}

// Rename follows Delete: one change inside one Disc::transact, put back if it fails (the window keeps no snapshot).
void MainWindow::renameSelected() {
    const QVector<Item> items = selectedFiles();
    if (items.size() != 1) return;
    const Item &item = items[0];
    const FileRef r = refOf(item);
    bool ok;
    QString n = QInputDialog::getText(this, "Rename", QString("New name for %1 (8.3):").arg(toHostName(r.name)), QLineEdit::Normal,
                                      toHostName(r.name), &ok);
    if (!ok || n.trimmed().isEmpty()) return;
    const QString newName = m_natId != "ascii" ? toDiscName(n.trimmed()) : n.trimmed();
    QString err;
    bool done = false;
    if (!writable(item.mount)) err = "read-only: " + readOnlyReason(item.mount);
    else done = m_doc.disc().transact([&](QString *e) {
        dw::fs::Volume *v = m_doc.disc().volume(item.mount);
        if (!v) { *e = "no such volume"; return false; }
        return v->rename(item.path, item.path.parent().child(newName), e);
    }, &err);
    if (!done) message("Rename", err);
    refresh();
}

namespace {
// The attributes' tick boxes: half ticked where the files differ, and left so, unchanged.
class AttrBoxes {
public:
    AttrBoxes(const QVector<quint16> &files, QFormLayout *form) {
        static const struct { quint16 bit; const char *label; } all[] = {
            {Cpm::AttrRO, "Read-only (T1')"}, {Cpm::AttrSYS, "System - hidden from DIR (T2')"},
            {Cpm::AttrARC, "Archived (T3')"}, {Cpm::AttrF1, "F1'"}, {Cpm::AttrF2, "F2'"},
            {Cpm::AttrF3, "F3'"}, {Cpm::AttrF4, "F4'"}};
        for (const auto &a : all) {
            auto *box = new QCheckBox(a.label);
            const auto on = std::count_if(files.begin(), files.end(), [&](quint16 f) { return f & a.bit; });
            if (on == 0) box->setCheckState(Qt::Unchecked);
            else if (on == files.size()) box->setCheckState(Qt::Checked);
            else { box->setTristate(true); box->setCheckState(Qt::PartiallyChecked); }
            form->addRow(box);
            m_boxes << qMakePair(a.bit, box);
        }
    }
    quint16 applied(quint16 a) const {
        for (const auto &b : m_boxes) {
            if (b.second->checkState() == Qt::Checked) a |= b.first;
            else if (b.second->checkState() == Qt::Unchecked) a &= quint16(~b.first);
        }
        return a;
    }

private:
    QVector<QPair<quint16, QCheckBox *>> m_boxes;
};
} // namespace

// What the form says of a file that can't be changed: its size, dates, and what is wrong with it. unit: "block" or
// "sector".
static void addFileFacts(const Cpm::File &f, const QString &unit, QFormLayout *form) {
    form->addRow("Size", new QLabel(QString("%1 bytes (%2 records%3), %4 %8%5, %6 directory entr%7")
                                        .arg(f.size).arg(f.records).arg(f.exactSize ? ", exact size recorded" : "")
                                        .arg(f.blocks).arg(f.blocks == 1 ? "" : "s").arg(f.entries.size())
                                        .arg(f.entries.size() == 1 ? "y" : "ies").arg(unit)));
    const QString format = "yyyy-MM-dd HH:mm";
    if (f.created.isValid()) form->addRow("Created", new QLabel(f.created.toString(format)));
    if (f.accessed.isValid()) form->addRow("Accessed", new QLabel(f.accessed.toString(format)));
    if (f.updated.isValid()) form->addRow("Updated", new QLabel(f.updated.toString(format)));
    if (!f.problem.isEmpty()) form->addRow("Problem", new QLabel(f.problem));
}

// Properties: the dialog is this program's, the change the kit's (DiscWindow::editProperties applies what this returns
// in one Disc::transact and refreshes). Per file: the attribute bits that differ, then a rename (a new name or user).
bool MainWindow::propertiesEditor(const QVector<Item> &items, PropertiesEdit *edit) {
    QVector<FileRef> refs;
    QVector<quint16> attrs;
    for (const Item &i : items) {
        const FileRef r = refOf(i);
        const Cpm::Store *st = m_doc.store(r.side);
        refs << r;
        attrs << st->files()[st->indexOf(r.user, r.name)].attrs;
    }
    QDialog d(this);
    d.setWindowTitle(refs.size() == 1 ? "Properties - " + toHostName(refs[0].name)
                                      : QString("Properties - %1 files").arg(refs.size()));
    auto *form = new QFormLayout;
    const Cpm::File *one = refs.size() == 1 ? fileOf(refs[0].side, refs[0].user, refs[0].name) : nullptr;
    QLineEdit *name = nullptr;
    if (one) {
        name = new QLineEdit(toHostName(one->name));
        form->addRow("Name", name);
        const dw::fs::Volume *v = m_doc.disc().volume(refs[0].side);
        addFileFacts(*one, v && v->fsId() == "torch" ? "sector" : "block", form);   // Torch: index sectors included
    }
    auto *user = new QSpinBox;
    user->setRange(-1, maxUser());
    user->setSpecialValueText("(unchanged)");
    user->setValue(one ? one->user : -1);
    form->addRow("User number", user);
    const AttrBoxes boxes(attrs, form);
    auto *bb = new QDialogButtonBox(writable() ? QDialogButtonBox::Ok | QDialogButtonBox::Cancel : QDialogButtonBox::Close);
    auto *lay = new QVBoxLayout(&d);
    lay->addLayout(form);
    if (!writable()) lay->addWidget(new QLabel("Read-only: " + readOnlyReason()));
    lay->addWidget(bb);
    connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    if (d.exec() != QDialog::Accepted || !writable()) return false;
    for (const FileRef &r : std::as_const(refs)) {
        const Cpm::File *f = fileOf(r.side, r.user, r.name);
        if (!f) continue;
        PropertyChange c;
        c.item = itemOf(r);
        const quint16 a = boxes.applied(f->attrs);
        if (a != f->attrs) c.attrs = Cpm::CpmVolume::attrValues(a);
        const QString newName = name ? toDiscName(name->text().trimmed()) : r.name;
        const int newUser = user->value() >= 0 ? user->value() : r.user;
        if (newName != r.name || newUser != r.user) c.to = itemOf(FileRef(r.side, newUser, newName)).path;
        edit->changes << c;
    }
    return true;
}

void MainWindow::setLabelDialog() { editVolume(currentSide(), "label"); }

// The disc label: this program's question, the kit's change (DiscWindow::editVolume).
bool MainWindow::volumeEditor(int side, const QString &, VolumeEdit *edit) {
    const Cpm::Store *st = m_doc.store(side);
    bool ok;
    QString n = QInputDialog::getText(this, "Disc label", "Label (CP/M 3, 8.3 characters):", QLineEdit::Normal,
                                      st ? st->label().name : QString(), &ok);
    if (!ok) return false;
    edit->values = {{"label", n}};
    edit->title = "Disc label";
    return true;
}
