// SPDX-License-Identifier: GPL-3.0-or-later
#include "UpdateChecker.h"
#include "version.h"

#include <QApplication>
#include <QDesktopServices>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPushButton>
#include <QRegularExpression>

UpdateChecker::UpdateChecker(QString installedVersion, QNetworkAccessManager* network, QObject* parent)
    : QObject(parent), installedVersion(std::move(installedVersion)),
      network(network ? network : new QNetworkAccessManager(this))
{
    qRegisterMetaType<UpdateChecker::Result>();
    startupTimer.setSingleShot(true);
    connect(&startupTimer, &QTimer::timeout, this, [this] {
        if (startupAttempted || isChecking()) return;
        startupAttempted = true;
        manual = false;
        begin();
    });
    noticeTimer.setSingleShot(true);
    connect(&noticeTimer, &QTimer::timeout, this, &UpdateChecker::presentNotice);
    connect(this, &UpdateChecker::checked, this, &UpdateChecker::queueNotice);
}

UpdateChecker& UpdateChecker::instance()
{
    static QPointer<UpdateChecker> checker;
    if (!checker) checker = new UpdateChecker(QStringLiteral(MELONDSX_VERSION), nullptr, qApp);
    return *checker;
}

QUrl UpdateChecker::apiUrl()
{
    return QUrl(QStringLiteral("https://api.github.com/repos/GamesExObscura/MelondsX/releases/latest"));
}

QUrl UpdateChecker::releasesUrl()
{
    return QUrl(QStringLiteral("https://github.com/GamesExObscura/MelondsX/releases"));
}

QVersionNumber UpdateChecker::parseVersion(const QString& version)
{
    static const QRegularExpression pattern(QStringLiteral("^[vV]?([0-9]+(?:\\.[0-9]+){0,3})(?:\\+[0-9A-Za-z.-]+)?$"));
    const auto match = pattern.match(version.trimmed());
    if (!match.hasMatch()) return {};
    const auto numeric = match.captured(1);
    const auto parsed = QVersionNumber::fromString(numeric);
    if (parsed.segmentCount() != numeric.count('.') + 1) return {};
    return parsed.normalized();
}

UpdateChecker::Result UpdateChecker::evaluate(int httpStatus, const QByteArray& response, const QString& installedVersion)
{
    Result result;
    result.installedVersion = installedVersion;
    result.releasePage = releasesUrl();
    if (httpStatus == 404)
    {
        result.status = Status::NoPublicRelease;
        result.message = tr("No public melonDSX release is available at this GitHub address yet. The repository or its releases may not be public yet.");
        return result;
    }
    if (httpStatus == 403 || httpStatus == 429)
    {
        result.message = tr("GitHub declined or limited the update request. Please try again later.");
        return result;
    }
    if (httpStatus != 200)
    {
        result.message = tr("GitHub could not provide the latest release (HTTP %1).").arg(httpStatus);
        return result;
    }
    if (response.size() > MaxResponseBytes)
    {
        result.message = tr("GitHub's release response was too large.");
        return result;
    }
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(response, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject())
    {
        result.message = tr("GitHub returned unexpected release information.");
        return result;
    }
    const auto release = document.object();
    if (release.value("draft").toBool() || release.value("prerelease").toBool())
    {
        result.status = Status::NoPublicRelease;
        result.message = tr("No stable public melonDSX release is available yet.");
        return result;
    }
    const auto tag = release.value("tag_name").toString();
    const auto latest = parseVersion(tag);
    const auto installed = parseVersion(installedVersion);
    if (latest.isNull() || installed.isNull())
    {
        result.message = tr("The release version could not be compared. melonDSX releases need numeric tags such as v1.0.0.");
        return result;
    }
    result.latestVersion = tag;
    // Construct the link ourselves; never open a URL supplied in release JSON.
    result.releasePage = QUrl::fromEncoded(releasesUrl().toEncoded() + "/tag/" + QUrl::toPercentEncoding(tag));
    result.status = QVersionNumber::compare(latest, installed) > 0 ? Status::UpdateAvailable : Status::UpToDate;
    return result;
}

void UpdateChecker::scheduleStartupCheck(QWidget* owner)
{
    if (startupScheduled || startupAttempted) return;
    startupScheduled = true;
    requestOwner = owner;
    startupTimer.start(1500);
}

void UpdateChecker::checkManually(QWidget* owner)
{
    startupAttempted = true;
    startupTimer.stop();
    requestOwner = owner;
    manual = true;
    if (!isChecking()) begin();
}

void UpdateChecker::begin()
{
    response.clear();
    responseTooLarge = false;
    QNetworkRequest request(apiUrl());
    request.setRawHeader("User-Agent", "melonDSX/" + installedVersion.toUtf8());
    request.setRawHeader("Accept", "application/vnd.github+json");
    request.setRawHeader("X-GitHub-Api-Version", "2022-11-28");
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    request.setTransferTimeout(TimeoutMs);
    reply = network->get(request);
    reply->setReadBufferSize(MaxResponseBytes + 1);
    connect(reply, &QNetworkReply::readyRead, this, &UpdateChecker::readResponse);
    connect(reply, &QNetworkReply::finished, this, &UpdateChecker::finish);
    QTimer::singleShot(TimeoutMs, reply, [pending = reply] {
        if (pending && !pending->isFinished()) pending->abort();
    });
    emit checkingChanged(true);
}

void UpdateChecker::readResponse()
{
    if (!reply || responseTooLarge) return;
    response += reply->read(MaxResponseBytes + 1 - response.size());
    if (response.size() > MaxResponseBytes)
    {
        responseTooLarge = true;
        reply->abort();
    }
}

void UpdateChecker::finish()
{
    if (!reply) return;
    readResponse();
    if (!reply) return; // An abort during readyRead can finish a reply synchronously.
    Result result;
    result.installedVersion = installedVersion;
    result.releasePage = releasesUrl();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (responseTooLarge)
        result.message = tr("GitHub's release response was too large.");
    else if (status < 400 && reply->error() != QNetworkReply::NoError)
        result.message = tr("Could not check for updates. Check your internet connection and try again.") + "\n" + reply->errorString();
    else
        result = evaluate(status, response, installedVersion);
    reply->deleteLater();
    reply.clear();
    emit checkingChanged(false);
    emit checked(result, manual);
}

void UpdateChecker::queueNotice(const Result& result, bool userInitiated)
{
    if (!userInitiated && (result.status != Status::UpdateAvailable || startupNoticeShown)) return;
    pendingResult = result;
    pendingManual = userInitiated;
    pendingOwner = requestOwner;
    noticeTimer.stop();
    presentNotice();
}

void UpdateChecker::presentNotice()
{
    if (QApplication::activeModalWidget() && QApplication::activeModalWidget() != notice)
    {
        noticeTimer.start(250);
        return;
    }
    if (!pendingManual && startupNoticeShown) return;
    if (notice) notice->close();
    const auto& result = pendingResult;
    const bool available = result.status == Status::UpdateAvailable;
    QString text;
    if (available)
        text = tr("melonDSX %1 is available.\nInstalled version: %2.").arg(result.latestVersion, result.installedVersion);
    else if (result.status == Status::UpToDate)
        text = tr("melonDSX %1 is up to date.\nLatest published release: %2.").arg(result.installedVersion, result.latestVersion);
    else
        text = result.message;

    auto* box = new QMessageBox(result.status == Status::Failed ? QMessageBox::Warning : QMessageBox::Information,
        available ? tr("melonDSX update available") : tr("Check for updates"), text, QMessageBox::NoButton, pendingOwner);
    notice = box;
    box->setObjectName("MelonDSXUpdateNotice");
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->setTextFormat(Qt::PlainText);
    box->setProperty("releaseUrl", result.releasePage);
    if (available || result.status == Status::NoPublicRelease)
    {
        auto* open = box->addButton(available ? tr("Open release page") : tr("Open releases page"), QMessageBox::ActionRole);
        connect(open, &QPushButton::clicked, box, [page = result.releasePage] { QDesktopServices::openUrl(page); });
    }
    box->addButton(available ? tr("Not now") : tr("OK"), QMessageBox::RejectRole);
    if (pendingManual)
    {
        box->setWindowModality(Qt::WindowModal);
        box->open();
    }
    else
    {
        startupNoticeShown = true;
        box->setWindowModality(Qt::NonModal);
        box->setAttribute(Qt::WA_ShowWithoutActivating);
        box->show();
    }
}
