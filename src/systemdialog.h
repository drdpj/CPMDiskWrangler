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
// systemdialog.h - Tools > System...: what the open disc's system tracks hold (cpmsystem.h), and the archive of systems
// kept: extracting, keeping, browsing them, and putting one on the disc. With no disc open, the archive alone.
#pragma once

#include <QDialog>
#include <functional>

#include "cpmsystem.h"

class QCheckBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTreeWidget;

class SystemDialog : public QDialog {
    Q_OBJECT
public:
    // The disc it is about: one side of it, where each is a disc.
    struct Disc {
        const dw::device::Container *img = nullptr;             // null: none open
        Cpm::Format format;
        QString where;                                          // "side 1", or empty
        QString readOnly;                                       // why it can't be changed, or empty
        std::function<bool(const Cpm::ArchivedSystem &, QString *err)> put;     // staged, and the window shows it
    };
    explicit SystemDialog(const Disc &disc, QWidget *parent = nullptr);

    // Reads the archive again, and shows it.
    void load();
    // Shows the kept systems: grouped by what each says it is, those the filter and the tick box let through.
    void fill(const QString &select = QString());
    // The one selected, or null.
    const Cpm::ArchivedSystem *selected() const;
    // Puts the selected one on the disc, asking first if something is there (tests: ask false).
    bool putSelected(bool ask, QString *err);

private:
    void look();                                                // reads the disc's system tracks
    void showDisc();
    void selectionChanged();
    void extract(const Cpm::System &s, const QString &name);
    void keep();
    void edit();
    void remove();
    bool sure(const QString &title, const QString &question, const QString &detail, const QString &yes);
    void openFolder();
    bool askNameAndNote(const QString &title, QString *name, QString *note);
    bool hasSystem() const { return m_system.state == Cpm::System::Other || m_system.state == Cpm::System::Cpm; }
    const Disc m_disc;
    Cpm::System m_system;
    QStringList m_shape;                                        // the disc's (systemShape)
    QVector<Cpm::ArchivedSystem> m_archive;
    QLabel *m_text, *m_why;
    QLineEdit *m_filter;
    QCheckBox *m_fits;
    QTreeWidget *m_tree;
    QPushButton *m_extract, *m_keep, *m_put, *m_edit, *m_extractKept, *m_remove;
};
