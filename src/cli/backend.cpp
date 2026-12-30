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
#include "backend.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QUuid>
#include <algorithm>

#include "../cpmformat.h"
#include "../cpmfs.h"
#include "../cpmsystem.h"
#include "../cpmvolume.h"
#include "../detect.h"
#include "../hostpolicy.h"
#include "../natsets.h"

using namespace dw::cli;

namespace CpmCli {

// ------------------------------------------------------------------------------------------------ the opened image

static QString tempBeside(const QString &file) {
    const QFileInfo fi(file);
    return fi.absoluteDir().filePath(QString(".dwconv-%1-%2").arg(QUuid::createUuid().toString(QUuid::Id128).left(8), fi.fileName()));
}

// --sides and --to-sides, checked already.
static Cpm::RawSides rawSides(const QString &order) {
    return order == "interleaved" ? Cpm::RawSides::Interleaved : order == "sequential" ? Cpm::RawSides::Sequential : Cpm::RawSides::Auto;
}

// Why a disc whose format isn't confirmed opens read-only, and what to do about it: the CLI's own words for the
// detection's "confirm the format" (the GUI's are the menu's).
static QString unconfirmedReason(const Detect::Result &r) {
    if (r.ranked.isEmpty()) return QString();
    const Detect::Candidate &c = r.ranked.first();
    if (!c.fromLibrary) return "the format is not in the library; see the definition under info";
    const QString &origin = c.fmt.origin;
    if (origin == "built-in" || origin == "cpmtools" || origin.isEmpty() || c.fmt.standing() > 0)
        return QString("the format is not confirmed; use --format=%1").arg(c.fmt.name);
    return QString("the format is not confirmed; use --diskdefs=%1 --format=%2").arg(origin, c.fmt.name);
}

// Why a disc read with --format opens read-only.
static QString unreadableAs(const QString &format) {
    return QString("the directory doesn't read as %1's: leave --format out to have the format worked out").arg(format);
}

// The container a file name asks for, when --container isn't given (issue #11): .imd ImageDisk, .td0 TeleDisk (which
// can't be written: refused, as --container=td0 is), a raw image's usual names raw. A .dsk name can be either DSK, so it
// needs --container=dsk or edsk (false, with the words). Any other name: "" (new: ImageDisk; convert: the image's own).
static bool containerFromName(const QString &file, QString *container, QString *err, int *exit) {
    const QString ext = QFileInfo(file).suffix().toLower();
    if (ext == "imd") *container = "imd";
    else if (ext == "td0") *container = "td0";
    else if (ext == "img" || ext == "ima" || ext == "raw" || ext == "dsd" || ext == "ssd") *container = "raw";
    else if (ext == "dsk") {
        *err = "a .dsk file can be a standard or an extended DSK file: name --container=dsk or --container=edsk";
        *exit = ExitUsage;
        return false;
    } else container->clear();
    return true;
}

class Image : public OpenedImage {
public:
    Cpm::OpenedDisc od;
    Detect::Result det;
    QString charset = "ascii";

    dw::fs::Disc &disc() override { return od.disc(); }
    bool save(bool backup, QString *err) override { return od.save(err, backup); }
    QString volumeNote(int mount) const override {
        // (sides in formats of their own: which, as the format shown is the first's)
        if (od.store(1) && !od.store(1)->format().sameLayout(od.store(0)->format())) return od.store(mount)->format().name;
        return !det.ranked.isEmpty() && !det.ranked.first().fromLibrary ? QString("detected - see info") : QString();
    }
    QString readOnlyWhy() const override {
        const auto &mounts = const_cast<Image *>(this)->od.disc().mounts();
        return det.safeToWrite || mounts.isEmpty() ? QString() : mounts[0].readOnlyWhy;
    }

    QString volName(int mount) const override {
        const auto &m = const_cast<Image *>(this)->od.disc().mounts();
        if (m.size() == 1) return m[0].vol && m[0].vol->fsId() == "torch" ? "torch" : "cpm";
        return OpenedImage::volName(mount);
    }

    QJsonObject app() const override {
        QJsonObject o;
        const Cpm::Format &f = const_cast<Image *>(this)->od.disc().mounts().isEmpty()
                                   ? Cpm::Format() : static_cast<Cpm::CpmVolume *>(const_cast<Image *>(this)->od.disc().mounts()[0].vol.get())->cpm()->format();
        QJsonObject fmt;
        fmt["name"] = f.name;
        fmt["description"] = f.desc;
        fmt["origin"] = f.origin;
        fmt["summary"] = f.summary();
        fmt["diskdef"] = f.toDiskdef();
        o["format"] = fmt;
        o["fromLibrary"] = !det.ranked.isEmpty() && det.ranked.first().fromLibrary;
        const auto &mounts = const_cast<Image *>(this)->od.disc().mounts();
        o["kind"] = !mounts.isEmpty() && mounts[0].vol ? mounts[0].vol->fsId() : QString("cpm");   // "torch" or "cpm"
        o["os"] = Cpm::osName(f.os);
        o["separateSides"] = f.separateSides;
        o["confidence"] = det.confidence;
        o["safeToWrite"] = det.safeToWrite;
        o["why"] = det.why;
        o["physical"] = det.physical;
        o["charset"] = charset;
        const auto &ms = const_cast<Image *>(this)->od.disc().mounts();
        bool lower = !ms.isEmpty() && static_cast<Cpm::CpmVolume *>(ms[0].vol.get())->lowerNames();
        o["lowerCaseNames"] = lower;
        return o;
    }

    // system --put
    bool putSystem(const Cpm::Format &f, const Cpm::System &s, const QVector<Cpm::ArchivedSystem> &archive,
                   const SystemOptions &o, QJsonObject *result, QStringList *text, QString *err, int *exit) {
        const Cpm::ArchivedSystem *a = Cpm::findArchived(archive, o.put);
        *exit = ExitNotFound;
        if (!a) {
            *err = QString("no \"%1\" in the archive (system --list)").arg(o.put.trimmed());
            return false;
        }
        *exit = ExitConflict;
        if (s.state != Cpm::System::Blank && s.state != Cpm::System::NoTracks && !o.replace) {
            *err = "this disc has something on its system tracks already: use --replace";
            return false;
        }
        *exit = ExitUnsupported;
        if (!Cpm::putSystem(&od.container(), f, *a, err)) return false;
        *text = QStringList{QString("put \"%1\" on the system tracks").arg(a->name)};
        if (a->format != f.name) *text << QString("it is from a %1 disc, so it may not start this one").arg(a->format);
        *result = QJsonObject{{"put", a->name}, {"from", a->format}};
        return true;
    }

    bool systemTracks(int mount, const SystemOptions &o, QJsonObject *result, QStringList *text, QString *err,
                      int *exit) override {
        const Cpm::Format f = od.store(mount)->format();
        const Cpm::System s = Cpm::readSystem(od.container(), f);
        const QString disc = QFileInfo(od.path()).fileName();
        *text = Cpm::systemText(s);
        QStringList alike;
        const QVector<Cpm::ArchivedSystem> archive = Cpm::archivedSystems();
        const QString same = Cpm::sameArchivedSystem(od.container(), f, s, archive, &alike);
        if (!same.isEmpty()) alike << QString("In the archive already, as \"%1\".").arg(same);
        *text += alike;
        QJsonObject parts;
        const QMap<QString, QByteArray> bytes{{"ccp", s.ccp}, {"bdos", s.bdos}, {"bios", s.bios}};
        const auto sums = Cpm::partChecksums(s);
        for (const auto &p : sums) parts[p.first] = QJsonObject{{"size", bytes[p.first].size()}, {"sha256", p.second}};
        const auto files = Cpm::systemFiles(s, disc);
        *result = QJsonObject{{"state", s.word()}, {"version", s.version}, {"tracks", s.tracks.size()},
                              {"size", s.whole.size()}, {"unread", s.unread}, {"parts", parts},
                              {"archive", QJsonArray::fromStringList(alike)}};
        if (!s.bdos.isEmpty()) (*result)["bdosAddress"] = s.address;
        if (!o.put.isEmpty()) return putSystem(f, s, archive, o, result, text, err, exit);
        if (o.extractTo.isEmpty() && o.archiveAs.isEmpty()) return true;
        *exit = ExitUnsupported;
        if (s.state != Cpm::System::Cpm && s.state != Cpm::System::Other) {
            *err = "this disc has no system to copy out";
            return false;
        }
        *exit = ExitConflict;
        const QStringList there = o.extractTo.isEmpty() ? QStringList() : Cpm::systemFilesThere(s, disc, o.extractTo);
        if (!there.isEmpty() && !o.replace) {
            *err = there.join(", ") + ": already there, use --replace";
            return false;
        }
        if (!o.archiveAs.isEmpty()) {
            const QString path = Cpm::archivedSystemPath(o.archiveAs, err);
            if (path.isEmpty()) { *exit = ExitUsage; return false; }
            if (!same.isEmpty()) {
                *err = QString("this very system is in the archive already, as \"%1\"").arg(same);
                return false;
            }
            if (QFileInfo::exists(path) && !o.replace) {
                *err = o.archiveAs.trimmed() + " is in the archive already: use --replace";
                return false;
            }
        }
        *exit = ExitFailed;
        if (!o.extractTo.isEmpty()) {
            QJsonArray names;
            for (const auto &p : files) names.append(p.first);
            if (!o.dryRun && !Cpm::extractSystem(s, disc, o.extractTo, err)) return false;
            (*result)["extracted"] = names;
            for (const auto &p : files) *text << "extracted " + p.first;
        }
        if (!o.archiveAs.isEmpty()) {
            if (!o.dryRun && !Cpm::archiveSystem(od.container(), f, s, o.archiveAs, o.note, err)) return false;
            (*result)["archived"] = o.archiveAs.trimmed();
            *text << QString("archived as \"%1\"").arg(o.archiveAs.trimmed());
        }
        return true;
    }

    // The character set for names and text, and lower-case names kept in the case given when the disc holds any
    // (as the main window sets them when it opens a disc).
    void setCharset(const QString &id) override {
        charset = Nat::find(id).id;
        for (const auto &m : std::as_const(od.disc().mounts())) {
            auto *v = static_cast<Cpm::CpmVolume *>(m.vol.get());
            v->setCharset(charset, Nat::usesLowerCase({v->cpm()}));
        }
    }

    bool convertSides(const QString &, QString *err, int *exit) override {
        *err = "name OUT: cpmdw changes the order of the sides in a copy, not in the image itself";
        *exit = ExitUsage;
        return false;
    }

    bool convertTo(const QString &out, const ConvertOptions &o, QJsonObject *result, QString *err, int *exit) override {
        using dw::device::Kind;
        QString container = o.container;
        if (container.isEmpty() && !containerFromName(out, &container, err, exit)) return false;
        Kind to = od.container().kind();
        if (container == "raw") to = Kind::Raw;
        else if (container == "imd") to = Kind::Imd;
        else if (container == "dsk") to = Kind::Dsk;
        else if (container == "edsk") to = Kind::Edsk;
        else if (container == "td0") to = Kind::Td0;
        if (to == Kind::Td0) { *err = "TeleDisk files can be read but not written: name --container=raw, imd, dsk or edsk"; *exit = ExitUnsupported; return false; }
        dw::device::Container x = od.container();
        x.discardPending();
        QVector<Cpm::Format> fmts;
        for (const auto &m : std::as_const(od.disc().mounts())) fmts << static_cast<Cpm::CpmVolume *>(m.vol.get())->cpm()->format();
        auto verify = [fmts](dw::device::Container &written, QString *e) {
            for (Cpm::Format f : fmts) {
                f.derived = false;
                const std::unique_ptr<Cpm::Store> v = Cpm::openStore(&written, f, e);
                if (!v) { *e = "the copy can't be read back: " + *e; return false; }
                const Cpm::Report r = v->check();
                if (!r.ok()) { *e = "the copy fails its check: " + r.errors.join("; "); return false; }
            }
            return true;
        };
        if (!o.track0.isEmpty() && to != Kind::Raw) { *err = "--track0 is for a raw image (--container=raw)"; *exit = ExitUsage; return false; }
        if (!o.toSides.isEmpty() && (to != Kind::Raw || fmts.isEmpty() || fmts.first().physHeads != 2)) {
            *err = to != Kind::Raw ? "--to-sides is for a raw image (--container=raw)" : "--to-sides: this disc is read as one with only one side (if it has two, say how they are kept: --sides)";
            *exit = ExitUsage;
            return false;
        }
        const Cpm::Track0Raw t0 = o.track0 == "own" ? Cpm::Track0Raw::Own : o.track0 == "padded" ? Cpm::Track0Raw::Padded : Cpm::Track0Raw::Keep;
        if (!(!fmts.isEmpty() ? Cpm::saveDiscAs(&x, fmts.first(), out, to, t0, rawSides(o.toSides), verify, err) : x.saveAs(out, to, err, verify))) {
            *exit = ExitSave;
            return false;
        }
        QJsonObject r;
        r["container"] = dw::device::kindName(to);
        r["size"] = double(QFileInfo(out).size());
        *result = r;
        return true;
    }
};

// ------------------------------------------------------------------------------------------------ the Backend

dw::fs::OtherApp Backend::self() const { return dw::fs::cpmDiskWrangler(); }

bool Backend::loadDiskdefs(const QStringList &files, QStringList *warnings, QString *err, int *exit) {
    if (files == m_loaded) return true;
    for (const QString &f : files)
        if (!QFileInfo::exists(f)) { *err = f + ": no such diskdefs file"; *exit = ExitNotFound; return false; }
    QStringList all;
    Cpm::setExtraDiskdefFiles(files, &all);
    // only what the files given said: the built-in and cpmtools definitions are the program's own business
    for (const QString &w : std::as_const(all))
        if (warnings && std::any_of(files.begin(), files.end(), [&w](const QString &f) { return w.startsWith(f + ": "); })) *warnings << w;
    m_loaded = files;
    return true;
}

static const Nat::Set *charsetNamed(const QString &id) {
    for (const Nat::Set &s : Nat::sets()) if (s.id == id) return &s;
    return nullptr;
}

static bool stop(OpenOutcome *out, OpenOutcome::Status status, const QString &message) {
    out->status = status;
    out->message = message;
    return false;
}

static bool knownCharset(const QString &id, OpenOutcome *out) {
    if (id.isEmpty() || charsetNamed(id)) return true;
    QStringList ids;
    for (const Nat::Set &s : Nat::sets()) ids << s.id;
    return stop(out, OpenOutcome::Usage, QString("--charset: unknown set '%1' (%2)").arg(id, ids.join(", ")));
}

// The format --format names, worked out.
static bool namedFormat(const QString &name, Cpm::Format *f, OpenOutcome *out) {
    const Cpm::Format *lib = Cpm::findFormat(name);
    if (!lib) {
        const QString skipped = Cpm::whySkipped(name);
        return stop(out, OpenOutcome::Usage,
                    skipped.isEmpty() ? QString("--format: no format called '%1' (cpmdw new --list)").arg(name)
                                      : QString("--format: no format called '%1': %2").arg(name, skipped));
    }
    *f = *lib;
    QString err;
    return f->derived || f->derive(&err) || stop(out, OpenOutcome::Failed, err);
}

// A format that also exists with a separate disc on each side (Research Machines'), named for a disc that detection
// reads that way with a sensible side 1: f becomes that reading, so side 1 stays reachable (issue #10: a new
// --separate-sides disc opened read-only, and naming the format read only side 0). A raw file then keeps the layout
// detection read it with.
static bool readsPerSide(dw::device::Container &c, Cpm::RawSides sides, Cpm::Format *f) {
    if (!f->twoSidedOk || f->physHeads != 1) return false;
    const Detect::Result d = Detect::detect(c, QString(), 25, sides);
    for (const Detect::Candidate &k : d.ranked) {
        if (!k.fromLibrary || !k.fmt.separateSides || k.fmt.name != f->name) continue;
        QString err;
        if (c.kind() == dw::device::Kind::Raw && !c.setRawLayout(k.raw, &err)) return false;
        Cpm::Format s1 = k.fmt;
        s1.fixedHead = 1;
        s1.derived = false;
        if (Detect::evaluate(c, s1, true).directory <= -5) return false;             // (detection's own test of side 1)
        *f = k.fmt;
        return true;
    }
    return false;
}

// Whether the disc's tracks can be f's. (A raw file has none until it is read as f.)
static bool fitsFormat(const dw::device::Container &c, const Cpm::Format &f, const QString &name, OpenOutcome *out) {
    if (c.kind() == dw::device::Kind::Raw) return true;
    const dw::device::Shape sh = c.shape();
    if (!Cpm::tracksFit(c, f))
        return stop(out, OpenOutcome::Failed, QString("--format %1: this disc's tracks hold %2 x %3-byte sectors")
                                                  .arg(name, QString::number(sh.sectrk), QString::number(sh.seclen)));
    if (f.physHeads > c.heads())
        return stop(out, OpenOutcome::Failed, QString("--format %1: this disc has only one side").arg(name));
    return true;
}

// The disc read as --format says. The reading is confirmed, unless what it takes for the directory is mostly nonsense:
// writing there would damage a disc of another format.
static bool readAsNamed(dw::device::Container &c, const QString &name, Cpm::RawSides sides, Detect::Result *r, OpenOutcome *out) {
    Cpm::Format f;
    if (!namedFormat(name, &f, out)) return false;
    Detect::Candidate cand;
    QString err;
    if (readsPerSide(c, sides, &f)) {                      // (a raw file has the layout detection read it with)
        cand = Detect::evaluate(c, f, true);
        if (cand.directory < -1e8) err = cand.evidence.join("; ");
    } else if (!fitsFormat(c, f, name, out)) {
        return false;
    } else {
        Detect::evaluateChosen(c, f, &cand, &err, sides);
    }
    if (!err.isEmpty()) return stop(out, OpenOutcome::Failed, QString("--format %1: %2").arg(name, err));
    f.fixedHead = cand.fmt.fixedHead;
    if (cand.fmt.physHeads == f.physHeads) cand.fmt = f;             // (else read with the sides it doesn't give)
    cand.fromLibrary = true;
    cand.raw = c.rawLayout();
    cand.evidence << "the format was named with --format";
    r->ranked << cand;
    r->safeToWrite = !Detect::readsAsNonsense(cand);
    r->confidence = r->safeToWrite ? "high" : "low";
    r->why = r->safeToWrite ? QString("the format was named on the command line")
                            : QString("the format was named on the command line, but the disc has no directory that "
                                      "reads as %1's").arg(name);
    r->physical = dw::device::kindName(c.kind());
    return true;
}

OpenOutcome Backend::open(const QString &path, const OpenOptions &o) {
    OpenOutcome out;
    QString err;
    int code = ExitFailed;
    if (!knownCharset(o.charset, &out)) return out;
    if (!loadDiskdefs(o.diskdefs, nullptr, &err, &code)) {
        stop(&out, code == ExitNotFound ? OpenOutcome::NotFound : OpenOutcome::Failed, err);
        return out;
    }
    dw::device::Container c;
    if (!c.open(path, &err)) { stop(&out, OpenOutcome::Failed, path + ": " + err); return out; }
    out.container = containerInfo(path, c);

    Detect::Result r;
    if (o.format.isEmpty()) r = Detect::detect(c, QString(), 25, rawSides(o.sides));
    else if (!readAsNamed(c, o.format, rawSides(o.sides), &r, &out)) return out;
    const dw::fs::Verdict v = Cpm::verdict(c, path, r);
    resolveVerdict(v, o.fs, &out);
    if (out.status != OpenOutcome::Ok) return out;
    const dw::fs::Candidate &cand = v.ranked[out.chosen];
    if (!cand.supported) {
        stop(&out, OpenOutcome::Unsupported, cand.description + ": this program can't open it");
        return out;
    }
    if (r.ranked.isEmpty()) { stop(&out, OpenOutcome::Unrecognised, "no CP/M reading of this disc"); return out; }
    std::unique_ptr<Image> img(new Image);
    img->det = r;
    if (!r.safeToWrite) img->od.setReadOnly(o.format.isEmpty() ? unconfirmedReason(r) : unreadableAs(o.format));
    if (!img->od.open(path, r.ranked.first(), &err)) { stop(&out, OpenOutcome::Failed, err); return out; }
    img->setCharset(o.charset.isEmpty() ? QString("ascii") : o.charset);
    // (info shows the reading's notes)
    for (const dw::fs::Disc::Mount &m : std::as_const(img->od.disc().mounts())) {
        const QString note = static_cast<Cpm::CpmVolume *>(m.vol.get())->neverWrittenNote();
        if (!note.isEmpty())
            out.verdict.ranked[out.chosen].notes << (img->od.sides() > 1 ? m.label + ": " + note : note);
    }
    out.image = std::move(img);
    return out;
}

QJsonArray Backend::archivedSystems(QStringList *text) const {
    QJsonArray out;
    const auto archive = Cpm::archivedSystems();
    for (const Cpm::ArchivedSystem &a : archive) {
        QJsonObject o{{"name", a.name}, {"state", a.system.word()}, {"version", a.system.version}, {"format", a.format},
                      {"from", a.from}, {"saved", a.saved}, {"note", a.note}, {"sha256", a.checksum}};
        out.append(o);
        QStringList l{a.name, a.system.version.isEmpty() ? a.system.word() : a.system.version, a.format, "from " +
            a.from};
        if (!a.note.isEmpty()) l << a.note;
        *text << l.join("  -  ");
    }
    if (out.isEmpty()) *text << "none kept yet (system IMAGE --archive=NAME)";
    return out;
}

QJsonArray Backend::formats() const {
    QJsonArray a;
    const auto presets = Cpm::libraryPresets();
    for (const dw::fs::Preset &p : presets) {     // the library's floppy formats, from the presets registry
        QJsonObject o;
        o["id"] = p.id;
        o["name"] = p.name;
        o["description"] = p.notes;
        o["os"] = p.extra.value("os").toString();
        o["doubleSided"] = p.doubleSided;
        o["separateSidesOk"] = p.extra.value("separateSidesOk").toBool();
        o["summary"] = p.extra.value("summary").toString();
        o["origin"] = p.extra.value("origin").toString();
        a.append(o);
    }
    return a;
}

bool Backend::create(const QString &file, const NewOptions &n, QString *err, int *exit) {
    using dw::device::Kind;
    const Cpm::Format *lib = Cpm::findFormat(n.format);
    if (!lib || lib->offsetSectors) {
        const QString skipped = lib ? QString() : Cpm::whySkipped(n.format);
        *err = skipped.isEmpty() ? QString("unknown format '%1' (cpmdw new --list)").arg(n.format) : QString("unknown format '%1': %2").arg(n.format, skipped);
        *exit = ExitUsage;
        return false;
    }
    if (lib->untried) {
        *err = QString("%1 hasn't been tried on a real disc, so new ones aren't made").arg(lib->name);
        *exit = ExitUnsupported;
        return false;
    }
    if (lib->existingOnly) {
        *err = QString("%1 is for existing discs only: a new one can't be given the shape of its system tracks yet").arg(lib->name);
        *exit = ExitUnsupported;
        return false;
    }
    QString container = n.container;
    if (container.isEmpty() && !containerFromName(file, &container, err, exit)) return false;
    Kind kind = Kind::Imd;
    if (lib->rawOnly()) {                       // a hard disc's layout: only a raw image holds it, so that is the default
        if (!container.isEmpty() && container != "raw") {
            *err = QString("%1 has %2 sectors to a track: an ImageDisk or DSK file can't hold it, only a raw image (--container=raw)")
                       .arg(lib->name, QString::number(lib->sectrk));
            *exit = ExitUsage;
            return false;
        }
        kind = Kind::Raw;
    } else if (container == "raw") kind = Kind::Raw;
    else if (container == "imd" || container.isEmpty()) kind = Kind::Imd;
    else if (container == "dsk") kind = Kind::Dsk;
    else if (container == "edsk") kind = Kind::Edsk;
    else if (container == "td0" && n.container.isEmpty()) { *err = "TeleDisk files can be read but not written: name --container=raw, imd, dsk or edsk"; *exit = ExitUnsupported; return false; }
    else { *err = "--container is raw, imd, dsk or edsk"; *exit = container == "td0" ? ExitUnsupported : ExitUsage; return false; }
    Cpm::Format f = *lib;
    if (n.separateSides) {
        Cpm::Format g;
        if (!Cpm::separateSidesVariant(*lib, &g, err)) { *exit = ExitUnsupported; return false; }
        f = g;
    }
    if (!n.label.isEmpty() && !n.stamps) { *err = "--label needs --stamps (a label belongs to a CP/M 3 disc with time stamps)"; *exit = ExitUsage; return false; }
    dw::device::Container img;
    if (!n.track0.isEmpty() && kind != Kind::Raw) { *err = "--track0 is for a raw image (--container=raw)"; *exit = ExitUsage; return false; }
    if (rawSides(n.sides) != Cpm::RawSides::Auto && (kind != Kind::Raw || f.physHeads != 2)) {
        *err = kind != Kind::Raw ? "--sides is for a raw image (--container=raw)" : "--sides: " + f.name + " has only one side";
        *exit = ExitUsage;
        return false;
    }
    const Cpm::Track0Raw t0 = n.track0 == "padded" ? Cpm::Track0Raw::Padded : Cpm::Track0Raw::Own;
    if (!Cpm::makeBlank(&img, kind, f, n.stamps, n.label.toUpper(), err, t0, rawSides(n.sides))) {
        *exit = ExitFailed;
        return false;
    }
    const QString tmp = tempBeside(file);
    if (!img.saveAs(tmp, kind, err)) { QFile::remove(tmp); *exit = ExitSave; return false; }
    img.close();                                // a raw container keeps the file it saved open: Windows can't rename an open file
    QFile::remove(file);
    if (!QFile::rename(tmp, file)) { *err = "cannot write " + file; QFile::remove(tmp); *exit = ExitSave; return false; }
    return true;
}

std::shared_ptr<dw::xfer::HostPolicy> Backend::hostPolicy(const GetOptions &o, QString *, int *) {
    return std::make_shared<RetroFiles::CpmPolicy>(o.userFolders == "on", o.trim);
}

// The core's host reader with this program's rules (RetroFiles::cpmHostRead: the .inf rule, 16 MB). The run stops at
// a file that can't be read or isn't there, else at a file too large, with the words cpmdw has always used.
bool Backend::readHost(const QStringList &paths, const PutOptions &, QVector<dw::TransferItem> *items, QStringList *, QString *err, int *exit) {
    QVector<dw::xfer::HostReadError> errors;
    const QVector<dw::TransferItem> got = dw::xfer::readHost(paths, RetroFiles::cpmHostRead(), &errors);
    QVector<dw::xfer::HostReadError> reading, tooLarge;
    for (const dw::xfer::HostReadError &e : std::as_const(errors)) (e.kind == dw::xfer::HostReadError::TooLarge ? tooLarge : reading) << e;
    if (hostReadFailed(reading, err, exit)) return false;
    if (!tooLarge.isEmpty()) { *err = QFileInfo(tooLarge.first().path).fileName() + ": too large for a CP/M disc"; *exit = ExitFailed; return false; }
    *items += got;
    return true;
}

// ------------------------------------------------------------------------------------------------ before importing

static void setUser(dw::TransferItem *t, int user) {
    QJsonObject c = t->attrs.value("cpm");
    c["user"] = user;
    t->attrs["cpm"] = c;
}

// A host folder called userN (N within the disc's range) is that user's files: its files go in user N and the folder is
// not made. Other folders are left for the importer to flatten, with a warning.
static QVector<dw::TransferItem> placeUsers(const QVector<dw::TransferItem> &in, int override, int maxUser) {
    QVector<dw::TransferItem> level = in;
    RetroFiles::withoutClashSuffixes(&level);
    QVector<dw::TransferItem> out;
    for (dw::TransferItem x : std::as_const(level)) {
        if (x.isDir) {
            int u = RetroFiles::userFromFolderName(x.name);
            if (u > maxUser) u = -1;
            const int use = u >= 0 ? u : override;
            QVector<dw::TransferItem> kids = placeUsers(x.kids, use, maxUser);
            if (u >= 0) { out += kids; continue; }
            x.kids = kids;
            out.append(x);
            continue;
        }
        if (override >= 0) setUser(&x, override);
        out.append(x);
    }
    return out;
}

void Backend::prepareIncoming(QVector<dw::TransferItem> *items, dw::fs::Volume *vol) {
    auto *cv = dynamic_cast<Cpm::CpmVolume *>(vol);
    if (!cv) return;
    const int maxUser = cv->cpm()->format().os == Cpm::Os::V3 ? 15 : 31;
    // only host items are read for folders and suffixes: items from other discs keep their names and users
    *items = placeUsers(*items, -1, maxUser);
}

} // namespace CpmCli
