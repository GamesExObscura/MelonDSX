#ifndef PIANOKEYBOARD_H
#define PIANOKEYBOARD_H

#include <QWidget>

class EmuInstance;

class PianoKeyboard : public QWidget
{
    Q_OBJECT

public:
    PianoKeyboard(EmuInstance& instance, QWidget* parent);

signals:
    void visibilityChanged();

protected:
    bool event(QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    unsigned noteAt(QPointF position) const;
    void setKey(QKeyEvent* event, bool pressed);
    void publishNotes();

    EmuInstance& instance;
    unsigned keyboardNotes = 0;
    unsigned mouseNote = 0;
    unsigned touchNotes = 0;
};

#endif
