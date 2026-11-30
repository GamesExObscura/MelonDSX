// SPDX-License-Identifier: GPL-3.0-or-later
#include "Slot2ControllerNavigation.h"
#include "EmuInstance.h"

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFileSystemModel>
#include <QGridLayout>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QListView>
#include <QMessageBox>
#include <QPushButton>

#include <algorithm>

namespace
{
constexpr unsigned Confirm = 1 << 0;
constexpr unsigned Back = 1 << 1;
constexpr unsigned Right = 1 << 4;
constexpr unsigned Left = 1 << 5;
constexpr unsigned Up = 1 << 6;
constexpr unsigned Down = 1 << 7;
constexpr unsigned Apply = 1 << 10;
constexpr unsigned Directions = Up | Down | Left | Right;

bool belongsTo(const QObject* object, const QObject* owner)
{
    // QWidget::isAncestorOf stops at window boundaries, including nested dialogs.
    for (; object; object = object->parent())
        if (object == owner) return true;
    return false;
}

void sendKey(QWidget* widget, int key)
{
    QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier);
    QCoreApplication::sendEvent(widget, &press);
    QKeyEvent release(QEvent::KeyRelease, key, Qt::NoModifier);
    QCoreApplication::sendEvent(widget, &release);
}
}

Slot2ControllerNavigation::Slot2ControllerNavigation(QDialog& dialog, EmuInstance& instance,
    QComboBox& cartridges, QPushButton& browse, QPushButton& apply, QPushButton& cancel)
    : Slot2ControllerNavigation(dialog, instance, {&cartridges, &browse, &apply, &cancel})
{
    this->cartridges = &cartridges;
    this->apply = &apply;
    cartridges.setFocus();
}

Slot2ControllerNavigation::Slot2ControllerNavigation(QDialog& dialog, EmuInstance& instance,
    QList<QWidget*> controls)
    : QObject(&dialog), dialog(dialog), instance(instance), controls(std::move(controls))
{
    elapsed.start();
    connect(&timer, &QTimer::timeout, this, [this] { poll(); });
    timer.start(16);
}

void Slot2ControllerNavigation::moveFocus(int step)
{
    int index = controls.indexOf(dialog.focusWidget());
    if (index < 0) index = 0;
    for (int attempt = 0; attempt < controls.size(); ++attempt)
    {
        index = (index + step + controls.size()) % controls.size();
        if (controls[index]->isEnabled() && controls[index]->isVisible())
        {
            controls[index]->setFocus(Qt::OtherFocusReason);
            return;
        }
    }
}

void Slot2ControllerNavigation::selectDrive(QFileDialog& browser)
{
    QStringList drives;
    for (const auto& drive : QDir::drives())
        drives.append(drive.absoluteFilePath());
    bool accepted = false;
    const auto selected = QInputDialog::getItem(&browser, tr("Select drive"), tr("Drive"),
        drives, 0, false, &accepted);
    if (accepted)
        browser.setDirectory(selected);
}

void Slot2ControllerNavigation::navigateFiles(QFileDialog& browser, int direction, bool confirm, bool drives)
{
    auto* view = browser.findChild<QListView*>("listView");
    if (!view || !view->model()) return;
    if (drives)
    {
        QTimer::singleShot(0, &browser, [this, &browser] { selectDrive(browser); });
        return;
    }
    if (direction == Qt::Key_Left)
    {
        auto parent = browser.directory();
        if (parent.cdUp()) browser.setDirectory(parent);
        return;
    }

    auto* model = view->model();
    const auto root = view->rootIndex();
    const int count = model->rowCount(root);
    if (count <= 0) return;
    if (view->currentIndex().isValid() && !direction && !confirm) return;
    int row = view->currentIndex().isValid() ? view->currentIndex().row() : 0;
    if (direction == Qt::Key_Up) --row;
    if (direction == Qt::Key_Down) ++row;
    const auto index = model->index(std::clamp(row, 0, count - 1), 0, root);
    view->setCurrentIndex(index);
    view->scrollTo(index);
    if (direction || confirm) view->setFocus(Qt::OtherFocusReason);
    if (!confirm && direction != Qt::Key_Right) return;
    const auto path = index.data(QFileSystemModel::FilePathRole).toString();
    if (path.isEmpty()) return;
    if (QFileInfo(path).isDir())
        browser.setDirectory(path);
    else
    {
        browser.selectFile(path);
        QMetaObject::invokeMethod(&browser, "accept", Qt::DirectConnection);
    }
}

void Slot2ControllerNavigation::poll()
{
    if (!dialog.isVisible()) return;
    if (!initialized)
    {
        if (cartridges) cartridges->setFocus(Qt::OtherFocusReason);
        initialized = true;
    }
    QWidget* active = QApplication::activeModalWidget();
    if (!active) active = &dialog;
    if (!belongsTo(active, &dialog))
    {
        auto* message = qobject_cast<QMessageBox*>(active);
        if (!message || message->parentWidget() != dialog.parentWidget()) return;
    }
    if (auto* popup = QApplication::activePopupWidget())
    {
        if (!belongsTo(popup, &dialog)) return;
        active = popup;
    }
    const auto [buttons, currentDevice] = instance.controllerNavigationInput();
    if (target != active || device != currentDevice)
    {
        target = active;
        device = currentDevice;
        waitingForRelease = true;
        previous = 0;
        repeatDirection = 0;
        if (auto* browser = qobject_cast<QFileDialog*>(active))
        {
            browser->setViewMode(QFileDialog::List);
            if (auto* view = browser->findChild<QListView*>("listView"))
            {
                view->setFlow(QListView::TopToBottom);
                view->setWrapping(false);
                view->setFocus(Qt::OtherFocusReason);
            }
            if (!browser->findChild<QLabel*>("slot2BrowserHint"))
            {
                auto* hint = new QLabel(tr("Up/down: choose   A: open   Left: parent folder   B: back   X: drives"), browser);
                hint->setObjectName("slot2BrowserHint");
                hint->setWordWrap(true);
                if (auto* grid = qobject_cast<QGridLayout*>(browser->layout()))
                    grid->addWidget(hint, grid->rowCount(), 0, 1, grid->columnCount());
            }
        }
    }
    if (waitingForRelease)
    {
        if (buttons == 0) waitingForRelease = false;
        previous = buttons;
        return;
    }
    const unsigned pressed = buttons & ~previous;
    previous = buttons;
    const auto now = elapsed.elapsed();
    const unsigned direction = buttons & Directions;
    unsigned movement = pressed & Directions;
    if (direction != repeatDirection)
    {
        repeatDirection = direction;
        nextRepeat = now + 350;
    }
    else if (direction && now >= nextRepeat)
    {
        movement = direction;
        nextRepeat = now + 90;
    }
    int key = 0;
    if (movement == Up) key = Qt::Key_Up;
    if (movement == Down) key = Qt::Key_Down;
    if (movement == Left) key = Qt::Key_Left;
    if (movement == Right) key = Qt::Key_Right;

    if (auto* browser = qobject_cast<QFileDialog*>(active))
    {
        if (pressed & Back) { browser->reject(); return; }
        navigateFiles(*browser, key, pressed & Confirm, pressed & Apply);
        return;
    }
    if (active != &dialog)
    {
        if (pressed & Back) { sendKey(active, Qt::Key_Escape); return; }
        if (auto* input = qobject_cast<QInputDialog*>(active))
        {
            if (key)
                if (auto* combo = input->findChild<QComboBox*>())
                    sendKey(combo, key);
            if (pressed & Confirm) input->accept();
        }
        else
        {
            QWidget* focus = active->focusWidget();
            if (!focus || !active->isAncestorOf(focus)) focus = active;
            if (key) sendKey(focus, key);
            if (pressed & Confirm) sendKey(focus, Qt::Key_Return);
        }
        return;
    }
    if (pressed & Back) { dialog.reject(); return; }
    if (!cartridges)
    {
        if (key) moveFocus(key == Qt::Key_Up || key == Qt::Key_Left ? -1 : 1);
        if (pressed & Confirm)
            if (auto* button = qobject_cast<QAbstractButton*>(dialog.focusWidget()))
                QTimer::singleShot(0, button, &QAbstractButton::click);
        return;
    }
    if (pressed & Apply)
    {
        if (apply->isEnabled()) QTimer::singleShot(0, apply, &QPushButton::click);
        return;
    }
    if ((key == Qt::Key_Up || key == Qt::Key_Down) && dialog.focusWidget() == cartridges)
    {
        const int step = key == Qt::Key_Up ? -1 : 1;
        cartridges->setCurrentIndex(std::clamp(cartridges->currentIndex() + step, 0, cartridges->count() - 1));
    }
    else if (key)
        moveFocus(key == Qt::Key_Up || key == Qt::Key_Left ? -1 : 1);
    if (pressed & Confirm)
    {
        if (dialog.focusWidget() == cartridges) moveFocus(1);
        else if (auto* button = qobject_cast<QAbstractButton*>(dialog.focusWidget()))
            QTimer::singleShot(0, button, &QAbstractButton::click);
    }
}
