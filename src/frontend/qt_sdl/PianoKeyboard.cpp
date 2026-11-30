#include "PianoKeyboard.h"

#include <QKeyEvent>
#include <QPainter>
#include <QTouchEvent>
#include "EmuInstance.h"

namespace
{
constexpr int WhiteNotes[] = {0, 2, 4, 5, 7, 9, 11, 12};
constexpr int BlackNotes[] = {1, 3, 6, 8, 10};
constexpr int BlackCenters[] = {1, 2, 4, 5, 6};
constexpr int Shortcuts[] = {
    Qt::Key_A, Qt::Key_W, Qt::Key_S, Qt::Key_E, Qt::Key_D, Qt::Key_F, Qt::Key_T,
    Qt::Key_G, Qt::Key_Y, Qt::Key_H, Qt::Key_U, Qt::Key_J, Qt::Key_K,
};

QRectF blackKey(int index, qreal whiteWidth, int height)
{
    return {(BlackCenters[index] - 0.30) * whiteWidth, 0, 0.60 * whiteWidth, height * 0.61};
}
}

PianoKeyboard::PianoKeyboard(EmuInstance& instance, QWidget* parent)
    : QWidget(parent, Qt::Window), instance(instance)
{
    setWindowTitle(tr("Easy Piano"));
    setObjectName(QStringLiteral("EasyPianoKeyboard"));
    setAttribute(Qt::WA_AcceptTouchEvents);
    setFocusPolicy(Qt::StrongFocus);
    setMinimumSize(320, 100);
    resize(512, 150);
}

void PianoKeyboard::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    const qreal whiteWidth = width() / 8.0;
    const unsigned notes = keyboardNotes | mouseNote | touchNotes;
    const auto drawKey = [&](QRectF rect, int note, bool black) {
        const bool pressed = notes & (1u << note);
        painter.setPen(palette().color(QPalette::Shadow));
        painter.setBrush(pressed ? palette().color(QPalette::Highlight)
                                 : black ? QColor(35, 37, 42) : QColor(243, 241, 237));
        painter.drawRect(rect.adjusted(0.5, 0.5, -0.5, -0.5));
        painter.setPen(pressed ? palette().color(QPalette::HighlightedText)
                               : black ? Qt::white : Qt::black);
        painter.drawText(rect.adjusted(0, 0, 0, -8), Qt::AlignBottom | Qt::AlignHCenter,
                         QString(QChar(static_cast<char16_t>(Shortcuts[note]))));
    };
    for (int i = 0; i < 8; ++i)
        drawKey({whiteWidth * i, 0, whiteWidth, qreal(height())}, WhiteNotes[i], false);
    for (int i = 0; i < 5; ++i)
        drawKey(blackKey(i, whiteWidth, height()), BlackNotes[i], true);
}

unsigned PianoKeyboard::noteAt(QPointF position) const
{
    if (!QRectF(rect()).contains(position) || position.x() >= width())
        return 0;

    const qreal whiteWidth = width() / 8.0;
    for (int i = 0; i < 5; ++i)
        if (blackKey(i, whiteWidth, height()).contains(position))
            return 1u << BlackNotes[i];

    return 1u << WhiteNotes[int(position.x() / whiteWidth)];
}

void PianoKeyboard::publishNotes()
{
    instance.setPianoKeys(keyboardNotes | mouseNote | touchNotes);
    update();
}

bool PianoKeyboard::event(QEvent* event)
{
    switch (event->type())
    {
    case QEvent::TouchBegin:
    case QEvent::TouchUpdate:
    case QEvent::TouchEnd:
    {
        touchNotes = 0;
        for (const auto& point : static_cast<QTouchEvent*>(event)->points())
            if (point.state() != QEventPoint::State::Released)
                touchNotes |= noteAt(point.position());
        publishNotes();
        event->accept();
        return true;
    }
    case QEvent::TouchCancel:
        touchNotes = 0;
        publishNotes();
        event->accept();
        return true;
    case QEvent::WindowActivate:
        instance.audioMute();
        break;
    case QEvent::Show:
        emit visibilityChanged();
        break;
    case QEvent::Hide:
        emit visibilityChanged();
        [[fallthrough]];
    case QEvent::WindowDeactivate:
        keyboardNotes = mouseNote = touchNotes = 0;
        instance.keyHotkeyMask &= ~(1u << HK_HotSwapGBACart);
        publishNotes();
        instance.audioMute();
        break;
    default:
        break;
    }
    return QWidget::event(event);
}

void PianoKeyboard::setKey(QKeyEvent* event, bool pressed)
{
    for (unsigned i = 0; i < 13; ++i)
    {
        if (event->key() != Shortcuts[i])
            continue;
        if (!event->isAutoRepeat())
        {
            if (pressed) keyboardNotes |= 1u << i;
            else keyboardNotes &= ~(1u << i);
            publishNotes();
        }
        event->accept();
        return;
    }
    event->ignore();
}

void PianoKeyboard::keyPressEvent(QKeyEvent* event)
{
    // Handle the toggle here too: this top-level window owns keyboard focus
    // after opening, so the main DS window no longer receives its key events.
    if (getEventKeyVal(event) == instance.hkKeyMapping[HK_HotSwapGBACart])
    {
        if (!event->isAutoRepeat()) instance.keyHotkeyMask |= 1u << HK_HotSwapGBACart;
        event->accept();
        return;
    }
    setKey(event, true);
}

void PianoKeyboard::keyReleaseEvent(QKeyEvent* event)
{
    const int binding = instance.hkKeyMapping[HK_HotSwapGBACart];
    if (binding != -1 && event->key() == (binding & ~Qt::KeyboardModifierMask))
    {
        instance.onKeyRelease(event);
        instance.keyHotkeyMask &= ~(1u << HK_HotSwapGBACart);
    }
    setKey(event, false);
}

void PianoKeyboard::mousePressEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton)
        return;
    mouseNote = noteAt(event->position());
    publishNotes();
}

void PianoKeyboard::mouseMoveEvent(QMouseEvent* event)
{
    if (!(event->buttons() & Qt::LeftButton))
        return;
    mouseNote = noteAt(event->position());
    publishNotes();
}

void PianoKeyboard::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton)
        return;
    mouseNote = 0;
    publishNotes();
}
