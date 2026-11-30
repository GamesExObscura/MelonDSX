// SPDX-License-Identifier: GPL-3.0-or-later
#include "HostedDownloadView.h"
#include "EmuInstance.h"
#include "LAN.h"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QTimer>
#include <algorithm>

using namespace melonDS;

HostedDownloadView::HostedDownloadView(QWidget* parent, EmuInstance& emulator, LAN& room,
                                       HostedDownloadPlay& stream, u8 bootID)
    : QWidget(parent), Emulator(emulator), Room(room), Stream(stream)
{
    setObjectName(QStringLiteral("hostedDownloadView"));
    Input.BootID = bootID;
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    Emulator.borrowAudioForHostedDownload(true);
    SDL_AudioSpec format{};
    format.freq = HostedDownloadPlay::SampleRate;
    format.format = AUDIO_S16LSB;
    format.channels = 2;
    format.samples = 512;
    Audio = SDL_OpenAudioDevice(nullptr, 0, &format, nullptr, 0);
    if (Audio) SDL_PauseAudioDevice(Audio, 0);

    auto* timer = new QTimer(this);
    timer->setTimerType(Qt::PreciseTimer);
    connect(timer, &QTimer::timeout, this, [this] { Tick(); });
    timer->start(8);
    Tick();
}

HostedDownloadView::~HostedDownloadView()
{
    if (Audio) SDL_CloseAudioDevice(Audio);
    Emulator.borrowAudioForHostedDownload(false);
}

void HostedDownloadView::Tick()
{
    Room.Process();
    auto input = Input;
    input.Running = true;
    input.Keys = Emulator.hostedDownloadKeys();
    Stream.SendInput(input);
    Stream.ReceiveFrames();
    if (FrameNumber != Stream.FrameNumber())
    {
        FrameNumber = Stream.FrameNumber();
        Frame = QImage(reinterpret_cast<const uchar*>(Stream.Screen().data()),
                       HostedDownloadPlay::Width, HostedDownloadPlay::Height, QImage::Format_RGB16).copy();
        update();
    }
    auto samples = Stream.TakeAudio();
    if (Audio && !samples.empty())
    {
        if (SDL_GetQueuedAudioSize(Audio) > HostedDownloadPlay::SampleRate * 4 / 8)
            SDL_ClearQueuedAudio(Audio);
        const auto volume = std::clamp(Emulator.getLocalConfig().GetInt("Audio.Volume"), 0, 256);
        if (volume < 256)
            for (auto& sample : samples) sample = sample * volume / 256;
        SDL_QueueAudio(Audio, samples.data(), samples.size() * sizeof(s16));
    }
}

QRect HostedDownloadView::ScreenRect() const
{
    const auto scaled = QSize(HostedDownloadPlay::Width, HostedDownloadPlay::Height).scaled(size(), Qt::KeepAspectRatio);
    return QRect(QPoint((width() - scaled.width()) / 2, (height() - scaled.height()) / 2), scaled);
}

void HostedDownloadView::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.fillRect(rect(), Qt::black);
    if (!Frame.isNull()) painter.drawImage(ScreenRect(), Frame);
    else
    {
        painter.setPen(Qt::white);
        painter.drawText(rect(), Qt::AlignCenter, tr("Waiting for the host’s DS firmware…"));
    }
}

void HostedDownloadView::keyPressEvent(QKeyEvent* event) { Emulator.hostedDownloadKey(event, true); }
void HostedDownloadView::keyReleaseEvent(QKeyEvent* event) { Emulator.hostedDownloadKey(event, false); }

void HostedDownloadView::Touch(QMouseEvent* event)
{
    const auto screen = ScreenRect();
    if (screen.isEmpty()) return;
    const QPoint position = event->pos() - screen.topLeft();
    const auto y = position.y() * int(HostedDownloadPlay::Height) / screen.height() - 192;
    Input.Touching = screen.contains(event->pos()) && y >= 0;
    if (Input.Touching)
    {
        Input.X = position.x() * int(HostedDownloadPlay::Width) / screen.width();
        Input.Y = y;
    }
}

void HostedDownloadView::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton) Touch(event);
}

void HostedDownloadView::mouseMoveEvent(QMouseEvent* event)
{
    if (event->buttons() & Qt::LeftButton) Touch(event);
}

void HostedDownloadView::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton) Input.Touching = false;
}

void HostedDownloadView::focusOutEvent(QFocusEvent* event)
{
    Emulator.hostedDownloadReleaseKeys();
    Input.Touching = false;
    QWidget::focusOutEvent(event);
}
