// SPDX-License-Identifier: MIT
#pragma once

#include "Room.h"

#include <QString>

class MainWindow;

namespace WiiDS
{
// Invoked on the emulator UI thread before the room starts. Return an error
// if the local Wii or DS radio is unavailable.
using PrepareRoom = std::function<QString(RoomOptions&)>;
using PrepareDSRoom = std::function<QString(bool host, bool hostedDownloadPlay)>;
void ShowPrivateRoom(MainWindow* parent, PrepareRoom prepareWii, PrepareDSRoom prepareDS);
void ClosePrivateRoom(MainWindow* parent);
bool BootPrivateRoomFirmware(MainWindow* parent);
bool StopPrivateRoomFirmware(MainWindow* parent);
}
