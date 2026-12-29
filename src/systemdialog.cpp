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
#include "systemdialog.h"

#include <QCheckBox>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QMessageBox>
#include <QPushButton>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

static QPushButton *button(QBoxLayout *l, const QString &text, const QString &tip) {
    auto *b = new QPushButton(text);
    b->setToolTip(tip);
    b->setAutoDefault(false);
    l->addWidget(b);
    return b;
}

SystemDialog::SystemDialog(const Disc &disc, QWidget *parent) : QDialog(parent), m_disc(disc) {
    setWindowTitle("System tracks");
    resize(760, 560);
    m_text = new QLabel;
    m_text->setObjectName("system");
    m_text->setWordWrap(true);
    m_text->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto *mine = new QGroupBox(disc.where.isEmpty() ? QString("This disc") : "This disc, " + disc.where);
    auto *mineRow = new QHBoxLayout(mine);
    auto *mineButtons = new QVBoxLayout;
    mineRow->addWidget(m_text, 1);
    mineRow->addLayout(mineButtons);
    m_extract = button(mineButtons, "Extract...",
        "The whole system tracks as one file, and each part that can be told apart");
    m_keep = button(mineButtons, "Save to archive...", "An exact copy, to look at or put on another disc later");
    mineButtons->addStretch();
    mine->setVisible(disc.img);

    auto *kept = new QGroupBox("Archive");
    auto *keptLay = new QVBoxLayout(kept);
    auto *top = new QHBoxLayout;
    m_filter = new QLineEdit;
    m_filter->setObjectName("filter");
    m_filter->setPlaceholderText("Show those with this in their name, system, format, disc or note");
    m_filter->setClearButtonEnabled(true);
    m_fits = new QCheckBox("Only those that fit this disc");
    m_fits->setObjectName("fits");
    m_fits->setVisible(disc.img);
    top->addWidget(m_filter, 1);
    top->addWidget(m_fits);
    m_tree = new QTreeWidget;
    m_tree->setObjectName("archive");
    m_tree->setHeaderLabels({"System", "Format", "From", "Saved", "Note"});
    m_tree->setSortingEnabled(true);
    m_tree->sortByColumn(0, Qt::AscendingOrder);
    m_tree->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    m_why = new QLabel;
    m_why->setObjectName("why");
    m_why->setWordWrap(true);
    auto *row = new QHBoxLayout;
    m_put = button(row, "Put on this disc...",
        "Writes it to this disc's system tracks. Nothing reaches the file until you save");
    m_put->setVisible(disc.img);
    row->addStretch();
    m_edit = button(row, "Name and note...", "Change its name and note");
    m_extractKept = button(row, "Extract...", "Its tracks as one file, and each part that can be told apart");
    m_remove = button(row, "Delete...", "Take it out of the archive");
    connect(button(row, "Open folder", "The archive is a folder of ordinary ImageDisk files"), &QPushButton::clicked,
        this,
            &SystemDialog::openFolder);
    keptLay->addLayout(top);
    keptLay->addWidget(m_tree, 1);
    keptLay->addWidget(m_why);
    keptLay->addLayout(row);

    auto *box = new QDialogButtonBox(QDialogButtonBox::Close);
    box->button(QDialogButtonBox::Close)->setAutoDefault(false);
    connect(box, &QDialogButtonBox::rejected, this, &QDialog::reject);
    auto *lay = new QVBoxLayout(this);
    lay->addWidget(mine);
    lay->addWidget(kept, 1);
    lay->addWidget(box);

    connect(m_filter, &QLineEdit::textChanged, this, [this] { fill(); });
    connect(m_fits, &QCheckBox::toggled, this, [this] { fill(); });
    connect(m_tree, &QTreeWidget::itemSelectionChanged, this, &SystemDialog::selectionChanged);
    connect(m_extract, &QPushButton::clicked, this, [this] { extract(m_system,
        QFileInfo(m_disc.img->path()).fileName()); });
    connect(m_keep, &QPushButton::clicked, this, &SystemDialog::keep);
    connect(m_edit, &QPushButton::clicked, this, &SystemDialog::edit);
    connect(m_remove, &QPushButton::clicked, this, &SystemDialog::remove);
    connect(m_extractKept, &QPushButton::clicked, this, [this] { if (selected()) extract(selected()->system,
        selected()->name + ".imd"); });
    connect(m_put, &QPushButton::clicked, this, [this] {
        QString err;
        if (!putSelected(true, &err) && !err.isEmpty()) QMessageBox::warning(this, "Put on this disc", "Not done: " +
            err + ".");
    });
    look();
    load();
    showDisc();
}

void SystemDialog::look() {
    if (!m_disc.img) return;
    m_system = Cpm::readSystem(*m_disc.img, m_disc.format);
    m_shape = Cpm::systemShape(*m_disc.img, m_disc.format, m_system);
}

void SystemDialog::showDisc() {
    if (!m_disc.img) return;
    QStringList l = Cpm::systemText(m_system), alike;
    const QString same = Cpm::sameArchivedSystem(*m_disc.img, m_disc.format, m_system, m_archive, &alike);
    l += same.isEmpty() ? alike : QStringList{QString("In the archive already, as \"%1\".").arg(same)};
    for (QString &t : l) t = t.toHtmlEscaped();
    l.first() = "<b>" + l.first() + "</b>";
    m_text->setText(l.join("<br>"));
    m_extract->setEnabled(hasSystem());
    m_keep->setEnabled(hasSystem() && same.isEmpty());
    selectionChanged();
}

void SystemDialog::load() {
    const QString was = selected() ? selected()->name : QString();
    m_tree->clear();                                                    // (its rows are places in the old list)
    m_archive = Cpm::archivedSystems();
    fill(was);
}

void SystemDialog::fill(const QString &select) {
    const QString was = !select.isEmpty() ? select : selected() ? selected()->name : QString();
    m_tree->clear();
    QMap<QString, QTreeWidgetItem *> groups;
    for (int i = 0; i < m_archive.size(); ++i) {
        const Cpm::ArchivedSystem &a = m_archive[i];
        const QString system = !a.system.version.isEmpty() ? a.system.version
                               : a.system.state == Cpm::System::Cpm ? QString("CP/M") : QString("Not recognised");
        const bool fits = Cpm::whyNotFit(a, m_shape).isEmpty();
        const QString all = QStringList{a.name, system, a.format, a.from, a.note}.join('\n');
        if ((m_fits->isChecked() && !fits) || !all.contains(m_filter->text().trimmed(), Qt::CaseInsensitive)) continue;
        QTreeWidgetItem *&group = groups[system];
        if (!group) {
            group = new QTreeWidgetItem(m_tree, {system});
            group->setFlags(Qt::ItemIsEnabled);
            group->setExpanded(true);
        }
        auto *it = new QTreeWidgetItem(group, {a.name, a.format, a.from, a.saved, a.note});
        it->setData(0, Qt::UserRole, i);
        if (m_disc.img && !fits)
            for (int c = 0; c < m_tree->columnCount(); ++c) it->setForeground(c, palette().brush(QPalette::Disabled,
                QPalette::Text));
        if (a.name == was) it->setSelected(true);
    }
    selectionChanged();
}

const Cpm::ArchivedSystem *SystemDialog::selected() const {
    const auto items = m_tree->selectedItems();
    if (items.isEmpty() || !items.first()->parent()) return nullptr;
    return &m_archive[items.first()->data(0, Qt::UserRole).toInt()];
}

void SystemDialog::selectionChanged() {
    const Cpm::ArchivedSystem *a = selected();
    QString why;
    if (m_archive.isEmpty()) why = "Nothing kept yet.";
    else if (a && m_disc.img) {
        why = Cpm::whyNotFit(*a, m_shape);
        if (!why.isEmpty()) why = "It can't go on this disc: " + why + ".";
        else if (!m_disc.readOnly.isEmpty()) why = "This disc can't be changed: " + m_disc.readOnly + ".";
    }
    m_put->setEnabled(a && why.isEmpty());
    if (a && why.isEmpty() && m_disc.img && a->format != m_disc.format.name)
        why = QString("It fits, but it is from a %1 disc and this is %2, so it may not start this one.").arg(a->format,
            m_disc.format.name);
    m_why->setText(why);
    for (QPushButton *b : {m_edit, m_extractKept, m_remove}) b->setEnabled(a);
}

bool SystemDialog::putSelected(bool ask, QString *err) {
    const Cpm::ArchivedSystem *a = selected();
    if (!a || !m_put->isEnabled()) return false;
    if (ask && hasSystem()) {
        const bool kept = !Cpm::sameArchivedSystem(*m_disc.img, m_disc.format, m_system, m_archive).isEmpty();
        if (!sure("Put on this disc", QString("Replace what is on this disc's system tracks with \"%1\"?").arg(a->name),
                  kept ? "What is there now is in the archive." : "What is there now isn't in the archive.", "Replace"))
            return false;
    }
    const bool ok = m_disc.put(*a, err);
    look();
    showDisc();
    return ok;
}

void SystemDialog::extract(const Cpm::System &s, const QString &name) {
    const QString dir = QFileDialog::getExistingDirectory(this, "Extract the system to");
    if (dir.isEmpty()) return;
    const QStringList there = Cpm::systemFilesThere(s, name, dir);
    if (!there.isEmpty() && QMessageBox::question(this, "Extract", "Already in that folder: " + there.join(", ") +
                                                  ". Overwrite?") != QMessageBox::Yes)
        return;
    QString err;
    if (!Cpm::extractSystem(s, name, dir, &err)) { QMessageBox::warning(this, "Extract", err); return; }
    QStringList names;
    const auto files = Cpm::systemFiles(s, name);
    for (const auto &f : files) names << f.first;
    QMessageBox::information(this, "Extract", "Extracted " + names.join(", ") + ".");
}

bool SystemDialog::askNameAndNote(const QString &title, QString *name, QString *note) {
    QDialog d(this);
    d.setWindowTitle(title);
    auto *n = new QLineEdit(*name), *t = new QLineEdit(*note);
    t->setPlaceholderText("What it works on, say (optional)");
    n->setMinimumWidth(360);
    auto *box = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    connect(box, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(box, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    auto *lay = new QFormLayout(&d);
    lay->addRow("Name:", n);
    lay->addRow("Note:", t);
    lay->addRow(box);
    n->selectAll();
    if (d.exec() != QDialog::Accepted) return false;
    *name = n->text().trimmed();
    *note = t->text();
    return true;
}

void SystemDialog::keep() {
    const QString title = "Save to archive";
    QString name = QFileInfo(m_disc.img->path()).completeBaseName(), note, err;
    while (askNameAndNote(title, &name, &note)) {
        const QString path = Cpm::archivedSystemPath(name, &err);
        if (path.isEmpty()) { QMessageBox::warning(this, title, "Not saved: " + err + "."); continue; }
        if (QFileInfo::exists(path) && QMessageBox::question(this, title,
            QString("There is a \"%1\" in the archive already. "
                                                             "Replace it?").arg(name)) != QMessageBox::Yes)
            continue;
        if (!Cpm::archiveSystem(*m_disc.img, m_disc.format, m_system, name, note, &err))
            QMessageBox::warning(this, title, "Not saved: " + err + ".");
        load();
        showDisc();
        return;
    }
}

void SystemDialog::edit() {
    if (!selected()) return;
    const Cpm::ArchivedSystem a = *selected();
    QString name = a.name, note = a.note, err;
    while (askNameAndNote("Name and note", &name, &note)) {
        if (!Cpm::editArchivedSystem(a, name, note, &err)) { QMessageBox::warning(this, "Name and note",
            "Not changed: " + err + "."); continue; }
        break;
    }
    load();
    showDisc();
}

// A question whose answer loses something: Cancel is the default, and the other button says what it does.
bool SystemDialog::sure(const QString &title, const QString &question, const QString &detail, const QString &yes) {
    QMessageBox m(QMessageBox::Warning, title, question, QMessageBox::Cancel, this);
    m.setInformativeText(detail);
    const QPushButton *go = m.addButton(yes, QMessageBox::DestructiveRole);
    m.setDefaultButton(QMessageBox::Cancel);
    m.setEscapeButton(QMessageBox::Cancel);
    m.exec();
    return m.clickedButton() == go;
}

void SystemDialog::remove() {
    if (!selected()) return;
    const Cpm::ArchivedSystem a = *selected();
    const QString what = QString("%1, from %2.").arg(a.system.version.isEmpty() ? "System tracks" : a.system.version,
                                                     a.from.isEmpty() ? "an unknown disc" : a.from);
    if (!sure("Delete", QString("Are you sure you want to delete \"%1\" from the archive?").arg(a.name),
              what + "\n\nIt goes to the wastebasket, if this computer has one.", "Delete"))
        return;
    if (!QFile::moveToTrash(a.path) &&
        sure("Delete", QString("\"%1\" can't be moved to the wastebasket. Delete it for good?").arg(a.name),
             "You won't be able to get it back.", "Delete for good") && !QFile::remove(a.path))
        QMessageBox::warning(this, "Delete", "It can't be deleted.");
    load();
    showDisc();
}

void SystemDialog::openFolder() {
    QDir().mkpath(Cpm::systemArchive());
    QDesktopServices::openUrl(QUrl::fromLocalFile(Cpm::systemArchive()));
}
