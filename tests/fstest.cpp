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
// fstest: exercises the filesystem and the containers, and leaves images for independent checking.
//
//   fstest <outdir> <format> <raw|imd|edsk>
//     Makes a blank disc of <format>, adds files of awkward sizes in several user numbers, deletes, renames, sets
//     attributes, saves, reopens it (by detection and by the named format) and checks every file. Leaves:
//       <outdir>/<format>.<ext>          the image
//       <outdir>/<format>.logical        the same disc as a raw image in logical track order (what cpmtools reads)
//       <outdir>/<format>.diskdef        the format in diskdefs syntax
//       <outdir>/<format>.expect/<u>/<name>   what every file should contain
//       <outdir>/<format>.expect1/<u>/<name>  the same for side 1 of a two-sided disc ("rm-qd+ds": a filesystem per side)
//   fstest roundtrip <image>     opens a container and serialises it with no changes: must be byte-identical
//   fstest atomic <outdir>       a failed add (disc full / directory full) must leave the image exactly as it was
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QRandomGenerator>
#include <cstdio>
#include "../src/cpmfs.h"
#include "../src/detect.h"
#include <diskwrangler/device/container.h>
#include "../src/torchfs.h"

static int failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("  FAIL: %s\n", qPrintable(QString(msg))); ++failures; } } while (0)

static QByteArray content(int size, quint32 seed, bool text) {
    QRandomGenerator g(seed);
    QByteArray d(size, '\0');
    for (int i = 0; i < size; ++i) d[i] = text ? char("ABCDEFGHIJ klmnop\r\n"[g.bounded(19)]) : char(g.bounded(256));
    return d;
}

struct Expect { int user; QString name; QByteArray data; quint16 attrs; };

// What a file reads back as: exactly as written, or on a disc that keeps only whole records and no byte count
// (Torch CP/N) padded with ^Z to the end of its last record.
static QByteArray asStored(const Cpm::Format &f, const QByteArray &data) {
    if (!f.torch || (data.size() % 128 == 0 && !data.isEmpty())) return data;
    return data + QByteArray(128 - data.size() % 128, char(0x1A));   // empty: one record of ^Z
}

static bool verify(Cpm::Store &v, const QVector<Expect> &ex, const QString &what) {
    int before = failures;
    CHECK(v.files().size() == ex.size(), QString("%1: %2 files, expected %3").arg(what).arg(v.files().size()).arg(ex.size()));
    for (const Expect &e : ex) {
        int i = v.indexOf(e.user, e.name);
        CHECK(i >= 0, QString("%1: %2:%3 missing").arg(what).arg(e.user).arg(e.name));
        if (i < 0) continue;
        QByteArray d;
        QString err;
        CHECK(v.readFile(v.files()[i], &d, &err), what + ": read " + e.name + ": " + err);
        QByteArray want = asStored(v.format(), e.data);
        CHECK(d == want, QString("%1: %2:%3 content differs (%4 vs %5 bytes)").arg(what).arg(e.user).arg(e.name).arg(d.size()).arg(want.size()));
        CHECK(v.files()[i].attrs == e.attrs, QString("%1: %2 attributes %3, expected %4").arg(what, e.name).arg(v.files()[i].attrs).arg(e.attrs));
    }
    Cpm::Report r = v.check();
    CHECK(r.ok(), what + ": check: " + r.errors.join("; "));
    CHECK(r.warnings.isEmpty(), what + ": check warnings: " + r.warnings.join("; "));
    return failures == before;
}

// The ImageDisk mode every track of a new disc must have (apart from a track 0 of its own shape), written down here
// from what each machine's discs are, not from the program's definitions: 0/1/2 FM 500/300/250 kbps, 3/4/5 MFM.
// Single density is FM (issue #5: these came out MFM). -1: not checked.
static int expectedImdMode(const QString &name) {
    static const QHash<QString, int> m = {
        {"ibm-3740", 0}, {"zen9", 0}, {"mds-sd", 0},                       // 8-inch single density
        {"rm-sd", 2}, {"trsomsssd", 2}, {"osb1sssd", 2},                   // 5.25-inch single density
        {"acorn-z80", 2}, {"torch-cpn", 2},                                // the BBC Micro's 8271/1770 discs, FM
        {"rm-dd", 5}, {"rm-qd", 5}, {"osborne1", 5}, {"kpii", 5},         // double density (rm-*: after track 0)
        // as recorded on the discs the definitions were worked out from
        {"sanyo-mbc1200", 5}, {"nec-pc8801", 5}, {"morrow-md3", 5}, {"compupro-qd", 5}, {"epson-qx10", 5}, {"nec-apc", 3},
        {"compupro-8dd", 3}, {"itt-3290", 3},
        {"cdc-110", 3}, {"alspa-8dd", 3},                                  // 8-inch double density
    };
    return m.value(name, -1);
}

// The head number every sector ID of a new disc must hold, written down from the machines' discs: Research Machines'
// IDC and FORMAT record head 0 on side 1 too (every one of the owner's two-sided RM discs has it; issue #11). Every
// other format: the physical head (-1).
static int expectedIdHead(const QString &name) {
    static const QHash<QString, int> m = {{"rm-sd", 0}, {"rm-dd", 0}, {"rm-qd", 0}};
    return m.value(name, -1);
}

static dw::device::Kind kindOf(const QString &k) {
    if (k == "imd") return dw::device::Kind::Imd;
    if (k == "edsk") return dw::device::Kind::Edsk;
    if (k == "dsk") return dw::device::Kind::Dsk;                   // the standard CPCEMU header
    return dw::device::Kind::Raw;
}

// The system tracks of a raw image at their own size, put in here track by track as the definition gives them.
static void ownSizes(const Cpm::Format &f, dw::device::RawLayout *l) {
    if (f.t0sectrk > 0 && (f.separateSides || f.physHeads == 1)) { l->t0sectrk = f.t0sectrk; l->t0seclen = f.t0seclen; }
    else if (f.t0sectrk > 0) l->own.append({0, 0, f.t0sectrk, f.t0seclen});
    for (const Cpm::SysTracks &t : f.sysTracks)
        for (int c = t.firstCyl; c <= t.lastCyl; ++c)
            for (int h = 0; h < f.physHeads; ++h)
                if (t.side < 0 || t.side == h) l->own.append({c, h, t.sectrk, t.seclen});
}

static int formatTest(const QString &outdir, const QString &fname, const QString &kname) {
    // "NAME+ds": the double-sided disc of a format that has one (Research Machines': a separate filesystem per side)
    const bool ds = fname.endsWith("+ds");
    const Cpm::Format *lf = Cpm::findFormat(ds ? fname.chopped(3) : fname);
    if (!lf) { printf("no format %s\n", qPrintable(fname)); return 2; }
    Cpm::Format f = *lf;
    QString err;
    if (ds) {
        if (!f.twoSidedOk) { printf("%s has no double-sided disc\n", qPrintable(fname)); return 2; }
        f.separateSides = true;
        f.heads = 2;
    }
    f.derive(&err);
    dw::device::Kind kind = kindOf(kname);
    QString ext = kname == "raw" ? "img" : kname == "imd" ? "imd" : "dsk";
    QString path = outdir + "/" + fname + "." + ext;
    QDir().mkpath(outdir);
    printf("== %s as %s: %s\n", qPrintable(fname), qPrintable(kname), qPrintable(f.summary()));
    bool stamps = f.os == Cpm::Os::V3;
    dw::device::Container img;
    if (!Cpm::makeBlank(&img, kind, f, stamps, "TESTDISC", &err)) {
        printf("  FAIL makeBlank: %s\n", qPrintable(err));
        return 1;
    }
    if (!img.saveAs(path, kind, &err)) {
        // a standard DSK has one track size: a disc whose track 0 is another shape (or a boot track of its own) can't be one
        if (kind == dw::device::Kind::Dsk && err.contains("standard DSK")) { printf("  refused as a standard DSK, as it should be: %s\nok\n", qPrintable(err)); return 0; }
        printf("  FAIL saveAs: %s\n", qPrintable(err)); return 1;
    }

    // reopen with the named format
    dw::device::Container im2;
    CHECK(im2.open(path, &err), "open: " + err);
    if (kind == dw::device::Kind::Raw) {
        dw::device::RawLayout l;
        l.seclen = f.seclen; l.sectrk = f.sectrk; l.cyls = f.cylinders; l.heads = f.physHeads;
        ownSizes(f, &l);
        if (ds) l.sideBySide = true;
        CHECK(im2.setRawLayout(l, &err), err);
    }
    if (f.t0sectrk > 0)
        for (int h = 0; h < (ds ? 2 : 1); ++h) {
            const dw::device::Track *t0 = im2.track(0, h), *t1 = im2.track(1, h);
            CHECK(t0 && t0->secs.size() == f.t0sectrk && t0->secs[0].size == f.t0seclen, QString("track 0 of side %1 has its own shape").arg(h));
            if (kind == dw::device::Kind::Imd) CHECK(t0 && t1 && (t0->mode <= 2) == f.t0fm && t1->mode >= 3, QString("side %1: track 0 mode %2, track 1 mode %3").arg(h).arg(t0 ? t0->mode : -1).arg(t1 ? t1->mode : -1));
        }
    for (const Cpm::SysTracks &t : f.sysTracks)
        for (int c = t.firstCyl; c <= t.lastCyl; ++c)
            for (int h = 0; h < f.physHeads; ++h) {
                if (t.side >= 0 && t.side != h) continue;
                const dw::device::Track *d = im2.track(c, h);
                CHECK(d && d->secs.size() == t.sectrk && d->secs[0].size == t.seclen, QString("cylinder %1 side %2 has its own shape").arg(c).arg(h));
                if (kind == dw::device::Kind::Imd) CHECK(d && (d->mode <= 2) == t.fm, QString("cylinder %1 side %2: its own density").arg(c).arg(h));
            }
    if (kind == dw::device::Kind::Imd && expectedImdMode(lf->name) >= 0) {
        // every track on every side, each side's own track 0 left out (checked above)
        const int want = expectedImdMode(lf->name);
        int tracks = 0, wrong = 0;
        QString first;
        for (int h = 0; h < qMax(1, f.physHeads); ++h)
            for (int c = 0; c < f.cylinders; ++c) {
                if (f.ownTrack(c, h)) continue;
                const dw::device::Track *t = im2.track(c, h);
                ++tracks;
                if (!t || t->mode != want) {
                    if (!wrong++) first = QString("cylinder %1 head %2 mode %3").arg(c).arg(h).arg(t ? t->mode : -1);
                }
            }
        CHECK(tracks > 0 && wrong == 0, QString("ImageDisk mode %1 expected on every track: %2 of %3 differ (first %4)").arg(want).arg(wrong).arg(tracks).arg(first));
        if (!wrong) printf("  ImageDisk mode %d on all %d tracks%s\n", want, tracks, want <= 2 ? " (FM)" : " (MFM)");
    }
    if (kind != dw::device::Kind::Raw) {                                   // the head in the sector IDs (a raw file records none)
        const int fixed = expectedIdHead(lf->name);
        int secs = 0, wrong = 0;
        QString first;
        for (int h = 0; h < qMax(1, f.physHeads); ++h)
            for (int c = 0; c < f.cylinders; ++c) {
                const dw::device::Track *t = im2.track(c, h);
                if (!t) continue;
                for (const dw::device::Sector &s : t->secs) {
                    ++secs;
                    const int want = fixed >= 0 ? fixed : h;
                    if (s.h != want && !wrong++) first = QString("cylinder %1 head %2 sector %3: H = %4, expected %5").arg(c).arg(h).arg(s.r).arg(s.h).arg(want);
                }
            }
        CHECK(secs > 0 && wrong == 0, QString("the head in every sector ID: %1 of %2 differ (first %3)").arg(wrong).arg(secs).arg(first));
        if (!wrong && f.physHeads > 1) printf("  H = %s in the sector IDs of both sides\n", fixed >= 0 ? qPrintable(QString::number(fixed) + " (as the machine writes it)") : "the physical head");
    }
    if (f.dataId >= 0 && kind != dw::device::Kind::Raw) {                // reserved tracks numbered from secbase, data tracks from datasect
        const int heads = qMax(1, f.physHeads);
        bool okRes = true, okData = true;
        for (int t = 0; t < f.cylinders * heads; ++t) {
            const dw::device::Track *tr = im2.track(t / heads, t % heads);
            const int want = t < f.boottrk ? (f.secbase >= 0 ? f.secbase : 1) : f.dataId;
            if (!tr || tr->secs.isEmpty() || tr->secs.first().r != want) (t < f.boottrk ? okRes : okData) = false;
        }
        CHECK(okRes, QString("reserved tracks have sector IDs from %1").arg(f.secbase >= 0 ? f.secbase : 1));
        CHECK(okData, QString("data tracks have sector IDs from %1 (datasect)").arg(f.dataId));
    }
    std::unique_ptr<Cpm::Store> vp = Cpm::openStore(&im2, f, &err);       // the filesystem the format says: a Torch::Fs for Torch CP/N
    CHECK(vp != nullptr, "attach: " + err);
    if (!vp) return 1;
    Cpm::Store &v = *vp;
    CHECK(v.files().isEmpty(), "blank disc has files");
    CHECK(v.check().ok(), "blank disc check: " + v.check().errors.join("; "));
    if (stamps) CHECK(v.hasStamps() && v.label().present && v.label().name == "TESTDISC", "stamps/label missing on new CP/M 3 disc");

    // files of awkward sizes: empty, one byte, record and extent boundaries, several extents
    qint64 cap = v.freeBytes();
    QVector<int> sizes = {0, 1, 127, 128, 129, 1000, 16383, 16384, 16385, 40000};
    if (cap > 200 * 1024) sizes << 70000 << 131072 + 300;
    QVector<Expect> ex;
    int n = 0;
    QDateTime when(QDate(1986, 3, 14), QTime(15, 9));
    for (int s : sizes) {
        Expect e;
        e.user = n % 3 == 2 ? 3 : 0;
        e.name = QString("F%1.%2").arg(n).arg(n % 2 ? "TXT" : "BIN");
        e.data = content(s, quint32(n * 7 + 1), n % 2);
        e.attrs = n == 4 ? Cpm::AttrRO : n == 5 ? quint16(Cpm::AttrSYS | Cpm::AttrARC) : 0;
        if (v.freeBytes() < s + f.blocksize || v.freeEntries() < 4) break;
        CHECK(v.addFile(e.user, e.name, e.data, e.attrs, when, false, &err), "add " + e.name + ": " + err);
        ex << e;
        ++n;
    }
    CHECK(verify(v, ex, "after adding"), "");
    // replace refused for an existing name without replace, and for a read-only file even with it
    CHECK(!v.addFile(0, "F0.BIN", "x", 0, when, false, &err), "adding over an existing file without replace succeeded");
    CHECK(!v.addFile(ex[4].user, ex[4].name, "x", 0, when, true, &err), "replacing a read-only file succeeded");
    // replace, delete, rename (with a user change), set attributes
    ex[1].data = content(3000, 99, true);
    CHECK(v.addFile(ex[1].user, ex[1].name, ex[1].data, 0, when, true, &err), "replace: " + err);
    CHECK(v.deleteFile(ex[2].user, ex[2].name, &err), "delete: " + err);
    if (f.torch) {
        // CP/N's deletion: index address FFFF, the name kept; a new file takes the first unused or deleted slot
        const Torch::Fs &tf = dynamic_cast<Torch::Fs &>(v);
        int dead = -1;
        for (int i = 0; i < tf.directory().size() && dead < 0; ++i) if (Torch::entryIsDeleted(tf.directory()[i])) dead = i;
        CHECK(dead >= 0 && tf.directory()[dead].mid(5, 2) == "F2", "Torch: the deleted file's entry isn't marked FFFF with its name kept");
        bool earlierFree = false;
        for (int i = 0; i < dead; ++i) earlierFree |= Torch::entryIsFree(tf.directory()[i]);
        CHECK(v.addFile(0, "REUSE.TMP", "x", 0, when, false, &err), "Torch: add after delete: " + err);
        if (dead >= 0 && !earlierFree) CHECK(tf.directory()[dead].mid(5, 5) == "REUSE", "Torch: a new file didn't reuse the deleted entry");
        CHECK(v.deleteFile(0, "REUSE.TMP", &err), "Torch: delete again: " + err);
    }
    ex.removeAt(2);
    CHECK(v.rename(ex[2].user, ex[2].name, 5, "RENAMED.DOC", &err), "rename: " + err);
    ex[2].user = 5; ex[2].name = "RENAMED.DOC";
    CHECK(v.setAttrs(ex[0].user, ex[0].name, Cpm::AttrARC | Cpm::AttrF1, &err), "attrs: " + err);
    ex[0].attrs = Cpm::AttrARC | Cpm::AttrF1;
    CHECK(!v.rename(0, ex[0].name, ex[1].user, ex[1].name, &err), "rename onto an existing name succeeded");
    verify(v, ex, "after changes (staged)");
    if (stamps) {
        int i = v.indexOf(ex[3].user, ex[3].name);
        CHECK(i >= 0 && v.files()[i].created == when && v.files()[i].updated == when, "time stamps not as written");
    }
    CHECK(im2.commit(&err, false), "commit: " + err);

    // reopen by detection
    dw::device::Container im3;
    CHECK(im3.open(path, &err), "reopen: " + err);
    Detect::Result r = Detect::detect(im3);
    CHECK(!r.ranked.isEmpty(), "detection found nothing: " + r.why);
    if (!r.ranked.isEmpty()) {
        const Cpm::Format &got = r.ranked.first().fmt;
        // A raw file can't tell Microbee DS40 (40 cylinders x 2) from SS80 (80 x 1): the same bytes, so either is right.
        const bool rawDs40AsSs80 = fname == "microbee-ds40" && got.name == "microbee-ss80" && im3.kind() == dw::device::Kind::Raw;
        CHECK(got.sameLayout(f) || rawDs40AsSs80, QString("detection chose %1 (%2), not %3").arg(got.name, got.summary(), fname));
        printf("  detected: %s, confidence %s, %s\n", qPrintable(got.name), qPrintable(r.confidence), r.safeToWrite ? "writable" : "read-only");
        std::unique_ptr<Cpm::Store> v3 = Cpm::openStore(&im3, r.ranked.first().fmt, &err);
        if (v3) verify(*v3, ex, "after reopening by detection");
        else CHECK(false, "attach after detection: " + err);
    }

    QVector<Expect> ex1;                                   // what side 1 of a two-sided disc holds
    if (ds) {
        // the other side is a disc of its own: untouched so far, empty, and takes files without disturbing side 0
        auto rawLayout = [&](dw::device::Container &im) {        // a raw file has no tracks until it is given its layout
            if (kind != dw::device::Kind::Raw) return;
            dw::device::RawLayout l;
            l.seclen = f.seclen; l.sectrk = f.sectrk; l.cyls = f.cylinders; l.heads = f.physHeads;
            l.sideBySide = true; l.t0sectrk = f.t0sectrk; l.t0seclen = f.t0seclen;
            CHECK(im.setRawLayout(l, &err), err);
        };
        dw::device::Container im4;
        CHECK(im4.open(path, &err), "open for side 1: " + err);
        rawLayout(im4);
        Cpm::Format g = f;
        g.fixedHead = 1;
        g.derived = false;
        CHECK(g.derive(&err), "derive side 1: " + err);
        Cpm::Volume w;
        CHECK(w.attach(&im4, g, &err), "attach side 1: " + err);
        CHECK(w.files().isEmpty(), "side 1 of a new disc has files");
        CHECK(w.check().ok(), "side 1 blank check: " + w.check().errors.join("; "));
        for (int k = 0; k < 4; ++k) {
            Expect e;
            e.user = 0;
            e.name = QString("S1F%1.DAT").arg(k);
            e.data = content(3000 + 9000 * k, quint32(500 + k), false);
            e.attrs = 0;
            CHECK(w.addFile(e.user, e.name, e.data, e.attrs, when, false, &err), "side 1 add " + e.name + ": " + err);
            ex1 << e;
        }
        CHECK(verify(w, ex1, "side 1 after adding"), "");
        CHECK(im4.commit(&err, false), "commit side 1: " + err);
        dw::device::Container im5;
        CHECK(im5.open(path, &err), "reopen both sides: " + err);
        rawLayout(im5);
        Cpm::Volume a0, a1;
        CHECK(a0.attach(&im5, f, &err), "attach side 0 again: " + err);
        CHECK(a1.attach(&im5, g, &err), "attach side 1 again: " + err);
        CHECK(verify(a0, ex, "side 0 after side 1 was written"), "");
        CHECK(verify(a1, ex1, "side 1 after reopening"), "");
        dw::device::Container im6;
        CHECK(im6.open(path, &err), "open for detection: " + err);
        Detect::Result rr = Detect::detect(im6);
        CHECK(!rr.ranked.isEmpty() && rr.ranked.first().fmt.separateSides && rr.ranked.first().fmt.sameLayout(f),
              "detection of the finished two-sided disc: " + (rr.ranked.isEmpty() ? rr.why : rr.ranked.first().fmt.summary()));
    }

    // leave the material for the independent checks
    QFile dd(outdir + "/" + fname + ".diskdef");
    if (dd.open(QIODevice::WriteOnly)) {
        Cpm::Format plain = f;
        plain.sides = Cpm::SideOrder::Alt;     // the .logical image is already in logical track order
        dd.write((plain.toDiskdef() + "\n").toLatin1());
    }
    // Read the disc with the layout it was made with, not im3's: im3 was opened by detection, which may have chosen another
    // layout with the same bytes (a raw Microbee DS40 file reads as SS80, 80 cylinders x 1 head, so half the tracks
    // were missing and the rest at the wrong cylinders).
    dw::device::Container imL;
    CHECK(imL.open(path, &err), "open for the .logical image: " + err);
    if (kind == dw::device::Kind::Raw) {
        dw::device::RawLayout l;                     // as makeBlank lays out a raw file
        l.seclen = f.seclen; l.sectrk = f.sectrk; l.cyls = f.cylinders; l.heads = f.physHeads;
        ownSizes(f, &l);
        if (f.separateSides) l.sideBySide = true;
        CHECK(imL.setRawLayout(l, &err), "raw layout for the .logical image: " + err);
    }
    QFile lg(outdir + "/" + fname + ".logical");
    if (lg.open(QIODevice::WriteOnly)) {
        for (int t = 0; t < f.tracks; ++t)
            for (int s = 0; s < f.sectrk; ++s) {
                int c, h, i;
                Cpm::Format noSkew = f;
                noSkew.skewtab.clear(); noSkew.skew = 0;
                noSkew.derive(&err);
                noSkew.locate(t * f.sectrk + s, &c, &h, &i);
                QByteArray b;
                if (imL.sectorCount(c, h) != f.sectrk || !imL.read(c, h, i, &b) || b.size() != f.seclen)
                    b = QByteArray(f.seclen, char(0xE5));      // a track of another shape (boot area): filler
                lg.write(b);
            }
    }
    QDir().mkpath(outdir + "/" + fname + ".expect");
    for (const Expect &e : ex) {
        QString d = outdir + "/" + fname + ".expect/" + QString::number(e.user);
        QDir().mkpath(d);
        QFile o(d + "/" + e.name.toLower());
        if (o.open(QIODevice::WriteOnly)) o.write(asStored(f, e.data));
    }
    for (const Expect &e : ex1) {                         // side 1 of a two-sided disc: <format>.expect1/<u>/<name>
        QString d = outdir + "/" + fname + ".expect1/" + QString::number(e.user);
        QDir().mkpath(d);
        QFile o(d + "/" + e.name.toLower());
        if (o.open(QIODevice::WriteOnly)) o.write(e.data);
    }
    return 0;
}

static int roundtrip(const QString &path) {
    dw::device::Container img;
    QString err;
    if (!img.open(path, &err)) { printf("FAIL open %s: %s\n", qPrintable(path), qPrintable(err)); return 1; }
    QByteArray out;
    if (!img.serialize(img.kind(), &out, &err)) { printf("FAIL serialize %s: %s\n", qPrintable(path), qPrintable(err)); return 1; }
    QFile f(path);
    f.open(QIODevice::ReadOnly);
    bool same = f.readAll() == out;
    printf("%s %s (%s)\n", same ? "same" : "FAIL differs:", qPrintable(QFileInfo(path).fileName()), qPrintable(dw::device::kindName(img.kind())));
    return same ? 0 : 1;
}

static int atomic(const QString &outdir) {
    QString err;
    Cpm::Format f = *Cpm::findFormat("ibm-3740");
    f.derive(&err);
    dw::device::Container img;
    Cpm::makeBlank(&img, dw::device::Kind::Imd, f, false, QString(), &err);
    QString p = outdir + "/atomic.imd";
    QDir().mkpath(outdir);
    img.saveAs(p, dw::device::Kind::Imd, &err);
    std::unique_ptr<Cpm::Store> vp = Cpm::openStore(&img, f, &err);
    if (!vp) { printf("FAIL attach: %s\n", qPrintable(err)); return 1; }
    Cpm::Store &v = *vp;
    CHECK(v.addFile(0, "A.BIN", content(100000, 1, false), 0, QDateTime(), false, &err), "first add: " + err);
    auto snap = img.snapshot();
    int freeB = v.freeBlocks(), freeE = v.freeEntries();
    CHECK(!v.addFile(0, "HUGE.BIN", content(200000, 2, false), 0, QDateTime(), false, &err), "an add bigger than the disc succeeded");
    printf("  disc full says: %s\n", qPrintable(err));
    CHECK(img.snapshot() == snap && v.freeBlocks() == freeB && v.freeEntries() == freeE, "a failed add left changes behind");
    // fill the directory with empty files, then one more must fail cleanly
    int k = 0;
    while (v.addFile(0, QString("E%1").arg(k), QByteArray(), 0, QDateTime(), false, &err)) ++k;
    printf("  directory full after %d more files: %s\n", k, qPrintable(err));
    CHECK(v.freeEntries() == 0, "directory not full");
    CHECK(v.check().ok(), "check after filling the directory: " + v.check().errors.join("; "));
    return 0;
}

// Names holding %1 to %9 come out as they are in what a change that is refused says (core v1.13.2).
static int percentNames(const QString &format) {
    const QString name = "A%1%2.TXT", other = "B%1%2.TXT", there = name + " already exists in user 0";
    QString err;
    Cpm::Format f = *Cpm::findFormat(format);
    f.derive(&err);
    dw::device::Container img;
    Cpm::makeBlank(&img, dw::device::Kind::Raw, f, false, QString(), &err);
    std::unique_ptr<Cpm::Store> v = Cpm::openStore(&img, f, &err);
    if (!v) { printf("FAIL attach: %s\n", qPrintable(err)); return 1; }
    auto add = [&](const QString &n) { return v->addFile(0, n, "text", 0, QDateTime(), false, &err); };
    CHECK(add(name) && add(other), "adds: " + err);
    CHECK(!add(name) && err == there, "a name that is there: " + err);
    CHECK(!v->rename(0, other, 0, name, &err) && err == there, "a rename to it: " + err);
    CHECK(v->deleteFile(0, other, &err), "delete: " + err);
    const QVector<dw::fs::Deleted> gone = v->deletedFiles();
    CHECK(gone.size() == 1 && !v->undelete(gone[0].key, 0, name, &err) && err == there, "undelete as it: " + err);
    if (format == "torch-cpn") return failures;             // (its "not found" puts the user first)
    const QString missing = other + " is not in user 0";
    CHECK(!v->deleteFile(0, other, &err) && err == missing, "delete what isn't there: " + err);
    CHECK(!v->rename(0, other, 0, "C.TXT", &err) && err == missing, "rename it: " + err);
    CHECK(!v->setAttrs(0, other, 0, &err) && err == missing, "its attributes: " + err);
    return failures;
}

// The definitions from the 22DISK list: every one is good, has a name of its own, and is a layout that neither the built-in
// file nor cpmtools' has (which may leave the number of sides open).
static void listedDefinitions() {
    QFile f(":/diskdefs/22disk");
    CHECK(f.open(QIODevice::ReadOnly), "the 22DISK definitions aren't compiled in");
    QStringList warnings;
    const auto listed = Cpm::parseDiskdefs(QString::fromUtf8(f.readAll()), "22DISK list", &warnings);
    CHECK(warnings.isEmpty(), warnings.join("; "));
    for (const Cpm::Format &l : listed) {
        const Cpm::Format *in = Cpm::findFormat(l.name);
        CHECK(in && in->standing() == (l.untried ? 2 : 1), l.name + " isn't in the library, or has another standing");
        CHECK(l.name.startsWith("22disk-") && !l.desc.isEmpty() && l.source.startsWith("22DISK "), l.name + ": name, desc or source");
        for (const Cpm::Format &k : Cpm::library()) {
            if (k.name == l.name) continue;
            Cpm::Format other = k;                               // with the other number of sides, where it doesn't say
            QString err;
            other.heads = k.physHeads == 1 ? 2 : 1;
            other.derived = false;
            const bool same = k.sameLayout(l) || (k.heads == 0 && k.tracks % 2 == 0 && other.derive(&err) && other.sameLayout(l));
            CHECK(!same, l.name + " is the same layout as " + k.name);
        }
    }
    printf("%d definitions from the 22DISK list\n", int(listed.size()));
}

// A definition written out (as a confirmed format is remembered, and as the user copies it) and read again is the same layout.
static void definitionsWrittenOut() {
    for (const Cpm::Format &f : Cpm::library()) {
        QStringList warnings;
        const auto back = Cpm::parseDiskdefs(f.toDiskdef(), "written out", &warnings);
        CHECK(back.size() == 1 && warnings.isEmpty(), f.name + " written out isn't understood: " + warnings.join("; "));
        if (back.size() == 1) CHECK(back.first().sameLayout(f), f.name + " written out and read again is another layout");
    }
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QStringList a = app.arguments().mid(1);
    QStringList warn;
    Cpm::setExtraDiskdefFiles({}, &warn);
    int rc;
    if (a.size() >= 2 && a[0] == "roundtrip") {
        rc = 0;
        for (const QString &p : a.mid(1)) rc |= roundtrip(p);
        return rc;
    }
    bool force = a.removeAll("--force") > 0;      // addto: write with the best reading even if not confirmed
    if (a.size() == 4 && a[0] == "addto") {
        // addto <image> <NAME.EXT> <size>: detect, add a file, save; writes <image>.added (the content) beside it
        dw::device::Container img;
        QString err;
        if (!img.open(a[1], &err)) { printf("FAIL open: %s\n", qPrintable(err)); return 1; }
        Detect::Result r = Detect::detect(img);
        if (r.ranked.isEmpty() || (!r.safeToWrite && !force)) { printf("FAIL: detection not confident enough to write (%s)\n", qPrintable(r.why)); return 1; }
        std::unique_ptr<Cpm::Store> vp = Cpm::openStore(&img, r.ranked.first().fmt, &err);
        if (!vp) { printf("FAIL attach: %s\n", qPrintable(err)); return 1; }
        Cpm::Store &v = *vp;
        QByteArray d = content(a[3].toInt(), 4242, true);
        if (!v.addFile(0, a[2], d, 0, QDateTime(), true, &err)) { printf("FAIL add: %s\n", qPrintable(err)); return 1; }
        if (!img.commit(&err, true)) { printf("FAIL commit: %s\n", qPrintable(err)); return 1; }
        QFile o(a[1] + ".added");
        o.open(QIODevice::WriteOnly);
        o.write(d);
        printf("added %s (%d bytes) using %s\n", qPrintable(a[2]), d.size(), qPrintable(r.ranked.first().fmt.name));
        return 0;
    }
    if (a.size() == 1 && a[0] == "library") {
        // a built-in definition that replaces a cpmtools one must describe the same layout
        QFile f(":/diskdefs/cpmtools");
        f.open(QIODevice::ReadOnly);
        QVector<Cpm::Format> ct = Cpm::parseDiskdefs(QString::fromUtf8(f.readAll()), "cpmtools", nullptr);
        int n = 0;
        for (const Cpm::Format &b : Cpm::library()) {
            if (b.origin != "built-in") continue;
            for (Cpm::Format c : ct) {
                if (c.name != b.name) continue;
                ++n;
                if (c.heads == 0 && b.heads) { c.heads = b.heads; c.sides = b.sides; QString e; c.derive(&e); }
                CHECK(c.sameLayout(b), QString("built-in %1 differs from cpmtools': %2 vs %3").arg(b.name, b.summary(), c.summary()));
                CHECK(c.dirBlocks == b.dirBlocks, QString("built-in %1 reserves %2 directory blocks, cpmtools %3").arg(b.name).arg(b.dirBlocks).arg(c.dirBlocks));
            }
        }
        printf("%d built-in definitions replace cpmtools ones\n", n);
        // a withdrawn cpmtools definition (microbee40: a "40 track" disc on one side) is in cpmtools' file but not the library
        for (const QString &w : Cpm::withdrawnFormats()) {
            bool inCpmtools = false;
            for (const Cpm::Format &c : ct) inCpmtools |= c.name.toLower() == w;
            CHECK(inCpmtools, "withdrawn " + w + " isn't in cpmtools' file (stale withdraw line?)");
            CHECK(!Cpm::findFormat(w), "withdrawn " + w + " is still in the library");
        }
        CHECK(Cpm::withdrawnFormats().contains("microbee40"), "microbee40 isn't withdrawn");
        printf("%d cpmtools definitions withdrawn\n", int(Cpm::withdrawnFormats().size()));
        listedDefinitions();
        definitionsWrittenOut();
        printf("%s\n", failures ? "FAILURES" : "ok");
        return failures ? 1 : 0;
    }
    if (a.size() == 1 && a[0] == "complement") {
        // Some Sharp formats (sds400): every byte stored inverted. Take a blank disc, invert it as the machine would have, and use it with
        // "complement yes": the directory reads blank, a file goes in and comes out, and the bytes on the disc are the
        // inverse of what an ordinary disc holds for the same file.
        QString err;
        const Cpm::Format *base = Cpm::findFormat("ibm-3740");
        dw::device::Container plain, inv;
        CHECK(Cpm::makeBlank(&plain, dw::device::Kind::Imd, *base, false, QString(), &err), err);
        CHECK(Cpm::makeBlank(&inv, dw::device::Kind::Imd, *base, false, QString(), &err), err);
        for (int c = 0; c < inv.cylinders(); ++c)
            for (int h = 0; h < inv.heads(); ++h)
                for (int i = 0; i < inv.sectorCount(c, h); ++i) {
                    QByteArray sec;
                    CHECK(inv.read(c, h, i, &sec), "read");
                    Cpm::invertBytes(&sec);
                    CHECK(inv.write(c, h, i, sec, &err), err);
                }
        Cpm::Format cf = *base;
        cf.complement = true;
        cf.derived = false;
        CHECK(cf.derive(&err), err);
        Cpm::Volume vp, vi;
        CHECK(vp.attach(&plain, *base, &err), err);
        CHECK(vi.attach(&inv, cf, &err), err);
        CHECK(vi.files().isEmpty(), "the inverted blank disc reads as empty");
        QByteArray data;
        for (int i = 0; i < 5000; ++i) data.append(char(i * 7 + 3));
        CHECK(vp.addFile(0, "TEST.BIN", data, 0, QDateTime(), false, &err), err);
        CHECK(vi.addFile(0, "TEST.BIN", data, 0, QDateTime(), false, &err), err);
        QByteArray back;
        const int ix = vi.indexOf(0, "TEST.BIN");
        CHECK(ix >= 0 && vi.readFile(vi.files()[ix], &back, &err) && back.left(data.size()) == data, "the file reads back from the inverted disc");
        bool same = true;
        for (int c = 0; c < plain.cylinders() && same; ++c)
            for (int h = 0; h < plain.heads() && same; ++h)
                for (int i = 0; i < plain.sectorCount(c, h) && same; ++i) {
                    QByteArray a1, b1;
                    plain.read(c, h, i, &a1); inv.read(c, h, i, &b1);
                    Cpm::invertBytes(&b1);
                    same = a1 == b1;
                }
        CHECK(same, "every sector of the inverted disc is the inverse of the ordinary disc's");
        printf("%s\n", failures ? "FAILURES" : "ok");
        return failures ? 1 : 0;
    }
    if (a.size() == 2 && a[0] == "atomic") rc = atomic(a[1]);
    else if (a.size() == 1 && a[0] == "percent") rc = percentNames("ibm-3740") | percentNames("torch-cpn");
    else if (a.size() == 3) rc = formatTest(a[0], a[1], a[2]);
    else { printf("usage: fstest <outdir> <format> <raw|imd|edsk> | roundtrip <image>... | atomic <outdir>\n"); return 2; }
    printf("%s\n", failures ? qPrintable(QString("%1 FAILURES").arg(failures)) : "ok");
    return rc || failures ? 1 : 0;
}
