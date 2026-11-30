// SPDX-License-Identifier: GPL-3.0-or-later
#include "Slot2Startup.h"
#include "Slot2Catalog.h"
#include "Config.h"
#include "NDS.h"

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <archive.h>
#include <archive_entry.h>
#include <memory>

namespace Slot2Startup
{
namespace
{
QByteArray header(const QStringList& rom)
{
    if (rom.size() == 1 && !rom[0].endsWith(".zst", Qt::CaseInsensitive))
    {
        QFile file(rom[0]);
        return file.open(QIODevice::ReadOnly) ? file.read(32) : QByteArray{};
    }
    if (rom.size() != 1 && rom.size() != 2) return {};
    // Read just the header from an archive or a raw Zstandard stream; avoid
    // loading/decompressing the entire DS ROM a second time before boot.
    auto reader = std::unique_ptr<archive, decltype(&archive_read_free)>(archive_read_new(), archive_read_free);
    if (!reader) return {};
    archive_read_support_filter_all(reader.get());
    archive_read_support_format_all(reader.get());
    if (rom.size() == 1) archive_read_support_format_raw(reader.get());
#ifdef _WIN32
    const auto opened = archive_read_open_filename_w(reader.get(), reinterpret_cast<const wchar_t*>(rom[0].utf16()), 10240);
#else
    const auto opened = archive_read_open_filename(reader.get(), rom[0].toUtf8().constData(), 10240);
#endif
    if (opened != ARCHIVE_OK) return {};
    archive_entry* entry = nullptr;
    while (archive_read_next_header(reader.get(), &entry) == ARCHIVE_OK)
    {
        const auto* name = archive_entry_pathname_utf8(entry);
        if (rom.size() == 2 && (!name || rom[1] != QString::fromUtf8(name))) continue;
        QByteArray result(32, '\0');
        const auto count = archive_read_data(reader.get(), result.data(), result.size());
        return count == result.size() ? result : QByteArray{};
    }
    return {};
}
}

Game identify(const QStringList& rom)
{
    Game game;
    if (rom.isEmpty()) return game;
    const auto data = header(rom);
    if (data.size() < 32) return game;
    game.code = QString::fromLatin1(data.mid(12, 4));
    static const QRegularExpression retailCode("^[A-Z0-9]{4}$");
    game.key = retailCode.match(game.code).hasMatch() ? game.code :
        "File_" + QString::fromLatin1(QCryptographicHash::hash(rom.join('|').toUtf8(), QCryptographicHash::Sha256).toHex());
    game.title = QFileInfo(rom.last()).completeBaseName();
    for (const auto& entry : Catalog)
    {
        if (game.code != QLatin1String(entry.code)) continue;
        game.title = QString::fromUtf8(entry.title);
        game.accessory = entry.accessory;
        game.dualSlot = entry.dualSlot;
        break;
    }
    return game;
}

bool validPreset(int selection)
{
    return selection >= KeepInserted && selection <= melonDS::GBAAddon_EasyPiano;
}

int preset(const Game& game)
{
    if (game.key.isEmpty()) return Automatic;
    const int value = Config::GetGlobalTable().GetInt("Slot2Startup." + game.key.toStdString() + ".Preset");
    return validPreset(value) ? value : Automatic;
}

void savePreset(const Game& game, int selection)
{
    if (game.key.isEmpty() || !validPreset(selection)) return;
    Config::GetGlobalTable().SetInt("Slot2Startup." + game.key.toStdString() + ".Preset", selection);
    Config::Save();
}
}
