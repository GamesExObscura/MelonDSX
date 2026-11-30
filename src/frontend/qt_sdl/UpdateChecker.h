// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QObject>
#include <QPointer>
#include <QTimer>
#include <QUrl>
#include <QVersionNumber>

class QWidget;
class QMessageBox;
class QNetworkAccessManager;
class QNetworkReply;

class UpdateChecker final : public QObject
{
    Q_OBJECT
public:
    enum class Status { UpdateAvailable, UpToDate, NoPublicRelease, Failed };
    Q_ENUM(Status)
    struct Result
    {
        Status status = Status::Failed;
        QString installedVersion;
        QString latestVersion;
        QString message;
        QUrl releasePage;
    };

    explicit UpdateChecker(QString installedVersion, QNetworkAccessManager* network = nullptr, QObject* parent = nullptr);
    static UpdateChecker& instance();
    static QUrl apiUrl();
    static QUrl releasesUrl();
    static QVersionNumber parseVersion(const QString& version);
    static Result evaluate(int httpStatus, const QByteArray& response, const QString& installedVersion);
    static constexpr int TimeoutMs = 10000;
    static constexpr int MaxResponseBytes = 1024 * 1024;

    void scheduleStartupCheck(QWidget* owner);
    void checkManually(QWidget* owner);
    bool isChecking() const { return !reply.isNull(); }

signals:
    void checkingChanged(bool checking);
    void checked(UpdateChecker::Result result, bool userInitiated);

private:
    void begin();
    void readResponse();
    void finish();
    void queueNotice(const Result& result, bool userInitiated);
    void presentNotice();

    QString installedVersion;
    QNetworkAccessManager* network;
    QPointer<QNetworkReply> reply;
    QByteArray response;
    bool responseTooLarge = false;
    bool manual = false;
    bool startupScheduled = false;
    bool startupAttempted = false;
    bool startupNoticeShown = false;
    QTimer startupTimer;
    QTimer noticeTimer;
    QPointer<QWidget> requestOwner;
    QPointer<QWidget> pendingOwner;
    QPointer<QMessageBox> notice;
    Result pendingResult;
    bool pendingManual = false;
};

Q_DECLARE_METATYPE(UpdateChecker::Result)
