/*
    Copyright 2016-2025 melonDS team

    This file is part of melonDS.

    melonDS is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    melonDS is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with melonDS. If not, see http://www.gnu.org/licenses/.
*/

#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QKeyEvent>
#include <QDebug>
#include <QSignalBlocker>
#include <QTimer>
#include <QToolButton>
#include <QScrollArea>

#include <algorithm>

#include <SDL2/SDL.h>

#include "types.h"
#include "Platform.h"

#include "InputConfigDialog.h"
#include "../DoubleShot.h"
#include "ui_InputConfigDialog.h"
#include "MapButton.h"


using namespace melonDS;
InputConfigDialog* InputConfigDialog::currentDlg = nullptr;

const int dskeyorder[12] = {0, 1, 10, 11, 5, 4, 6, 7, 9, 8, 2, 3};
const char* dskeylabels[12] = {"A", "B", "X", "Y", "Left", "Right", "Up", "Down", "L", "R", "Select", "Start"};

template<typename MapButton>
static QWidget* mappingWithClear(MapButton* button, const QString& label)
{
    auto* row = new QWidget;
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);
    layout->addWidget(button, 1);

    auto* clear = new QToolButton(row);
    clear->setText(InputConfigDialog::tr("Clear"));
    const auto description = InputConfigDialog::tr("Clear mapping for %1").arg(label);
    clear->setToolTip(description);
    clear->setAccessibleName(description);
    layout->addWidget(clear);
    QObject::connect(clear, &QToolButton::clicked, button, &MapButton::clearMapping);
    return row;
}

InputConfigDialog::InputConfigDialog(QWidget* parent) : QDialog(parent), ui(new Ui::InputConfigDialog)
{
    ui->setupUi(this);
    setAttribute(Qt::WA_DeleteOnClose);

    emuInstance = ((MainWindow*)parent)->getEmuInstance();

    Config::Table& instcfg = emuInstance->getLocalConfig();
    Config::Table keycfg = instcfg.GetTable("Keyboard");
    Config::Table joycfg = instcfg.GetTable("Joystick");

    for (int i = 0; i < keypad_num; i++)
    {
        const char* btn = EmuInstance::buttonNames[dskeyorder[i]];
        keypadKeyMap[i] = keycfg.GetInt(btn);
        keypadJoyMap[i] = joycfg.GetInt(btn);
    }

    int i = 0;
    for (int hotkey : hk_addons)
    {
        const char* btn = EmuInstance::hotkeyNames[hotkey];
        addonsKeyMap[i] = keycfg.GetInt(btn);
        addonsJoyMap[i] = joycfg.GetInt(btn);
        i++;
    }

    i = 0;
    for (int hotkey : hk_general)
    {
        const char* btn = EmuInstance::hotkeyNames[hotkey];
        hkGeneralKeyMap[i] = keycfg.GetInt(btn);
        hkGeneralJoyMap[i] = joycfg.GetInt(btn);
        i++;
    }

    populatePage(ui->tabAddons, hk_addons_labels, addonsKeyMap, addonsJoyMap);
    populatePage(ui->tabHotkeysGeneral, hk_general_labels, hkGeneralKeyMap, hkGeneralJoyMap);

    joystickID = std::max(0, emuInstance->getJoystickID());
    ui->chkUseStandardGamepad->setChecked(instcfg.GetBool("Input.UseStandardGamepad"));
    setupKeypadPage();
    refreshJoysticks();
    auto* refreshTimer = new QTimer(this);
    connect(refreshTimer, &QTimer::timeout, this, &InputConfigDialog::refreshJoysticks);
    refreshTimer->start(250);

    int inst = emuInstance->getInstanceID();
    if (inst > 0)
        ui->lblInstanceNum->setText(QString("Configuring mappings for instance %1").arg(inst+1));
    else
        ui->lblInstanceNum->hide();
}

InputConfigDialog::~InputConfigDialog()
{
    delete ui;
}

void InputConfigDialog::setupKeypadPage()
{
    for (int i = 0; i < keypad_num; i++)
    {
        QPushButton* pushButtonKey = this->findChild<QPushButton*>(QStringLiteral("btnKey") + dskeylabels[i]);
        QPushButton* pushButtonJoy = this->findChild<QPushButton*>(QStringLiteral("btnJoy") + dskeylabels[i]);

        KeyMapButton* keyMapButtonKey = new KeyMapButton(&keypadKeyMap[i], false);
        JoyMapButton* keyMapButtonJoy = new JoyMapButton(&keypadJoyMap[i], false);
        const auto label = QString::fromLatin1(dskeylabels[i]);

        delete pushButtonKey->parentWidget()->layout()->replaceWidget(pushButtonKey,
            mappingWithClear(keyMapButtonKey, label));
        delete pushButtonJoy->parentWidget()->layout()->replaceWidget(pushButtonJoy,
            mappingWithClear(keyMapButtonJoy, label));

        delete pushButtonKey;
        delete pushButtonJoy;
    }
}

void InputConfigDialog::refreshJoysticks()
{
    // SDL's device indices can move while a game is running. Keep the
    // selected instance across a list refresh whenever it is still attached.
    const auto selected = ui->cbxJoystick->currentData();
    std::vector<SDL_JoystickID> instances;
    QStringList names;
    SDL_JoystickUpdate();
    SDL_LockJoysticks();
    const int count = SDL_NumJoysticks();
    for (int index = 0; index < count; ++index)
    {
        instances.push_back(SDL_JoystickGetDeviceInstanceID(index));
        const char* name = SDL_JoystickNameForIndex(index);
        names.append(name ? QString::fromUtf8(name) : tr("Controller %1").arg(index + 1));
    }
    SDL_UnlockJoysticks();

    if (instances == joystickInstances && ui->cbxJoystick->count() != 0)
        return;
    const bool previouslyEmpty = joystickInstances.empty();
    joystickInstances = std::move(instances);
    const QSignalBlocker block(ui->cbxJoystick);
    ui->cbxJoystick->clear();
    const bool available = !joystickInstances.empty();
    ui->cbxJoystick->setEnabled(available);
    if (!available)
    {
        ui->cbxJoystick->addItem(tr("No controllers detected"));
        return;
    }

    for (int index = 0; index < count; ++index)
        ui->cbxJoystick->addItem(names.at(index), joystickInstances[index]);
    const int previousIndex = selected.isValid() ? ui->cbxJoystick->findData(selected) : -1;
    if (previousIndex >= 0)
        joystickID = previousIndex;
    ui->cbxJoystick->setPlaceholderText(tr("Selected controller unavailable"));
    ui->cbxJoystick->setCurrentIndex(joystickID < count ? joystickID : -1);
    emuInstance->setJoystick(joystickID);
    if (previouslyEmpty)
        ui->stackMapping->setCurrentIndex(1);
}

void InputConfigDialog::populatePage(QWidget* page,
    const std::initializer_list<const char*>& labels,
    int* keymap, int* joymap)
{
    // kind of a hack
    bool ishotkey = (page != ui->tabInput);

    QHBoxLayout* main_layout = new QHBoxLayout();

    QGroupBox* group;
    QGridLayout* group_layout;

    group = new QGroupBox("Keyboard mappings:");
    main_layout->addWidget(group);
    group_layout = new QGridLayout();
    group_layout->setSpacing(1);
    int i = 0;
    for (const char* labelStr : labels)
    {
        QLabel* label = new QLabel(QString(labelStr)+":");
        KeyMapButton* btn = new KeyMapButton(&keymap[i], ishotkey);

        group_layout->addWidget(label, i, 0);
        group_layout->addWidget(mappingWithClear(btn, QString::fromUtf8(labelStr)), i, 1);
        i++;
    }
    group_layout->setRowStretch(labels.size(), 1);
    group->setLayout(group_layout);
    group->setMinimumWidth(275);

    group = new QGroupBox("Joystick mappings:");
    main_layout->addWidget(group);
    group_layout = new QGridLayout();
    group_layout->setSpacing(1);
    i = 0;
    for (const char* labelStr : labels)
    {
        QLabel* label = new QLabel(QString(labelStr)+":");
        JoyMapButton* btn = new JoyMapButton(&joymap[i], ishotkey);

        group_layout->addWidget(label, i, 0);
        group_layout->addWidget(mappingWithClear(btn, QString::fromUtf8(labelStr)), i, 1);
        i++;
    }
    group_layout->setRowStretch(labels.size(), 1);
    group->setLayout(group_layout);
    group->setMinimumWidth(275);

    auto* contents = new QWidget;
    contents->setLayout(main_layout);
    auto* scroll = new QScrollArea(page);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidget(contents);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(scroll);
}

void InputConfigDialog::on_InputConfigDialog_accepted()
{
    Config::Table& instcfg = emuInstance->getLocalConfig();
    Config::Table keycfg = instcfg.GetTable("Keyboard");
    Config::Table joycfg = instcfg.GetTable("Joystick");

    for (int i = 0; i < keypad_num; i++)
    {
        const char* btn = EmuInstance::buttonNames[dskeyorder[i]];
        keycfg.SetInt(btn, keypadKeyMap[i]);
        joycfg.SetInt(btn, keypadJoyMap[i]);
    }

    int i = 0;
    for (int hotkey : hk_addons)
    {
        const char* btn = EmuInstance::hotkeyNames[hotkey];
        keycfg.SetInt(btn, addonsKeyMap[i]);
        joycfg.SetInt(btn, addonsJoyMap[i]);
        i++;
    }

    i = 0;
    for (int hotkey : hk_general)
    {
        const char* btn = EmuInstance::hotkeyNames[hotkey];
        keycfg.SetInt(btn, hkGeneralKeyMap[i]);
        joycfg.SetInt(btn, hkGeneralJoyMap[i]);
        i++;
    }

    // The stream controller has a temporary SDL slot. Never persist that
    // slot as the user's physical controller, even if the dialog is saved.
    if (!DoubleShot::IsRemoteIndex(joystickID))
        instcfg.SetInt("JoystickID", joystickID);
    instcfg.SetBool("Input.UseStandardGamepad", ui->chkUseStandardGamepad->isChecked());
    Config::Save();

    emuInstance->inputLoadConfig();

    closeDlg();
}

void InputConfigDialog::on_InputConfigDialog_rejected()
{
    Config::Table& instcfg = emuInstance->getLocalConfig();
    emuInstance->setJoystick(instcfg.GetInt("JoystickID"));

    closeDlg();
}

void InputConfigDialog::on_btnKeyMapSwitch_clicked()
{
    ui->stackMapping->setCurrentIndex(0);
}

void InputConfigDialog::on_btnJoyMapSwitch_clicked()
{
    ui->stackMapping->setCurrentIndex(1);
}

void InputConfigDialog::on_cbxJoystick_currentIndexChanged(int id)
{
    if (id < 0 || !ui->cbxJoystick->itemData(id).isValid()) return;

    joystickID = id;
    emuInstance->setJoystick(id);
}

SDL_Joystick* InputConfigDialog::getJoystick()
{
    return emuInstance->getJoystick();
}

std::shared_ptr<SDL_mutex> InputConfigDialog::getJoyMutex()
{
    return emuInstance->getJoyMutex();
}
