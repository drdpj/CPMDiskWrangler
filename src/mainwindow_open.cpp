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

#include <QApplication>
#include <QCryptographicHash>
#include <QFileDialog>
#include <QFileInfo>

// ------------------------------------------------------------------------------------------- opening

static QString diskKey(const QString &what, const QString &path) {
    return what + "/" + QCryptographicHash::hash(QFileInfo(path).canonicalFilePath().toUtf8(), QCryptographicHash::Sha1).toHex();
}

QString MainWindow::rememberedFormat() const {
    AppSettings st;
    QString key = "formats/" + QCryptographicHash::hash(QFileInfo(image().path()).canonicalFilePath().toUtf8(),
                                                        QCryptographicHash::Sha1).toHex();
    QString v = st.value(key).toString();
    qint64 size = v.section('|', 0, 0).toLongLong();
    return size == QFileInfo(image().path()).size() ? v.section('|', 1) : QString();
}

void MainWindow::rememberFormat() {
    if (image().path().isEmpty() || !sides()) return;
    AppSettings st;
    QString key = "formats/" + QCryptographicHash::hash(QFileInfo(image().path()).canonicalFilePath().toUtf8(),
                                                        QCryptographicHash::Sha1).toHex();
    Cpm::Format f = vol(0).format();
    st.setValue(key, QString::number(QFileInfo(image().path()).size()) + "|" + f.toDiskdef());
    const QString order = diskKey("rawsides", image().path());
    if (m_doc.rawSides() == Cpm::RawSides::Auto || image().kind() != dw::device::Kind::Raw) st.remove(order);
    else st.setValue(order, m_doc.rawSides() == Cpm::RawSides::Sequential ? "sequential" : "interleaved");
}

Cpm::RawSides MainWindow::rememberedSides() const {
    const QString order = rememberedFormat().isEmpty() ? QString() : AppSettings().value(diskKey("rawsides", image().path())).toString();
    return order == "sequential" ? Cpm::RawSides::Sequential : order == "interleaved" ? Cpm::RawSides::Interleaved : Cpm::RawSides::Auto;
}

QString MainWindow::rememberedNat() const {
    if (image().path().isEmpty()) return QString();
    return AppSettings().value("charset/" + QCryptographicHash::hash(QFileInfo(image().path()).canonicalFilePath().toUtf8(),
                                                                     QCryptographicHash::Sha1).toHex()).toString();
}

void MainWindow::autoLower() {
    bool on = Nat::usesLowerCase(volumePtrs());
    if (!image().path().isEmpty()) {
        const QVariant v = AppSettings().value(diskKey("lowercase", image().path()));
        if (v.isValid()) on = v.toBool();
    }
    m_lowerOk = on;
    showLower(on);
}

void MainWindow::refreshNamesButton() {      // "Names: ASCII, upper case": which character set and case rule names are shown with
    const Nat::Set ns = Nat::find(m_natId);
    const bool suspect = m_natId == "ascii" && !m_natHint.isEmpty();
    const QString setName = ns.id == "ascii" ? QStringLiteral("ASCII") : ns.name.section("  (", 0, 0);
    m_natBtn->setVisible(sides() > 0);
    m_natBtn->setText(QString("Names: %1, %2%3").arg(setName, m_lowerOk ? "any case" : "upper case", suspect ? " (national letters?)" : ""));
    m_natBtn->setToolTip((suspect ? "This disc's " + m_natHint + ".\n" : QString()) +
                         QString("Names and text are shown as %1; file names are %2. Click for the character set and lower-case options.")
                             .arg(ns.id == "ascii" ? "plain ASCII, just as the disc holds them" : ns.name,
                                  m_lowerOk ? "kept in the case you give them (lower case allowed)" : "made upper case"));
}

void MainWindow::showLower(bool on) {            // the Tools item and the status bar tick box, without acting on the change
    QSignalBlocker a(m_actLower);
    m_actLower->setChecked(on);
    refreshNamesButton();
}

void MainWindow::setLowerNames(bool on, bool remember) {
    m_lowerOk = on;
    showLower(on);
    applyNameRules();
    if (remember && !image().path().isEmpty()) AppSettings().setValue(diskKey("lowercase", image().path()), on);
    refresh();
}

void MainWindow::setNat(const QString &id, bool remember) {
    m_natId = Nat::find(id).id;
    applyNameRules();
    if (remember && !image().path().isEmpty()) {
        AppSettings st;
        const QString key = "charset/" + QCryptographicHash::hash(QFileInfo(image().path()).canonicalFilePath().toUtf8(),
                                                                  QCryptographicHash::Sha1).toHex();
        if (m_natId == "ascii") st.remove(key); else st.setValue(key, m_natId);
    }
    if (m_natId != "ascii") m_natHint.clear();
    refresh();
}

void MainWindow::natDialog() {
    if (!sides()) return;
    QVector<const Cpm::Store *> vols;
    for (int side = 0; side < sides(); ++side) vols << &vol(side);
    Nat::Dialog d(vols, m_natId, this);
    d.setLowerNames(m_lowerOk);
    if (d.exec() == QDialog::Accepted) setNat(d.chosen(), true);
}

bool MainWindow::attachFormat(const Detect::Candidate &c, QString *err) {
    detachAll();
    if (!m_doc.attach(c, err)) {
        if (err->startsWith("side 0: ")) *err = err->mid(8);     // as this window has always said it: only side 1 is named
        detachAll();
        return false;
    }
    applyNameRules();
    return true;
}


// The open pipeline (the kit's openFile): the file read and detected here, the verdict decided by the kit (asked
// about, or handed to Acorn Disk Wrangler), the reading attached here.
bool MainWindow::detectImage(const QString &path, int, dw::fs::Verdict *verdict) {
    QString err;
    if (!m_doc.load(path, &err)) { message("Open", QString("%1:\n%2").arg(path, err)); return false; }
    QApplication::setOverrideCursor(Qt::WaitCursor);
    m_doc.setRawSides(rememberedSides());
    m_det = Detect::detect(image(), rememberedFormat(), 25, m_doc.rawSides());
    QApplication::restoreOverrideCursor();
    m_doc.setSafe(m_det.safeToWrite);
    m_detIndex = 0;
    // Detection by tiers (DiskWranglerCore): CP/M's reading against a recogniser for Acorn Disk Wrangler's discs. A disc
    // that is plainly Acorn's is opened there; one that reads as CP/M and also looks like Acorn's is asked about.
    *verdict = Cpm::verdict(image(), path, m_det);
    return true;
}

// Not read as CP/M (nothing to attach, or the reading can't be attached): the message as before, with the format dialog
// a button away. The file stays open, so Choose a format... can read it another way.
bool MainWindow::openDocument(const QString &path, const dw::fs::Verdict &, const dw::fs::Candidate *, int) {
    QString err;
    if (m_det.ranked.isEmpty() || !attachFormat(m_det.ranked.first(), &err)) {
        openStopped();
        showNotOpened(path, notOpened(path));
        return false;
    }
    return true;
}

void MainWindow::openStopped() {
    detachAll();
    refresh();
}

dw::ui::DiscWindow::NotOpened MainWindow::notOpened(const QString &path) const {
    NotOpened m;
    m.title = "Open";
    m.text = QString("%1\n\n%2\n%3").arg(QFileInfo(path).fileName(), m_det.physical, detectionText(m_det));
    m.warning = true;
    m.format = Qt::AutoText;
    m.selectable = false;
    auto *self = const_cast<MainWindow *>(this);
    m.buttons = {{"Choose a format...", [self] { self->formatDialog(); }}};
    return m;
}

// Acorn Disk Wrangler wasn't started (not found, or it handed the disc here): CP/M's own message, which the kit gives the
// link to get it and Locate...
dw::ui::DiscWindow::NotOpened MainWindow::handOverMessage(const QString &path, const dw::fs::Verdict &, const dw::fs::Candidate &) const {
    return notOpened(path);
}

void MainWindow::afterOpen(const QString &) {
    if (image().needsPadding()) image().markForSave();
    m_natId = Nat::find(rememberedNat()).id;
    autoLower();
    applyNameRules();
    m_natHint.clear();
    if (m_natId == "ascii") {
        const Nat::Evidence ev = Nat::scan(volumePtrs());
        if (ev.any())
            m_natHint = "names or text use [ \\ ] { | } between letters, which may be national letters";
    }
    refresh();
}

dw::ui::DiscWindow *MainWindow::createWindow() { return makeWindow<MainWindow>(); }

bool MainWindow::newImage(const QString &path, dw::device::Kind kind, const Cpm::Format &f, bool stamps, const QString &label,
                          Cpm::Track0Raw track0, Cpm::RawSides sides) {
    QString err;
    dw::device::Container img;
    if (!Cpm::makeBlank(&img, kind, f, stamps, label, &err, track0, sides) || !img.saveAs(path, kind, &err)) {
        message("New disc image", err);
        return false;
    }
    detachAll();
    image() = img;
    m_doc.setRawSides(sides);
    m_natId = "ascii";
    m_natHint.clear();
    m_lowerOk = false;                          // a new disc has no lower-case names; forget any choice made for an old file of this name
    AppSettings().remove(diskKey("lowercase", path));
    showLower(false);
    m_det = Detect::Result();
    Detect::Candidate c = Detect::evaluate(image(), f, false);
    c.fmt = f;
    c.fmt.derive(&err);
    c.fromLibrary = true;
    c.raw = image().rawLayout();
    c.evidence << "a new disc made in this format";
    m_det.ranked << c;
    m_det.confidence = "high";
    m_det.why = "A new disc made here.";
    m_det.physical = QString("%1, new").arg(dw::device::kindName(kind));
    m_detIndex = 0;
    m_doc.setSafe(true);
    if (!attachFormat(c, &err)) { message("New disc image", err); return false; }
    m_doc.noteFileState();
    rememberFormat();
    refresh();
    return true;
}

bool MainWindow::useFormat(const Detect::Candidate &c, bool allowChanges) {
    if (image().hasPending()) { message("Disc format", "Save or revert your changes before reading the disc with another format."); return false; }
    QString err;
    if (!attachFormat(c, &err)) {
        message("Disc format", err);
        if (!m_det.ranked.isEmpty()) attachFormat(m_det.ranked.value(m_detIndex, m_det.ranked.first()), &err);
        refresh();
        return false;
    }
    m_detIndex = -1;
    for (int i = 0; i < m_det.ranked.size(); ++i) if (m_det.ranked[i].key() == c.key()) m_detIndex = i;
    m_doc.setSafe(allowChanges);
    m_doc.setRawSides(c.sides);
    if (allowChanges) rememberFormat();
    refresh();
    return true;
}

void MainWindow::openDialog() {
    QString p = QFileDialog::getOpenFileName(this, "Open CP/M disc image", AppSettings().value("lastDir").toString(),
                                             "Disc images (" + dw::anyCase("*.imd *.dsk *.td0 *.img *.ima *.raw *.h8d *.ssd *.dsd *.bin") + ");;All files (*)");
    if (p.isEmpty()) return;
    AppSettings().setValue("lastDir", QFileInfo(p).absolutePath());
    openInWindow(p);                              // in a new window if this one has an image open
}

void MainWindow::newImageDialog() {
    NewDiscDialog d(this);
    if (d.exec() != QDialog::Accepted) return;
    Cpm::Format f = d.format();
    QString ext = dw::device::kindExtension(d.kind());
    QString p = QFileDialog::getSaveFileName(this, "New disc image", AppSettings().value("lastDir").toString() + "/" + f.name + (f.separateSides ? "-2sides" : "") + "." + ext,
                                             QString("Disc image (*.%1)").arg(ext));
    if (p.isEmpty()) return;
    p = withExtension("New disc image", p, ext);
    if (p.isEmpty()) return;
    MainWindow *w = image().isOpen() ? static_cast<MainWindow *>(createWindow()) : this;
    w->newImage(p, d.kind(), f, d.stamps(), d.label(), d.track0(), d.rawSides());
}

void MainWindow::revertDocument() {
    image().discardPending();
    openFile(image().path());
}

// ------------------------------------------------------------------------------------------- saving

bool MainWindow::keepBackup() const { return m_optBackup->isChecked(); }

bool MainWindow::beforeSave() {
    if (image().readOnlyContainer()) { saveAsDialog(); return false; }
    if (!writable()) { message("Save", "The disc is read-only: " + readOnlyReason()); return false; }
    return true;
}

void MainWindow::afterSave() { rememberFormat(); }

bool MainWindow::afterSaveAs(const QString &, QString *err) {
    for (int side = 0; side < sides(); ++side)
        if (!m_doc.store(side)->reload(err)) return false;
    if (writable() || m_doc.safe()) rememberFormat();
    return true;
}

bool MainWindow::askSaveAs(QString *path, dw::device::Kind *kind) {
    // .dsk is not only the Amstrad CPC's: emulators of many machines use it for plain sector dumps too. What a file is comes from
    // the filter chosen here, never from the name typed, so the dialog starts on the kind this image already is (and a raw
    // image keeps its own file name, .dsk and all) and the raw filter lists .dsk and the other common raw suffixes.
    const QString imd = "ImageDisk (*.imd)";
    const QString dsk = "Extended DSK image (*.dsk)";
    const QString sdsk = "Standard DSK image (*.dsk)";
    const QString raw = "Raw sector image (*.img *.raw *.bin *.dsk *.h8d *.ima)";
    // a format whose track 0 has a shape of its own: a raw image keeps it at its own size, or padded to a full track
    const bool ownT0 = m_doc.store(0) && m_doc.store(0)->format().hasOwnTracks();
    const bool more = ownT0 && !m_doc.store(0)->format().sysTracks.isEmpty();
    const QString pad = more ? ", system tracks padded to full tracks" : ", track 0 padded to a full track";
    const QString rawPad = "Raw sector image" + pad + " (*.img *.raw *.bin *.dsk *.h8d *.ima)";
    // a two-sided disc: a raw image keeps a raw image's order of the sides, or has the usual one; or else the other
    const Cpm::Format *f = m_doc.store(0) ? &m_doc.store(0)->format() : nullptr;
    const bool twoSides = f && f->physHeads == 2 && !f->offsetSectors && !f->complement;
    const bool sequential = image().kind() == dw::device::Kind::Raw ? image().rawLayout().sideBySide : f && f->rawSideAfterSide();
    const Cpm::RawSides otherOrder = sequential ? Cpm::RawSides::Interleaved : Cpm::RawSides::Sequential;
    const QString other = QString("Raw sector image, %1").arg(sequential ? "the sides in turn" : "side 0 then side 1");
    const QString suffixes = " (*.img *.raw *.bin *.dsk *.h8d *.ima)";
    const QString rawOther = other + suffixes, rawPadOther = other + pad + suffixes;
    QString filter = imd;
    QString name = QFileInfo(image().path()).completeBaseName() + ".imd";
    switch (image().kind()) {
    case dw::device::Kind::Raw:
        filter = ownT0 && m_doc.rawTrack0Padded() ? rawPad : raw;
        name = QFileInfo(image().path()).fileName();
        break;
    case dw::device::Kind::Dsk: filter = sdsk; name = QFileInfo(image().path()).completeBaseName() + ".dsk"; break;
    case dw::device::Kind::Edsk: filter = dsk; name = QFileInfo(image().path()).completeBaseName() + ".dsk"; break;
    default: break;
    }
    QString p = QFileDialog::getSaveFileName(this, "Save as", QFileInfo(image().path()).absolutePath() + "/" + name,
                                             imd + ";;" + dsk + ";;" + sdsk + ";;" + raw + (ownT0 ? ";;" + rawPad : QString()) +
                                                 (twoSides ? ";;" + rawOther : QString()) + (twoSides && ownT0 ? ";;" + rawPadOther : QString()), &filter);
    if (p.isEmpty()) return false;
    *path = p;
    if (filter == rawOther || filter == rawPadOther) m_doc.setRawSides(otherOrder);
    m_doc.setTrack0Raw(filter == rawPad || filter == rawPadOther ? Cpm::Track0Raw::Padded : Cpm::Track0Raw::Own);
    *kind = filter == imd ? dw::device::Kind::Imd : filter == dsk ? dw::device::Kind::Edsk : filter == sdsk ? dw::device::Kind::Dsk : dw::device::Kind::Raw;
    return true;
}
