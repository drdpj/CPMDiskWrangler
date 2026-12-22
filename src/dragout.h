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
// dragout.h - dragging files out of a disc to the host or to another program, and the "retro-files" drag format
// (docs/retro-files-format.md, shared with Acorn Disk Wrangler) in both directions. The format itself - the document,
// the path checks, the drag data - is DiskWranglerCore's (diskwrangler/xfer, diskwrangler/ui/dragoutmime.h); this
// file holds what is CP/M's: the drag folders and how a drag is written out (dragSpec).
#pragma once

#include <QByteArray>
#include <QJsonArray>
#include <QMimeData>
#include <QStringList>
#include <QVector>
#include <functional>
#include <memory>
#include <diskwrangler/ui/dragoutmime.h>
#include <diskwrangler/xfer/transferitem.h>

#include "hostpolicy.h"

namespace RetroFiles {

extern const char *const MimeType;          // "application/x-retro-files+json"
extern const char *const Generator;         // "CP/M Disk Wrangler"

// trimCpmText (the ^Z padding trim) and CpmPolicy are in hostpolicy.h.

// This program's drag folders (the core's, for the program id: <temp>/cpmdiskwrangler-drag-...; the window kit
// removes stale ones at start-up).
QString dragDirPrefix();

// How this program's drags (and Edit > Copy) are written out: the core's DragSpec with CP/M's policy (no folder per
// user), "cpm" as the source filesystem and this program's drag folders. The window builds a dw::DragOutMime from
// it and an exporter of TransferItems (MainWindow::exportForCopy).
dw::DragSpec dragSpec(bool trimText, const QString &imageName);

} // namespace RetroFiles
