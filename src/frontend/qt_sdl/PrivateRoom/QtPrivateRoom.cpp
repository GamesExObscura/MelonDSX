// SPDX-License-Identifier: MIT
#include "QtPrivateRoom.h"

#include "Config.h"
#include "EmuThread.h"
#include "LAN.h"
#include "HostedDownloadSeat.h"
#include "HostedDownloadView.h"
#include "main.h"

#include <QComboBox>
#include <QDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTabWidget>
#include <QTimer>
#include <QMessageBox>
#include <QVBoxLayout>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <thread>
#include <utility>

namespace WiiDS
{
namespace
{
const char RoomName[] = "PrivateRoom";
constexpr unsigned short DSRoomPort = 47066;
constexpr unsigned DSRoomPlayers = 2;

QString StageLabel(LinkStage stage)
{
    switch (stage)
    {
    case LinkStage::Empty: return QObject::tr("Open");
    case LinkStage::InRoom: return QObject::tr("In room. Waiting for the Wii game.");
    case LinkStage::WiiSearching: return QObject::tr("Wii searching for the DS.");
    case LinkStage::DSReplied: return QObject::tr("DS radio replied.");
    case LinkStage::GameTraffic: return QObject::tr("Exchanging game data.");
    }
    return {};
}

class Dialog final : public QDialog
{
public:
    Dialog(MainWindow* parent, PrepareRoom prepareWii, PrepareDSRoom prepareDS)
        : QDialog(parent), m_window(parent),
          m_prepareWii(std::move(prepareWii)), m_prepareDS(std::move(prepareDS))
    {
        setObjectName(QString::fromLatin1(RoomName));
        setWindowTitle(tr("Private Room"));
        setMinimumWidth(475);
        auto* layout = new QVBoxLayout(this);
        auto* modeForm = new QFormLayout;
        m_linkType = new QComboBox(this);
        m_linkType->setObjectName(QStringLiteral("roomLinkType"));
        m_linkType->addItems({tr("Wii–DS"), tr("DS–DS"), tr("DS Download Play")});
        modeForm->addRow(tr("Link type"), m_linkType);
        layout->addLayout(modeForm);

        m_tabs = new QTabWidget(this);
        m_tabs->setObjectName(QStringLiteral("roomTabs"));
        AddPage(true);
        AddPage(false);
        m_tabs->setCurrentIndex(1);
        layout->addWidget(m_tabs);

        auto* status = new QGroupBox(tr("Connection status"), this);
        auto* statusLayout = new QFormLayout(status);
        m_state = new QLabel(status);
        m_state->setObjectName(QStringLiteral("roomStatus"));
        statusLayout->addRow(m_state);
        for (unsigned index = 0; index < DSRoomPlayers; ++index)
        {
            m_players[index] = new QLabel(status);
            m_players[index]->setObjectName(QStringLiteral("roomPlayer%1").arg(index + 1));
            m_players[index]->setTextFormat(Qt::PlainText);
            m_playerLabels[index] = new QLabel(tr("Player %1").arg(index + 1), status);
            statusLayout->addRow(m_playerLabels[index], m_players[index]);
        }
        m_detail = new QLabel(status);
        m_detail->setObjectName(QStringLiteral("roomDetail"));
        m_detail->setTextFormat(Qt::PlainText);
        m_detail->setWordWrap(true);
        m_detail->setTextInteractionFlags(Qt::TextSelectableByMouse);
        statusLayout->addRow(m_detail);
        layout->addWidget(status);

        auto* actions = new QHBoxLayout;
        m_disconnect = new QPushButton(tr("Disconnect"), this);
        m_disconnect->setObjectName(QStringLiteral("disconnectRoom"));
        connect(m_disconnect, &QPushButton::clicked, this, [this] {
            if (m_dsActive)
            {
                DisconnectDSRoom();
                return;
            }
            m_worker.request_stop();
            m_disconnect->setEnabled(false);
            m_detail->setText(tr("Disconnecting…"));
        });
        actions->addWidget(m_disconnect);
        actions->addStretch();
        auto* hide = new QPushButton(tr("Hide"), this);
        connect(hide, &QPushButton::clicked, this, &QWidget::hide);
        actions->addWidget(hide);
        layout->addLayout(actions);

        connect(m_tabs, &QTabWidget::currentChanged, this, [this] { Refresh(); });
        connect(m_linkType, &QComboBox::currentIndexChanged, this, [this](int index) {
            for (auto& page : m_pages)
            {
                page.ports[m_modeIndex] = page.port->value();
                page.port->setValue(page.ports[index]);
            }
            m_modeIndex = index;
            m_status = {};
            Publish(m_status);
            Refresh();
        });
        auto* timer = new QTimer(this);
        connect(timer, &QTimer::timeout, this, [this] { Poll(); });
        timer->start(100);
        Refresh();
    }

    ~Dialog() override
    {
        m_guestView.reset();
        m_hostedSeat.reset();
    }

    void Shutdown()
    {
        if (m_dsActive) DisconnectDSRoom();
        m_worker.request_stop();
    }

    bool BootFirmware()
    {
        if (!m_guestStream) return false;
        if (m_guestView)
        {
            m_guestView->setFocus();
            return true;
        }
        auto& transport = static_cast<melonDS::LAN&>(melonDS::MPInterface::Get());
        auto& emulator = *m_window->getEmuInstance();
        if (emulator.emuIsActive()) emulator.getEmuThread()->emuStop(true);
        transport.Process();
        if (!transport.HasHostedPeer())
        {
            QMessageBox::information(m_window, tr("DS Download Play"), tr("The host is disconnected or still connecting."));
            return true;
        }
        m_guestStream->ClearOutput();
        m_guestBootID = (m_guestBootID + 1) & 3;
        m_guestView = std::make_unique<HostedDownloadView>(m_window, emulator, transport, *m_guestStream, m_guestBootID);
        hide();
        m_window->setHostedDownloadView(m_guestView.get());
        return true;
    }

    bool StopFirmware()
    {
        if (!m_guestView) return false;
        m_window->setHostedDownloadView(nullptr);
        m_guestView.reset();
        m_guestStream->SendInput({});
        return true;
    }

private:
    struct Page
    {
        QLineEdit* ip = nullptr;
        QComboBox* hostIp = nullptr;
        QSpinBox* port = nullptr;
        QSpinBox* player = nullptr;
        QLineEdit* name = nullptr;
        QLineEdit* passphrase = nullptr;
        QFormLayout* form = nullptr;
        std::array<int, 3> ports{DefaultPort, DSRoomPort, DSRoomPort};
    };

    bool IsWiiDS() const { return m_modeIndex == 0; }
    bool IsDownloadPlay() const { return m_modeIndex == 2; }

    void DisconnectDSRoom()
    {
        StopFirmware();
        m_guestStream.reset();
        m_hostedSeat.reset();
        m_window->getEmuInstance()->getEmuThread()->replacePrivateLAN(nullptr);
        m_dsActive = false;
        updateMPInterfaceMenus();
        Refresh();
    }

    void AddPage(bool host)
    {
        auto& page = m_pages[host ? 0 : 1];
        auto* widget = new QWidget(m_tabs);
        auto* form = page.form = new QFormLayout(widget);
        if (host)
        {
            page.hostIp = new QComboBox(widget);
            page.hostIp->setObjectName(QStringLiteral("roomAddress"));
            for (const auto& ip : LocalIPv4Addresses())
                page.hostIp->addItem(QString::fromStdWString(ip));
            form->addRow(tr("Host IPv4"), page.hostIp);
        }
        else
        {
            page.ip = new QLineEdit(widget);
            page.ip->setObjectName(QStringLiteral("roomAddress"));
            page.ip->setMaxLength(15);
            page.ip->setPlaceholderText(tr("IPv4 address shown on the host"));
            form->addRow(tr("Host IPv4"), page.ip);
        }
        page.port = new QSpinBox(widget);
        page.port->setObjectName(QStringLiteral("roomPort"));
        page.port->setRange(1024, 65535);
        page.port->setValue(DefaultPort);
        form->addRow(tr("UDP port"), page.port);

        page.passphrase = new QLineEdit(widget);
        page.passphrase->setObjectName(QStringLiteral("roomPassphrase"));
        page.passphrase->setEchoMode(QLineEdit::Password);
        page.passphrase->setMaxLength(256);
        page.passphrase->setPlaceholderText(tr("At least 12 characters"));
        form->addRow(tr("Passphrase"), page.passphrase);

        if (!host)
        {
            page.player = new QSpinBox(widget);
            page.player->setObjectName(QStringLiteral("roomSeat"));
            page.player->setRange(1, Seats);
            page.player->setValue(1);
            form->addRow(tr("Player slot"), page.player);
        }
        page.name = new QLineEdit(Config::GetGlobalTable().GetQString("LAN.PlayerName"), widget);
        page.name->setObjectName(QStringLiteral("roomName"));
        page.name->setMaxLength(31);
        form->addRow(tr("Player name"), page.name);
        auto* button = new QPushButton(host ? tr("Host Room") : tr("Join Room"), widget);
        button->setObjectName(QStringLiteral("startRoom"));
        connect(button, &QPushButton::clicked, this, [this, host] { Begin(host); });
        connect(page.passphrase, &QLineEdit::returnPressed, button, &QPushButton::click);
        form->addRow(button);
        m_tabs->addTab(widget, host ? tr("Host") : tr("Join"));
    }

    void Begin(bool host)
    {
        if (m_worker.joinable() || m_dsActive)
            return;
        const auto& page = m_pages[host ? 0 : 1];
        const auto ip = host ? page.hostIp->currentText() : page.ip->text().trimmed();
        auto passphrase = page.passphrase->text().toUtf8();
        const auto parts = ip.split(QLatin1Char('.'));
        if (parts.size() != 4 || !std::all_of(parts.cbegin(), parts.cend(), [](const QString& part) {
                bool valid = false;
                const auto octet = part.toUInt(&valid);
                return valid && part == QString::number(octet) && octet <= 255;
            }) || ip == QStringLiteral("0.0.0.0"))
        {
            m_detail->setText(tr("Enter the host computer's IPv4 address."));
            return;
        }
        if ((IsWiiDS() ? page.passphrase->text().size() : passphrase.size()) < 12 || passphrase.size() > 256)
        {
            m_detail->setText(IsWiiDS()
                ? tr("Enter a passphrase of at least 12 characters and at most 256 UTF-8 bytes.")
                : tr("Enter a passphrase from 12 to 256 UTF-8 bytes."));
            return;
        }
        const auto seat = IsWiiDS() && page.player ? static_cast<unsigned>(page.player->value() - 1) : 0;
        RoomOptions options{host, ip.toStdString(), static_cast<unsigned short>(page.port->value()),
                            seat, passphrase.toStdString(), false, false};
        if (!IsWiiDS())
        {
            BeginDSRoom(std::move(options), page.name->text().trimmed().toUtf8());
            return;
        }
        const auto error = m_prepareWii(options);
        if (!error.isEmpty())
        {
            m_detail->setText(error);
            return;
        }
        m_seat = seat;
        m_status = {Phase::Opening, host ? "Opening the room…" : "Connecting to the host…"};
        Publish(m_status);
        m_finished = false;
        m_worker = std::jthread([this, options = std::move(options)](std::stop_token stop) mutable {
            try
            {
                Emulator unused;
                RunRoom(std::move(options), unused, stop, [this](const RoomStatus& status) { Publish(status); });
                Publish({Phase::Closed, "Room closed."});
            }
            catch (const std::exception& error)
            {
                Publish({Phase::Error, error.what()});
            }
            m_finished = true;
        });
        Refresh();
    }

    void BeginDSRoom(RoomOptions options, const QByteArray& name)
    {
        if (name.isEmpty() || name.size() > 31)
        {
            m_detail->setText(tr("Enter a player name of at most 31 UTF-8 bytes."));
            return;
        }
        const bool hosted = IsDownloadPlay();
        const auto error = m_prepareDS(options.host, hosted);
        if (!error.isEmpty())
        {
            m_detail->setText(error);
            return;
        }

        std::unique_ptr<melonDS::NDSArgs> firmware;
        try
        {
            if (hosted && options.host) firmware = HostedDownloadSeat::LoadFirmware();
        }
        catch (const std::exception& failure)
        {
            m_detail->setText(QString::fromUtf8(failure.what()));
            return;
        }
        auto room = std::make_unique<melonDS::LAN>();
        room->SetRecvTimeout(100);
        const bool connected = options.host
            ? room->StartPrivateHost(name.constData(), options.ipv4.c_str(), options.port, std::move(options.passphrase), hosted)
            : room->StartPrivateClient(name.constData(), options.ipv4.c_str(), options.port, std::move(options.passphrase), hosted);
        if (!connected)
        {
            m_detail->setText(options.host ? tr("Couldn’t host on this address and UDP port.")
                : tr("Couldn’t join. Check the IP, port, passphrase, and that both players selected the same link type."));
            return;
        }
        auto& emulator = *m_window->getEmuInstance();
        auto& transport = *room;
        emulator.getEmuThread()->replacePrivateLAN(std::move(room), hosted);
        if (hosted)
        {
            try
            {
                if (options.host)
                    m_hostedSeat = std::make_unique<HostedDownloadSeat>(transport, std::move(firmware));
                else
                    m_guestStream = std::make_unique<melonDS::HostedDownloadPlay>(transport);
            }
            catch (const std::exception& failure)
            {
                emulator.getEmuThread()->replacePrivateLAN(nullptr);
                m_detail->setText(QString::fromUtf8(failure.what()));
                return;
            }
        }
        m_hosting = options.host;
        m_dsActive = true;
        m_dsEndpoint = tr("%1 · UDP port %2").arg(QString::fromStdString(options.ipv4)).arg(options.port);
        updateMPInterfaceMenus();
        Refresh();
    }

    void Publish(const RoomStatus& status)
    {
        const std::lock_guard lock(m_mutex);
        m_update = status;
    }

    void Poll()
    {
        if (m_dsActive)
        {
            RefreshDSRoom();
            return;
        }
        const bool ended = m_worker.joinable() && m_finished;
        if (ended)
            m_worker.join();
        RoomStatus next;
        {
            const std::lock_guard lock(m_mutex);
            next = m_update;
        }
        if (ended || next != m_status)
        {
            m_status = std::move(next);
            Refresh();
        }
    }

    void Refresh()
    {
        const bool running = m_worker.joinable() || m_dsActive;
        m_linkType->setEnabled(!running);
        m_tabs->setEnabled(!running);
        m_disconnect->setEnabled(m_dsActive || (m_worker.joinable() && !m_worker.get_stop_token().stop_requested()));
        for (const auto& page : m_pages)
        {
            page.passphrase->setPlaceholderText(IsWiiDS() ? tr("At least 12 characters") : tr("At least 12 UTF-8 bytes"));
            page.form->setRowVisible(page.name, !IsWiiDS());
            if (page.player)
                page.form->setRowVisible(page.player, IsWiiDS());
        }
        m_players[1]->setVisible(!IsWiiDS());
        m_playerLabels[1]->setVisible(!IsWiiDS());
        if (!IsWiiDS())
        {
            RefreshDSRoom();
            return;
        }

        QString headline;
        switch (m_status.phase)
        {
        case Phase::Idle:
        case Phase::Closed: headline = tr("Room closed"); break;
        case Phase::Opening: headline = tr("Starting…"); break;
        case Phase::Hosting:
        {
            const auto count = std::count_if(m_status.players.cbegin(), m_status.players.cend(),
                [](const SlotStatus& slot) { return slot.stage != LinkStage::Empty; });
            headline = tr("Room open · %1 / %2 connected").arg(count).arg(1);
            break;
        }
        case Phase::Joining: headline = tr("Waiting for the host"); break;
        case Phase::Connected: headline = tr("Connected to the room"); break;
        case Phase::Reconnecting: headline = tr("Reconnecting"); break;
        case Phase::Error: headline = tr("Room connection failed"); break;
        }
        m_state->setText(headline);
        const auto& slot = m_status.players[m_seat];
        auto description = StageLabel(slot.stage);
        if (slot.replies)
            description += tr(" %1 replies").arg(static_cast<qulonglong>(slot.replies));
        m_playerLabels[0]->setText(tr("Wii–DS link"));
        m_players[0]->setText(description);
        const auto detail = QString::fromStdString(m_status.message);
        m_detail->setText(detail.isEmpty() ? tr("Start the link in the Wii game, then choose Connect to Wii on the DS.")
                                          : detail);
    }

    void RefreshDSRoom()
    {
        using melonDS::LAN;
        m_playerLabels[0]->setText(tr("Host"));
        m_playerLabels[1]->setText(tr("Guest"));
        for (auto* label : m_players)
            label->setText(tr("Open"));
        if (!m_dsActive)
        {
            m_state->setText(tr("Room closed"));
            m_detail->setText(IsDownloadPlay()
                ? tr("Host a Download Play game. After joining, use File → Boot firmware to start the guest DS.")
                : tr("Connect two melonDS instances, then start wireless multiplayer in the DS games."));
            return;
        }

        auto& transport = static_cast<LAN&>(melonDS::MPInterface::Get());
        if (m_guestStream && !m_guestView)
        {
            transport.Process();
            transport.TakeHostedDatagrams();
            m_guestStream->SendInput({});
        }
        const auto players = transport.GetPlayerList();
        unsigned connected = 0;
        bool hostLost = false;
        for (const auto& player : players)
        {
            if (player.ID < 0 || player.ID >= static_cast<int>(DSRoomPlayers))
                continue;
            auto name = QString::fromUtf8(player.Name);
            if (player.Status == LAN::Player_Connecting)
                name = tr("Connecting…");
            else if (player.Status == LAN::Player_Disconnected)
            {
                name += tr(" (connection lost)");
                hostLost |= player.ID == 0;
            }
            else
            {
                ++connected;
                name += player.IsLocalPlayer ? tr(" (you)") : tr(" · %1 ms").arg(player.Ping);
            }
            m_players[player.ID]->setText(name);
        }
        m_state->setText(hostLost ? tr("Host disconnected") : m_hosting
            ? tr("Room open · %1 / %2 players").arg(connected).arg(DSRoomPlayers)
            : tr("Connected to the room"));
        auto detail = m_dsEndpoint;
        if (!hostLost && m_guestStream && !m_guestView)
            detail += tr("\nChoose File → Boot firmware when ready.");
        m_detail->setText(detail);
        if (hostLost && StopFirmware())
        {
            show();
            raise();
        }
    }

    MainWindow* m_window;
    PrepareRoom m_prepareWii;
    PrepareDSRoom m_prepareDS;
    bool m_hosting = false;
    bool m_dsActive = false;
    unsigned m_seat = 0;
    int m_modeIndex = 0;
    melonDS::u8 m_guestBootID = 0;
    QString m_dsEndpoint;
    QComboBox* m_linkType = nullptr;
    QTabWidget* m_tabs = nullptr;
    QPushButton* m_disconnect = nullptr;
    QLabel* m_state = nullptr;
    QLabel* m_detail = nullptr;
    std::array<Page, 2> m_pages;
    std::array<QLabel*, DSRoomPlayers> m_players{};
    std::array<QLabel*, DSRoomPlayers> m_playerLabels{};
    RoomStatus m_status, m_update;
    std::mutex m_mutex;
    std::atomic<bool> m_finished = false;
    std::jthread m_worker;
    std::unique_ptr<HostedDownloadSeat> m_hostedSeat;
    std::unique_ptr<melonDS::HostedDownloadPlay> m_guestStream;
    std::unique_ptr<HostedDownloadView> m_guestView;
};

Dialog* FindRoom(MainWindow* parent)
{
    return static_cast<Dialog*>(parent->findChild<QDialog*>(QString::fromLatin1(RoomName), Qt::FindDirectChildrenOnly));
}
}

void ShowPrivateRoom(MainWindow* parent, PrepareRoom prepareWii, PrepareDSRoom prepareDS)
{
    auto* dialog = FindRoom(parent);
    if (!dialog)
        dialog = new Dialog(parent, std::move(prepareWii), std::move(prepareDS));
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
}

void ClosePrivateRoom(MainWindow* parent)
{
    // Destroy hosted workers and release the audio device before the frontend
    // instance, and before SDL shuts down.
    auto* dialog = FindRoom(parent);
    if (dialog)
    {
        dialog->Shutdown();
        delete dialog;
    }
}

bool BootPrivateRoomFirmware(MainWindow* parent)
{
    if (auto* room = FindRoom(parent)) return room->BootFirmware();
    return false;
}

bool StopPrivateRoomFirmware(MainWindow* parent)
{
    if (auto* room = FindRoom(parent)) return room->StopFirmware();
    return false;
}

}
