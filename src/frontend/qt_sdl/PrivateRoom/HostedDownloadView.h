// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QImage>
#include <QWidget>
#include <SDL2/SDL.h>
#include "HostedDownloadPlay.h"

namespace melonDS { class LAN; }
class EmuInstance;

class HostedDownloadView final : public QWidget
{
public:
    HostedDownloadView(QWidget* parent, EmuInstance& emulator, melonDS::LAN& room,
                       melonDS::HostedDownloadPlay& stream, melonDS::u8 bootID);
    ~HostedDownloadView() override;
    QRect ScreenRect() const;

protected:
    void paintEvent(QPaintEvent*) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;

private:
    void Tick();
    void Touch(QMouseEvent* event);

    EmuInstance& Emulator;
    melonDS::LAN& Room;
    melonDS::HostedDownloadPlay& Stream;
    SDL_AudioDeviceID Audio = 0;
    QImage Frame;
    melonDS::HostedDownloadPlay::Input Input;
    melonDS::u32 FrameNumber = 0;
};
