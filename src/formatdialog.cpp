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
#include "formatdialog.h"
#include "cpmfs.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QSplitter>
#include <QTextBrowser>
#include <QTreeWidget>
#include <QVBoxLayout>

// How the readings are ranked: kept in step with looksWrong and scoreSeams in detect_score.cpp, and ranksBefore and the
// confidence rules in detect.cpp. Change one, change the other.
static void showScoringHelp(QWidget *parent) {
    const QString html = QStringLiteral(
        "<h3>How the readings are ranked</h3>"
        "<p>Each row is one way of laying a CP/M filesystem over this disc: sides, reserved tracks, skew, block size and "
        "directory size. The program reads the directory with that layout and then asks one question: how many of the "
        "files look right? The layout with the most comes first (less any entries that make no sense). A format you "
        "chose for this disc "
        "before, or one the Amstrad boot sector describes, comes before any other.</p>"
        "<h4>When a file doesn't look right</h4>"
        "<ul>"
        "<li>Its directory entries don't add up: a block outside the disc or inside the directory, or used by two "
        "files; not "
        "as many blocks as its records need; the same part listed twice; or its beginning missing.</li>"
        "<li>It has never-written (E5) sectors in it, or is nothing but zeros. A wrong side order or number of "
        "reserved "
        "tracks sends files to places that were never written.</li>"
        "<li>It starts as text and doesn't stay text up to its end mark. Control codes among the text are "
        "fine; zeros and bytes of 128 or more aren't. (.COM files aren't judged by this.)</li>"
        "</ul>"
        "<p>The first 8K of up to 32 files is looked at. A file that nothing can be told about counts as looking "
        "right. Real "
        "discs have the odd file that doesn't look right too, so this only tells layouts apart.</p>"
        "<p>A layout can list the right files and take their sectors in the wrong order. So layouts are also compared by "
        "whether the files read on from one sector to the next. Where they don't, and do in another layout, none of "
        "the "
        "files look right. A known format has the benefit of the doubt: it must read on much worse than one that "
        "does as "
        "well on everything else.</p>"
        "<h4>When as many files look right</h4>"
        "<p>The first of these that tells two layouts apart decides:</p>"
        "<ol>"
        "<li>the first file comes right after the directory, so the directory is the right size;</li>"
        "<li>nothing on the disc speaks against the format: its sector numbers, or a track 0 of another shape;</li>"
        "<li>it is a known format: a built-in or cpmtools one, then one from the 22DISK list, then a suggestion that "
        "nobody has tried on a real disc (it counts as a guess);</li>"
        "<li>between two known formats, the one that covers more of the disc's tracks;</li>"
        "<li>the disc agrees with the format: its sector numbers, a track 0 of its own shape, the DFS catalogue "
        "Acorn's "
        "CP/M writes, files on side 1 where each side is a disc, a raw image of the right length;</li>"
        "<li>a raw image has its sides in the usual order for the format (side 0 then side 1 for Research Machines "
        "discs, the "
        "sides in turn for others), unless you say which it is;</li>"
        "<li>how well the directory's entries read;</li>"
        "<li>the likelier geometry: 35, 40, 77 or 80 cylinders a side and a common sector layout, and no track of "
        "another "
        "shape in the middle of the data, which is how outback is told from outout.</li>"
        "</ol>"
        "<h4>Where the layouts come from</h4>"
        "<p>Every known format that fits the disc's shape is tried. The program also searches: reserved tracks (0 to 6), "
        "skew, block size and directory size (always whole blocks), and for two-sided discs the order of the sides - "
        "cylinder by cylinder (alt), side 0 then side 1 outward (outout) or back inward (outback), and cylinder by "
        "cylinder with side 1 first (Sharp). A disc that is mostly 1A bytes with hardly any E5 (some Sharp "
        "formats store every byte inverted) is tried inverted as well. Raw files are tried in the common sector layouts, and with a first "
        "track of its own (26 x 128 or 16 x 128 single density) as IBM-style 8-inch, Osborne, Vector Graphic and "
        "Research Machines discs have. A raw file the size of a two-sided known format is also read as "
        "all of side 0 followed by all of side 1, the way some discs were saved.</p>"
        "<p>A raw file does not say how the disc was laid out: the same bytes read as 32 x 128 on one side, 16 x 256 "
        "on "
        "two sides or 8 x 512, with the same files. They are shown as one row, with the others in its notes.</p>"
        "<p>When a disc's tracks hold more sectors than a known format has (left when it was formatted, say), "
        "it is read both with them and without them.</p>"
        "<h4>Confidence, and whether the disc may be changed</h4>"
        "<p><b>High</b>: no other layout does as well. <b>Medium</b>: another reading lists the same files but would "
        "write "
        "new ones differently, or the best reading has inconsistencies. <b>Low</b>: another layout reads a different "
        "directory and as many of its files look right, or a sector is missing from every track (its number is "
        "skipped, and a known format has it): the disc is damaged or the image incomplete, and "
        "files may read wrongly.</p>"
        "<p>A layout that isn't a known format is a guess, worked out from the disc's contents. It is never more than "
        "medium, and low when the files don't read on.</p>"
        "<p>A reading has inconsistencies when it has nonsense entries, bad pointers, a block used twice, block "
        "pointers that "
        "look two bytes wide (see \"Two-byte block pointers\"), or when half of its files or more don't look right.</p>"
        "<p>The program only lets you change a disc when the reading is clean, the disc has no bad sectors, nothing "
        "competes with it, and the format is a known one or one you have confirmed with the box at the bottom.</p>");
    QDialog d(parent);
    d.setWindowTitle("How scoring works");
    auto *view = new QTextBrowser;
    view->setHtml(html);
    view->setOpenLinks(false);
    auto *bb = new QDialogButtonBox(QDialogButtonBox::Close);
    auto *lay = new QVBoxLayout(&d);
    lay->addWidget(view);
    lay->addWidget(bb);
    QObject::connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    QObject::connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    d.resize(560, 560);
    d.exec();
}

QString detectionText(const Detect::Result &r) {
    QString t = r.why;
    auto add = [&t](const QString &sentence) { t += (t.isEmpty() ? "" : " ") + sentence; };
    for (Detect::Next n : r.next) {
        switch (n) {
        case Detect::Next::SeeCheck:
            t.replace("inconsistencies.", "inconsistencies (see Tools > Check disc).");
            break;
        case Detect::Next::TwoBytePointers:
            t.replace("look two bytes wide.", "look two bytes wide: tick \"Two-byte block pointers\" in Tools > Disc format and try again.");
            break;
        case Detect::Next::ConfirmFormat:
            if (r.why.startsWith("The directory is empty")) add("Confirm the format (Tools > Disc format) before changing the disc.");
            else add("Changes are off until the format is confirmed (Tools > Disc format).");
            break;
        case Detect::Next::ChooseFormat:
            if (r.why.startsWith("This looks like")) add("If it really is CP/M, choose the format by hand (Tools > Disc format).");
            else if (r.why.isEmpty() || r.why.startsWith("No layout gives")) add("Choose a format by hand (Tools > Disc format).");
            else add("Choose a format by hand (Tools > Disc format) if it is.");
            break;
        }
    }
    return t;
}

FormatDialog::FormatDialog(dw::device::Container *img, const Detect::Result &det, int currentIndex, bool writable,
                           QWidget *parent)
    : QDialog(parent), m_img(img) {
    setWindowTitle("Disc format");
    resize(1120, 680);
    auto *phys = new QLabel("<b>Physical:</b> " + det.physical.toHtmlEscaped() + "<br><b>Detection:</b> " +
                            QString("confidence %1. ").arg(det.confidence) + detectionText(det).toHtmlEscaped());
    phys->setWordWrap(true);
    makeReadings();
    QGroupBox *form = makeForm();

    auto *right = new QSplitter(Qt::Vertical);
    right->addWidget(m_list);
    right->addWidget(m_details);
    auto *mid = new QSplitter;
    mid->addWidget(right);
    mid->addWidget(form);
    mid->setStretchFactor(0, 3);
    mid->setSizes({700, 300});
    m_list->setColumnWidth(1, fontMetrics().horizontalAdvance("ibm-3740 (chosen)  "));

    m_allow = new QCheckBox("Allow changes to the disc with this format (I have checked the file list)");
    m_allow->setChecked(writable);
    QDialogButtonBox *bb = makeButtons();
    auto *lay = new QVBoxLayout(this);
    lay->addWidget(phys);
    lay->addWidget(mid, 1);
    lay->addWidget(m_allow);
    lay->addWidget(bb);
    connect(m_list, &QTreeWidget::currentItemChanged, this, &FormatDialog::selectionChanged);

    for (const Detect::Candidate &c : det.ranked) addCandidate(c, false);
    if (!m_cands.isEmpty()) m_list->setCurrentItem(m_list->topLevelItem(qBound(0, currentIndex, m_cands.size() - 1)));
    else m_details->setPlainText("No reading of this disc gives a CP/M directory. Try a format by hand on the right.");
}

// The readings found, and what the chosen one is and lists.
void FormatDialog::makeReadings() {
    m_list = new QTreeWidget;
    m_list->setHeaderLabels({"Files that look right", "Format", "Layout"});
    m_list->setRootIsDecorated(false);
    m_list->header()->setSectionResizeMode(2, QHeaderView::Stretch);
    m_list->setColumnWidth(0, fontMetrics().horizontalAdvance("Files that look right   "));
    m_details = new QPlainTextEdit;
    m_details->setReadOnly(true);
    m_details->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
}

// The hand-made format: its fields and "Try these settings".
QGroupBox *FormatDialog::makeForm() {
    auto *form = new QGroupBox("Try a format by hand");
    makeGeometryFields();
    makeFilesystemFields();
    makeTrack0Fields();
    m_formErr = new QLabel;
    m_formErr->setWordWrap(true);
    auto *fl = new QFormLayout;
    fl->addRow("Sector size", m_seclen);
    fl->addRow("Sectors per track", m_sectrk);
    fl->addRow("Tracks (all sides)", m_tracks);
    auto *hs = new QHBoxLayout;
    hs->addWidget(m_heads);
    hs->addWidget(new QLabel("order"));
    hs->addWidget(m_sides);
    fl->addRow("Sides", hs);
    fl->addRow("Sides in the file", m_rawSides);
    fl->addRow("Boot tracks", m_boot);
    auto *t0 = new QHBoxLayout;
    t0->addWidget(m_t0sectrk);
    t0->addWidget(new QLabel("x"));
    t0->addWidget(m_t0seclen);
    t0->addWidget(m_t0fm);
    fl->addRow("Track 0 sectors", t0);
    fl->addRow("System tracks", m_sysTracksText);
    m_form = fl;
    auto *sk = new QHBoxLayout;
    sk->addWidget(m_skew);
    sk->addWidget(m_skewtab, 1);
    fl->addRow("Skew", sk);
    fl->addRow("Block size", m_bls);
    fl->addRow("Directory entries", m_maxdir);
    fl->addRow("Directory blocks", m_dirblks);
    fl->addRow("Last block (DSM)", m_dsm);
    fl->addRow("CP/M version", m_os);
    fl->addRow(QString(), m_ptr16);
    fl->addRow(QString(), m_complement);
    auto *tryBtn = new QPushButton("Try these settings");
    auto *fv = new QVBoxLayout(form);
    fv->addLayout(fl);
    fv->addWidget(tryBtn);
    fv->addWidget(m_formErr);
    fv->addStretch();
    connect(tryBtn, &QPushButton::clicked, this, &FormatDialog::tryCustom);
    return form;
}

void FormatDialog::makeGeometryFields() {
    m_seclen = new QComboBox;
    m_seclen->addItems({"128", "256", "512", "1024"});
    m_sectrk = new QSpinBox;
    m_sectrk->setRange(1, 65535);   // a raw hard-disc image can have 256 or more
    m_tracks = new QSpinBox;
    m_tracks->setRange(1, 4096);
    m_heads = new QSpinBox;
    m_heads->setRange(1, 2);
    m_sides = new QComboBox;
    m_sides->addItems({"alt", "outback", "outout", "alt, side 1 first"});
    m_rawSides = new QComboBox;
    m_rawSides->addItem("Work it out", int(Cpm::RawSides::Auto));
    m_rawSides->addItem("In turn", int(Cpm::RawSides::Interleaved));
    m_rawSides->addItem("Side 0, then side 1", int(Cpm::RawSides::Sequential));
    m_rawSides->setEnabled(m_img->kind() == dw::device::Kind::Raw);
    m_rawSides->setToolTip("The order a raw image keeps the tracks of a two-sided disc in: the sides in turn, cylinder by cylinder, or all of "
                           "side 0 and then all of side 1.\n"
                           "It is about the file, not the disc: the order CP/M uses the sides in is above. Images of other kinds record it.\n"
                           "A disc with few files or none can read the same both ways. Say which it is before adding files to one.");
    m_boot = new QSpinBox;
    m_boot->setRange(0, 64);
    m_skew = new QSpinBox;
    m_skew->setRange(0, 64);
    m_skewtab = new QLineEdit;
    m_skewtab->setPlaceholderText("or a table: 0,2,4,...");
}

void FormatDialog::makeFilesystemFields() {
    m_bls = new QComboBox;
    m_bls->addItems({"1024", "2048", "4096", "8192", "16384"});
    m_maxdir = new QSpinBox;
    m_maxdir->setRange(16, 8192);
    m_dirblks = new QSpinBox;
    m_dirblks->setRange(0, 64);
    m_dirblks->setSpecialValueText("auto");
    m_dsm = new QSpinBox;
    m_dsm->setRange(0, 65535);
    m_dsm->setSpecialValueText("from the tracks");
    m_dsm->setToolTip("The last block number (DSM in the disc parameter block). Normally worked out from the tracks.\n"
                      "Set it for a system that used fewer blocks than its tracks hold (Research Machines' MP/M II hard disc: "
                      "DSM 2013 where the tracks hold 2016 blocks): new files then stay inside the system's blocks.\n"
                      "It also sets the pointer width: one-byte block numbers up to DSM 255, two-byte above.");
    m_os = new QComboBox;
    m_os->addItems({"2.2", "3", "p2dos", "zsys"});
    m_ptr16 = new QCheckBox("Two-byte block pointers");
    m_ptr16->setToolTip("A directory entry holds block numbers: normally sixteen one-byte numbers, or eight two-byte numbers "
                        "on a disc of more than 256 blocks.\n"
                        "Tick this for a smaller disc that uses two-byte numbers anyway (the Tatung Einstein does).\n"
                        "A sign: read as one-byte numbers, the pointers come out as 1, 0, 2, 0, 3, 0 ... with a zero after "
                        "each block number.\n"
                        "It only changes how the directory is read; the disc's real size still limits the blocks.");
    m_complement = new QCheckBox("Data stored inverted");
    m_complement->setToolTip("Every byte on the disc is inverted: empty space reads 1A where a CP/M disc has E5. Some Sharp "
                             "discs (the sds400 format, for one) are written like this (libdsk's \"complement\"); most CP/M discs, "
                             "Sharp's others included, are not.\nA sign: a disc that is mostly 1A bytes, with no E5.");
}

// Track 0 of its own shape: a single-density boot track on a double-density disc (Osborne, Research Machines).
void FormatDialog::makeTrack0Fields() {
    m_t0sectrk = new QSpinBox;
    m_t0sectrk->setRange(0, 255);
    m_t0sectrk->setSpecialValueText("like the others");
    m_t0seclen = new QComboBox;
    m_t0seclen->addItems({"128", "256", "512", "1024"});
    m_t0fm = new QComboBox;
    m_t0fm->addItems({"FM (single density)", "MFM"});
    const QString t0tip = "Some discs have a track 0 of their own: a single-density boot track (FM) with fewer or smaller sectors on "
                          "an otherwise double-density disc (Osborne, Research Machines, Vector Graphic).\n"
                          "It must be inside the boot tracks; CP/M never reads it for files.\n"
                          "In a raw image such a track 0 is either kept at its own size (the file is shorter than every track "
                          "full; the rest of the disc then starts earlier) or padded to a full track: set it here so a file "
                          "of the shorter size is read correctly.\n"
                          "A raw image can't say whether track 0 was FM or MFM; saving as ImageDisk records what you choose.";
    m_t0sectrk->setToolTip(t0tip);
    m_t0seclen->setToolTip(t0tip);
    m_t0fm->setToolTip(t0tip);
    m_sysTracksText = new QLabel;
    m_sysTracksText->setWordWrap(true);
    m_sysTracksText->setToolTip("This format gives several system tracks a shape of their own (\"systrack\" in its definition).\n"
                                "They are kept as they are, unless you change the track 0 row: then only track 0 has its own shape.");
    connect(m_t0sectrk, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int n) {
        m_t0seclen->setEnabled(n > 0);
        m_t0fm->setEnabled(n > 0);
        showSysTracks({});
    });
    connect(m_t0seclen, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] { showSysTracks({}); });
    connect(m_t0fm, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] { showSysTracks({}); });
}

// The system tracks the form's format gives shapes of their own, where there are more than track 0's row can say.
void FormatDialog::showSysTracks(const Cpm::Format &f) {
    m_sysTracks = f.sysTracks;
    m_sysTracksText->setText(m_sysTracks.isEmpty() ? QString() : f.ownTracksText());
    m_sysTracksText->setVisible(!m_sysTracks.isEmpty());
    if (m_form) m_form->labelForField(m_sysTracksText)->setVisible(!m_sysTracks.isEmpty());
}

QDialogButtonBox *FormatDialog::makeButtons() {
    auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    bb->button(QDialogButtonBox::Ok)->setText("Use this format");
    auto *copyBtn = bb->addButton("Copy as diskdef", QDialogButtonBox::ActionRole);
    auto *helpBtn = bb->addButton("How scoring works", QDialogButtonBox::HelpRole);
    helpBtn->setToolTip("What makes a file look right, and how a reading is chosen");
    connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(copyBtn, &QPushButton::clicked, this, &FormatDialog::copyDiskdef);
    connect(helpBtn, &QPushButton::clicked, this, [this] { showScoringHelp(this); });
    return bb;
}

void FormatDialog::addCandidate(const Detect::Candidate &c, bool select) {
    m_cands.append(c);
    auto *it = new QTreeWidgetItem;
    it->setText(0, QString("%1 of %2").arg(c.files - c.wrong).arg(c.files));
    it->setTextAlignment(0, Qt::AlignRight | Qt::AlignVCenter);
    it->setText(1, c.fmt.name + (c.remembered ? " (chosen)" : ""));
    it->setToolTip(1, c.fmt.displayName());
    it->setText(2, c.fmt.shortSummary());
    it->setToolTip(2, c.fmt.summary());
    it->setData(0, Qt::UserRole, m_cands.size() - 1);
    m_list->addTopLevelItem(it);
    if (select) m_list->setCurrentItem(it);
}

Detect::Candidate FormatDialog::chosen() const {
    QTreeWidgetItem *it = m_list->currentItem();
    return it ? m_cands[it->data(0, Qt::UserRole).toInt()] : Detect::Candidate();
}

bool FormatDialog::allowChanges() const { return m_allow->isChecked(); }

void FormatDialog::selectionChanged() {
    QTreeWidgetItem *it = m_list->currentItem();
    if (!it) return;
    const Detect::Candidate &c = m_cands[it->data(0, Qt::UserRole).toInt()];
    if (!m_keepForm) fillForm(c.fmt);
    QStringList out;
    out << c.fmt.displayName() << c.fmt.summary();
    if (!c.fmt.source.isEmpty()) out << "Source: " + c.fmt.source;
    out << "" << "Evidence:";
    for (const QString &e : c.evidence) if (!e.startsWith("signature:")) out << "  " + e;
    out << "" << "Files this reading lists:";
    QString err;
    if (m_img->kind() == dw::device::Kind::Raw && c.raw.valid()) m_img->setRawLayout(c.raw, &err);
    std::unique_ptr<Cpm::Store> vp = Cpm::openStore(m_img, c.fmt, &err);
    if (!vp) out << "  (can't read: " + err + ")";
    else {
        const Cpm::Store &v = *vp;
        int n = 0;
        for (const Cpm::File &f : v.files()) {
            if (++n > 200) { out << QString("  ... and %1 more").arg(v.files().size() - 200); break; }
            out << QString("  %1:%2 %3 %4%5").arg(QString::number(f.user).rightJustified(2), f.name.leftJustified(12),
                                                   QString::number(f.size).rightJustified(8), Cpm::attrString(f.attrs),
                                                   f.problem.isEmpty() ? QString() : "  [" + f.problem + "]");
        }
        if (v.files().isEmpty()) out << "  (none)";
        Cpm::Report r = v.check();
        out << "" << QString("Check: %1 errors, %2 warnings").arg(r.errors.size()).arg(r.warnings.size());
        const auto errors = r.errors.mid(0, 20);
        for (const QString &e : errors) out << "  error: " + e;
        const auto warnings = r.warnings.mid(0, 10);
        for (const QString &e : warnings) out << "  warning: " + e;
    }
    m_details->setPlainText(out.join('\n'));
}

void FormatDialog::fillForm(const Cpm::Format &f) {
    m_seclen->setCurrentText(QString::number(f.seclen));
    m_sectrk->setValue(f.sectrk);
    m_tracks->setValue(f.tracks);
    m_heads->setValue(f.physHeads);
    if (f.physHeads == 2) m_sides->setCurrentIndex(int(f.sides));    // one side has no order: keep the one shown
    m_boot->setValue(f.bootsec >= 0 ? 0 : f.boottrk);
    m_skew->setValue(f.skewtab.isEmpty() ? f.skew : 0);
    QStringList st;
    for (int v : f.skewtab) st << QString::number(v);
    m_skewtab->setText(st.join(','));
    m_bls->setCurrentText(QString::number(f.blocksize));
    m_maxdir->setValue(f.maxdir);
    m_dirblks->setValue(f.dirblks);
    m_dsm->setValue(f.dsmGiven);
    m_os->setCurrentIndex(int(f.os));
    m_ptr16->setChecked(f.ptr16Forced);
    m_complement->setChecked(f.complement);
    Cpm::SysTracks t0;
    const bool own = f.ownTrack(0, 0, &t0);
    m_t0sectrk->setValue(t0.sectrk);
    m_t0seclen->setCurrentText(QString::number(own ? t0.seclen : 128));
    m_t0fm->setCurrentIndex(own && !t0.fm ? 1 : 0);
    m_t0seclen->setEnabled(own);
    m_t0fm->setEnabled(own);
    showSysTracks(f);
    m_formErr->clear();
}

bool FormatDialog::formFormat(Cpm::Format *f, QString *err) const {
    Cpm::Format x;
    x.name = "by-hand";
    x.origin = "detected";
    x.seclen = m_seclen->currentText().toInt();
    x.sectrk = m_sectrk->value();
    x.tracks = m_tracks->value();
    x.heads = m_heads->value();
    x.sides = Cpm::SideOrder(m_sides->currentIndex());
    x.boottrk = m_boot->value();
    x.skew = m_skew->value();
    const auto numbers = m_skewtab->text().split(',', Qt::SkipEmptyParts);
    for (const QString &p : numbers) {
        bool ok;
        int v = p.trimmed().toInt(&ok);
        if (!ok) { *err = "the skew table must be numbers separated by commas"; return false; }
        x.skewtab << v;
    }
    x.blocksize = m_bls->currentText().toInt();
    x.maxdir = m_maxdir->value();
    x.dirblks = m_dirblks->value();
    x.dsmGiven = m_dsm->value();
    x.os = Cpm::Os(m_os->currentIndex());
    x.ptr16Forced = m_ptr16->isChecked();
    x.complement = m_complement->isChecked();
    x.sysTracks = m_sysTracks;
    x.t0sectrk = x.sysTracks.isEmpty() ? m_t0sectrk->value() : 0;
    if (x.t0sectrk > 0) {
        x.t0seclen = m_t0seclen->currentText().toInt();
        x.t0fm = m_t0fm->currentIndex() == 0;
    }
    if (!x.derive(err)) return false;
    *f = x;
    return true;
}

bool FormatDialog::evaluateFormat(const Cpm::Format &f, Detect::Candidate *out, QString *err) {
    const bool raw = m_img->kind() == dw::device::Kind::Raw;
    if (!raw) {
        dw::device::Shape sh = m_img->shape();
        if (!Cpm::tracksFit(*m_img, f)) {
            *err = QString("this disc's tracks hold %1 x %2-byte sectors").arg(sh.sectrk).arg(sh.seclen);
            return false;
        }
        if (f.physHeads > m_img->heads()) { *err = "this disc has only one side"; return false; }
    }
    if (!Detect::evaluateChosen(*m_img, f, out, err, Cpm::RawSides(m_rawSides->currentData().toInt()))) return false;
    const qint64 covered = m_img->rawLayout().bytes(), size = m_img->rawFileSize();
    if (raw && covered < size - qint64(f.sectrk) * f.seclen * f.physHeads)
        *err = QString("note: this geometry covers %1 bytes of the %2-byte image").arg(covered).arg(size);
    return true;
}

bool FormatDialog::tryDiskdef(const QString &text, QString *err) {
    QStringList w;
    QVector<Cpm::Format> l = Cpm::parseDiskdefs(text, "by hand", &w);
    if (l.isEmpty()) { *err = w.join("; "); return false; }
    Detect::Candidate c;
    if (!evaluateFormat(l.first(), &c, err)) return false;
    c.evidence << "chosen by hand";
    addCandidate(c, true);
    return true;
}

void FormatDialog::tryCustom() {
    Cpm::Format f;
    QString err;
    if (!formFormat(&f, &err)) { m_formErr->setText("<font color=#b00>" + err.toHtmlEscaped() + "</font>"); return; }
    Detect::Candidate c;
    if (!evaluateFormat(f, &c, &err)) { m_formErr->setText("<font color=#b00>" + err.toHtmlEscaped() + "</font>"); return; }
    // The same layout as a known format: score it as detection scores that format, so the number in the list means
    // the same thing whether the reading was found or typed.
    for (const Cpm::Format &l : Cpm::library())
        if (l.sameLayout(f)) {
            Detect::Candidate k = Detect::evaluate(*m_img, l, true);
            if (k.directory > -1e8) {
                Detect::scoreKnownFormat(&k, l, *m_img);
                k.sides = c.sides;
                c = k;
            }
            break;
        }
    c.evidence << "set by hand";
    // Select the new reading without refilling the form from it: the form keeps exactly what was typed, so the
    // next try starts from the same settings (deriving a format normalises some of them).
    m_keepForm = true;
    addCandidate(c, true);
    m_keepForm = false;
    m_formErr->setText(err);
}

void FormatDialog::copyDiskdef() {
    Detect::Candidate c = chosen();
    if (c.fmt.derived) QApplication::clipboard()->setText(c.fmt.toDiskdef() + "\n");
}
