// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SLOT2CONTROLLERNAVIGATION_H
#define SLOT2CONTROLLERNAVIGATION_H

#include <QObject>
#include <QElapsedTimer>
#include <QList>
#include <QPointer>
#include <QTimer>
#include <SDL2/SDL.h>

class EmuInstance;
class QComboBox;
class QDialog;
class QFileDialog;
class QPushButton;
class QWidget;

class Slot2ControllerNavigation : public QObject
{
public:
    Slot2ControllerNavigation(QDialog& dialog, EmuInstance& instance, QList<QWidget*> controls);
    Slot2ControllerNavigation(QDialog& dialog, EmuInstance& instance, QComboBox& cartridges,
                             QPushButton& browse, QPushButton& apply, QPushButton& cancel);

private:
    void poll();
    void moveFocus(int step);
    void navigateFiles(QFileDialog& browser, int direction, bool confirm, bool drives);
    void selectDrive(QFileDialog& browser);

    QDialog& dialog;
    EmuInstance& instance;
    QComboBox* cartridges = nullptr;
    QPushButton* apply = nullptr;
    QList<QWidget*> controls;
    QTimer timer;
    QElapsedTimer elapsed;
    QPointer<QWidget> target;
    SDL_JoystickID device = -1;
    unsigned previous = 0;
    unsigned repeatDirection = 0;
    qint64 nextRepeat = 0;
    bool initialized = false;
    bool waitingForRelease = true;
};

#endif
