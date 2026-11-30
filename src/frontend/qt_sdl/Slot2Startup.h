// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QStringList>

namespace Slot2Startup
{
enum Preset { Automatic = 0, Empty = -1, AskForGBA = -2, KeepInserted = -3 };
struct Game
{
    QString key;
    QString code;
    QString title;
    int accessory = Empty;
    bool dualSlot = false;
};

Game identify(const QStringList& rom);
int preset(const Game& game);
void savePreset(const Game& game, int selection);
bool validPreset(int selection);
}
