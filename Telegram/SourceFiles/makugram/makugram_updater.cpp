/*
This file is part of MakuGram,
a custom Telegram Desktop client fork.
*/
#include "makugram/makugram_updater.h"
#include "makugram/makugram_lang.h"
#include "settings.h"
#include "core/application.h"
#include "core/update_checker.h"

#include "ui/layers/generic_box.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/buttons.h"
#include "ui/basic_click_handlers.h"
#include "lang/lang_keys.h"
#include "window/window_session_controller.h"
#include "styles/style_boxes.h"
#include "styles/style_layers.h"

#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QJsonArray>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QDir>
#include <QtCore/QDirIterator>
#include <QtCore/QProcess>
#include <QtCore/QPointer>
#include <QtCore/QCoreApplication>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkRequest>
#include <QtNetwork/QNetworkReply>
#include <ksandbox.h>

#ifdef Q_OS_WIN
#include <windows.h>
#include <shellapi.h>
#endif

namespace MakuGram {

void CleanOldUpdateFiles() {
	if (KSandbox::isFlatpak()) {
		return;
	}
	const auto oldExe = cExeDir() + cExeName() + u".old"_q;
	if (QFile::exists(oldExe)) {
		QFile::remove(oldExe);
	}
	const auto updateDir = cWorkingDir() + u"tupdates/makugram"_q;
	if (QDir(updateDir).exists()) {
		QDir(updateDir).removeRecursively();
	}
}

namespace {

struct VersionParts {
	int major = 0;
	int minor = 0;
	int patch = 0;

	bool operator<(const VersionParts &other) const {
		if (major != other.major) return major < other.major;
		if (minor != other.minor) return minor < other.minor;
		return patch < other.patch;
	}
};

VersionParts ParseVersion(QString tag) {
	tag = tag.trimmed();
	if (tag.startsWith('v', Qt::CaseInsensitive)) {
		tag = tag.mid(1);
	}
	const auto parts = tag.split('.');
	VersionParts result;
	if (!parts.isEmpty()) result.major = parts[0].toInt();
	if (parts.size() > 1) result.minor = parts[1].toInt();
	if (parts.size() > 2) result.patch = parts[2].toInt();
	return result;
}

struct ReleaseAsset {
	QString name;
	QString url;
	qint64 size = 0;
};

struct ReleaseInfo {
	QString tag;
	QString name;
	QString body;
	QString htmlUrl;
	ReleaseAsset asset;
};

bool ApplyUpdateAndRestart(const QString &newExePath, QString *outError = nullptr) {
	const auto currentExe = cExeDir() + cExeName();
	const auto oldExe = currentExe + u".old"_q;
	const auto modulesSrc = QFileInfo(newExePath).dir().filePath(u"modules"_q);
	const auto hasModulesSrc = QDir(modulesSrc).exists();
	const auto modulesDst = cExeDir() + u"modules"_q;
	const auto updateDir = cWorkingDir() + u"tupdates/makugram"_q;

#ifdef Q_OS_WIN
	SetFileAttributesW(reinterpret_cast<const wchar_t*>(currentExe.utf16()), FILE_ATTRIBUTE_NORMAL);
	if (QFile::exists(oldExe)) {
		SetFileAttributesW(reinterpret_cast<const wchar_t*>(oldExe.utf16()), FILE_ATTRIBUTE_NORMAL);
		QFile::remove(oldExe);
	}
#else
	if (QFile::exists(oldExe)) {
		QFile::remove(oldExe);
	}
#endif

	if (QFile::rename(currentExe, oldExe)) {
		bool placed = false;
		if (QFile::rename(newExePath, currentExe)) {
			placed = true;
		} else if (QFile::copy(newExePath, currentExe)) {
			placed = true;
		}

		if (placed) {
			if (hasModulesSrc) {
				QDir().mkpath(modulesDst);
				QDirIterator modIt(modulesSrc, QDir::Files, QDirIterator::Subdirectories);
				while (modIt.hasNext()) {
					const auto srcFile = modIt.next();
					const auto rel = QDir(modulesSrc).relativeFilePath(srcFile);
					const auto targetPath = modulesDst + u"/"_q + rel;
					QDir().mkpath(QFileInfo(targetPath).dir().absolutePath());
					QFile::remove(targetPath);
					QFile::copy(srcFile, targetPath);
				}
			}
			QDir(updateDir).removeRecursively();

#ifdef Q_OS_WIN
			const auto psEscape = [](QString s) {
				return s.replace(u"'"_q, u"''"_q);
			};
			const auto nativeOld = psEscape(QDir::toNativeSeparators(oldExe));
			QProcess::startDetached(
				u"powershell.exe"_q,
				{
					u"-NoProfile"_q,
					u"-NonInteractive"_q,
					u"-WindowStyle"_q,
					u"Hidden"_q,
					u"-Command"_q,
					QString("for ($i=0; $i -lt 30; $i++) { Start-Sleep -Seconds 1; if (!(Test-Path -LiteralPath '%1')) { break }; Remove-Item -LiteralPath '%1' -Force -ErrorAction SilentlyContinue; if (!(Test-Path -LiteralPath '%1')) { break } }").arg(nativeOld),
				});
#endif
			cSetRestarting(true);
			cSetRestartingToSettings(false);
			Core::Quit();
			return true;
		} else {
			QFile::rename(oldExe, currentExe);
		}
	}

#ifdef Q_OS_WIN
	const auto psEscape = [](QString s) {
		return s.replace(u"'"_q, u"''"_q);
	};
	const auto nativeCurrent = psEscape(QDir::toNativeSeparators(currentExe));
	const auto nativeOld = psEscape(QDir::toNativeSeparators(oldExe));
	const auto nativeNew = psEscape(QDir::toNativeSeparators(newExePath));
	const auto nativeModulesSrc = psEscape(QDir::toNativeSeparators(modulesSrc));
	const auto nativeModulesDst = psEscape(QDir::toNativeSeparators(modulesDst));
	const auto nativeUpdateDir = psEscape(QDir::toNativeSeparators(updateDir));
	const auto nativeWorkDir = psEscape(QDir::toNativeSeparators(cWorkingDir()));

	QString modulesStep;
	if (hasModulesSrc) {
		modulesStep = QString(
			"if (Test-Path -LiteralPath '%1') { "
			"New-Item -ItemType Directory -Path '%2' -Force | Out-Null; "
			"Copy-Item -Path (Join-Path '%1' '*') -Destination '%2' -Recurse -Force -ErrorAction SilentlyContinue "
			"}; ")
			.arg(nativeModulesSrc)
			.arg(nativeModulesDst);
	}

	const auto script = QString(
		"Start-Sleep -Milliseconds 1200; "
		"Stop-Process -Id %1 -Force -ErrorAction SilentlyContinue; "
		"Start-Sleep -Milliseconds 300; "
		"if (Test-Path -LiteralPath '%3') { Remove-Item -LiteralPath '%3' -Force -ErrorAction SilentlyContinue }; "
		"Move-Item -LiteralPath '%2' -Destination '%3' -Force; "
		"Move-Item -LiteralPath '%4' -Destination '%2' -Force; "
		"%5"
		"if (Test-Path -LiteralPath '%6') { Remove-Item -LiteralPath '%6' -Recurse -Force -ErrorAction SilentlyContinue }; "
		"if (Get-Process -Name explorer -ErrorAction SilentlyContinue) { "
		"Start-Process -FilePath 'explorer.exe' -ArgumentList ('\"' + '%2' + '\"') "
		"} else { "
		"Start-Process -FilePath '%2' -ArgumentList @('-workdir', '%7') "
		"}")
		.arg(quint64(GetCurrentProcessId()))
		.arg(nativeCurrent)
		.arg(nativeOld)
		.arg(nativeNew)
		.arg(modulesStep)
		.arg(nativeUpdateDir)
		.arg(nativeWorkDir);

	const auto utf16 = script.toStdWString();
	const auto bytes = QByteArray(reinterpret_cast<const char*>(utf16.data()), int(utf16.size() * sizeof(wchar_t)));
	const auto encodedScript = QString::fromLatin1(bytes.toBase64());
	const auto args = QString("-NoProfile -WindowStyle Hidden -EncodedCommand %1").arg(encodedScript);

	const auto res = ShellExecuteW(
		nullptr,
		L"runas",
		L"powershell.exe",
		reinterpret_cast<const wchar_t*>(args.utf16()),
		nullptr,
		SW_HIDE);

	if (reinterpret_cast<INT_PTR>(res) > 32) {
		cSetRestarting(false);
		Core::Quit();
		return true;
	}
#endif

	if (outError) {
		*outError = Tr::Get(
			u"Не удалось обновить MakuGram.exe (нет прав доступа)."_q,
			u"Failed to update MakuGram.exe (access denied)."_q);
	}
	return false;
}

struct DownloadSession {
	QPointer<QNetworkReply> reply;
	std::unique_ptr<QFile> file;
	QString downloadPath;
	QString extractedExePath;
	bool isZip = false;
	bool readyToRestart = false;
};

class UpdateManager final : public QObject {
public:
	static UpdateManager &instance() {
		static UpdateManager mgr;
		return mgr;
	}

	void check(base::weak_ptr<Window::SessionController> weakController, bool silent) {
		const auto oldExe = cExeDir() + cExeName() + u".old"_q;
		if (QFile::exists(oldExe)) {
			QFile::remove(oldExe);
		}

		if (_inProgress) {
			if (!silent) {
				if (const auto controller = weakController.get()) {
					controller->showToast(Tr::Get(
						u"Проверка обновлений уже выполняется..."_q,
						u"Update check is already in progress..."_q));
				}
			}
			return;
		}
		_inProgress = true;

		if (!_network) {
			_network = std::make_unique<QNetworkAccessManager>(this);
		}

		const auto repo = QString::fromLatin1(kGitHubRepo);
		const auto url = QUrl(u"https://api.github.com/repos/%1/releases/latest"_q.arg(repo));
		auto request = QNetworkRequest(url);
		request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
		request.setRawHeader("User-Agent", "MakuGram-App");
		request.setRawHeader("Accept", "application/vnd.github.v3+json");

		const auto reply = _network->get(request);
		connect(reply, &QNetworkReply::finished, this, [=]() {
			_inProgress = false;
			reply->deleteLater();

			const auto controller = weakController.get();

			if (reply->error() != QNetworkReply::NoError) {
				if (!silent && controller) {
					controller->showToast(Tr::Get(
						u"Не удалось проверить обновления. Проверьте соединение с интернетом."_q,
						u"Failed to check for updates. Check your internet connection."_q));
				}
				return;
			}

			const auto data = reply->readAll();
			QJsonParseError parseError;
			const auto doc = QJsonDocument::fromJson(data, &parseError);
			if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
				if (!silent && controller) {
					controller->showToast(Tr::Get(
						u"Ошибка обработки ответа от GitHub."_q,
						u"Error parsing response from GitHub."_q));
				}
				return;
			}

			const auto obj = doc.object();
			ReleaseInfo info;
			info.tag = obj.value(u"tag_name"_q).toString();
			info.name = obj.value(u"name"_q).toString();
			info.htmlUrl = obj.value(u"html_url"_q).toString();
			info.body = obj.value(u"body"_q).toString();

			const auto assets = obj.value(u"assets"_q).toArray();

#if defined(Q_OS_WIN)
			for (const auto &val : assets) {
				const auto a = val.toObject();
				const auto aName = a.value(u"name"_q).toString();
				if (aName.endsWith(u".zip"_q, Qt::CaseInsensitive)
					&& (aName.contains(u"portable"_q, Qt::CaseInsensitive)
						|| aName.contains(u"win"_q, Qt::CaseInsensitive)
						|| aName.contains(u"windows"_q, Qt::CaseInsensitive))
					&& !aName.contains(u"mac"_q, Qt::CaseInsensitive)
					&& !aName.contains(u"osx"_q, Qt::CaseInsensitive)
					&& !aName.contains(u"linux"_q, Qt::CaseInsensitive)
					&& !aName.contains(u"setup"_q, Qt::CaseInsensitive)
					&& !aName.contains(u"installer"_q, Qt::CaseInsensitive)) {
					info.asset.name = aName;
					info.asset.url = a.value(u"browser_download_url"_q).toString();
					info.asset.size = a.value(u"size"_q).toVariant().toLongLong();
					break;
				}
			}

			if (info.asset.url.isEmpty()) {
				for (const auto &val : assets) {
					const auto a = val.toObject();
					const auto aName = a.value(u"name"_q).toString();
					if (aName.endsWith(u".zip"_q, Qt::CaseInsensitive)
						&& !aName.contains(u"mac"_q, Qt::CaseInsensitive)
						&& !aName.contains(u"osx"_q, Qt::CaseInsensitive)
						&& !aName.contains(u"linux"_q, Qt::CaseInsensitive)
						&& !aName.contains(u"setup"_q, Qt::CaseInsensitive)
						&& !aName.contains(u"installer"_q, Qt::CaseInsensitive)) {
						info.asset.name = aName;
						info.asset.url = a.value(u"browser_download_url"_q).toString();
						info.asset.size = a.value(u"size"_q).toVariant().toLongLong();
						break;
					}
				}
			}

			if (info.asset.url.isEmpty()) {
				for (const auto &val : assets) {
					const auto a = val.toObject();
					const auto aName = a.value(u"name"_q).toString();
					if (aName.endsWith(u".exe"_q, Qt::CaseInsensitive)
						&& !aName.contains(u"setup"_q, Qt::CaseInsensitive)
						&& !aName.contains(u"installer"_q, Qt::CaseInsensitive)) {
						info.asset.name = aName;
						info.asset.url = a.value(u"browser_download_url"_q).toString();
						info.asset.size = a.value(u"size"_q).toVariant().toLongLong();
						break;
					}
				}
			}
#elif defined(Q_OS_MAC)
			for (const auto &val : assets) {
				const auto a = val.toObject();
				const auto aName = a.value(u"name"_q).toString();
				if ((aName.endsWith(u".zip"_q, Qt::CaseInsensitive) || aName.endsWith(u".dmg"_q, Qt::CaseInsensitive))
					&& (aName.contains(u"mac"_q, Qt::CaseInsensitive) || aName.contains(u"osx"_q, Qt::CaseInsensitive) || aName.contains(u"darwin"_q, Qt::CaseInsensitive))) {
					info.asset.name = aName;
					info.asset.url = a.value(u"browser_download_url"_q).toString();
					info.asset.size = a.value(u"size"_q).toVariant().toLongLong();
					break;
				}
			}
#elif defined(Q_OS_LINUX)
			for (const auto &val : assets) {
				const auto a = val.toObject();
				const auto aName = a.value(u"name"_q).toString();
				if (aName.contains(u"linux"_q, Qt::CaseInsensitive)
					&& (aName.endsWith(u".tar.xz"_q, Qt::CaseInsensitive)
						|| aName.endsWith(u".tar.gz"_q, Qt::CaseInsensitive)
						|| aName.endsWith(u".AppImage"_q, Qt::CaseInsensitive))) {
					info.asset.name = aName;
					info.asset.url = a.value(u"browser_download_url"_q).toString();
					info.asset.size = a.value(u"size"_q).toVariant().toLongLong();
					break;
				}
			}
#endif

			const auto currentVer = ParseVersion(kVersion);
			const auto latestVer = ParseVersion(info.tag);

			if (currentVer < latestVer) {
				if (controller) {
					showUpdateBox(controller, info);
				}
			} else {
				if (!silent && controller) {
					controller->showToast(Tr::Get(
						QString::fromUtf8("У вас установлена последняя версия MakuGram (v%1)").arg(kVersion),
						QString::fromUtf8("You have the latest version of MakuGram (v%1)").arg(kVersion)));
				}
			}
		});
	}

private:
	void showUpdateBox(
			not_null<Window::SessionController*> controller,
			const ReleaseInfo &release) {
		controller->show(Box([=](not_null<Ui::GenericBox*> box) {
			box->setWidth(500);
			box->setTitle(Tr::Value(
				u"Доступно обновление MakuGram!"_q,
				u"MakuGram update available!"_q));

			QString versionInfo = Tr::Get(
				u"Найдена новая версия: %1 (текущая: v%2)"_q,
				u"New version available: %1 (current: v%2)"_q
			).arg(release.tag.startsWith('v') ? release.tag : ("v" + release.tag)).arg(kVersion);

			if (!release.name.isEmpty() && release.name != release.tag) {
				versionInfo += u"\n"_q + release.name;
			}
			if (release.asset.size > 0) {
				const auto mb = double(release.asset.size) / (1024.0 * 1024.0);
				versionInfo += u"\n"_q + Tr::Get(
					QString::fromUtf8("Размер обновления: ~%1 МБ").arg(QString::number(mb, 'f', 1)),
					QString::fromUtf8("Update size: ~%1 MB").arg(QString::number(mb, 'f', 1)));
			}

			box->addRow(
				object_ptr<Ui::FlatLabel>(
					box,
					versionInfo,
					st::boxLabel),
				st::boxRowPadding);

			if (!release.body.trimmed().isEmpty()) {
				const auto cleanBody = release.body.left(350)
					+ (release.body.length() > 350 ? u"..."_q : QString());
				box->addRow(
					object_ptr<Ui::FlatLabel>(
						box,
						cleanBody,
						st::boxDividerLabel),
					st::boxRowPadding);
			}

			const auto statusLabel = box->addRow(
				object_ptr<Ui::FlatLabel>(
					box,
					QString(),
					st::boxDividerLabel),
				st::boxRowPadding);
			statusLabel->hide();

			const auto weakStatus = QPointer<Ui::FlatLabel>(statusLabel);
			const auto session = std::make_shared<DownloadSession>();

			auto weakActionBtn = std::make_shared<QPointer<Ui::RoundButton>>();

			const auto actionBtn = box->addButton(
				Tr::Value(u"Скачать и обновить"_q, u"Download & Update"_q),
				[=]() {
					const auto btn = weakActionBtn ? weakActionBtn->data() : nullptr;
					const auto status = weakStatus.data();

					if (session->readyToRestart) {
						if (btn) btn->setEnabled(false);
						if (status) {
							status->setText(Tr::Get(
								u"Применение обновления и перезапуск..."_q,
								u"Applying update and restarting..."_q));
							status->show();
						}
						QString errorMsg;
						if (!ApplyUpdateAndRestart(session->extractedExePath, &errorMsg)) {
							if (status) {
								status->setText(errorMsg);
								status->show();
							}
							if (btn) {
								btn->setEnabled(true);
								btn->setText(Tr::Value(u"Попробовать снова"_q, u"Try again"_q));
							}
						}
						return;
					}

					if (release.asset.url.isEmpty()) {
						UrlClickHandler::Open(release.htmlUrl.isEmpty()
							? u"https://github.com/MarkAdderly/MakuGram/releases/latest"_q
							: release.htmlUrl);
						box->closeBox();
						return;
					}

					if (btn) {
						btn->setEnabled(false);
						btn->setText(Tr::Value(u"Загрузка..."_q, u"Downloading..."_q));
					}
					if (status) {
						status->setText(Tr::Get(
							u"Подключение к серверу обновлений..."_q,
							u"Connecting to update server..."_q));
						status->show();
					}

					const auto updateDir = cWorkingDir() + u"tupdates/makugram/"_q;
					QDir().mkpath(updateDir);

					session->isZip = release.asset.name.endsWith(u".zip"_q, Qt::CaseInsensitive);
					session->downloadPath = updateDir + (session->isZip ? u"update.zip"_q : u"MakuGram_new.exe"_q);

					QFile::remove(session->downloadPath);
					session->file = std::make_unique<QFile>(session->downloadPath);
					if (!session->file->open(QIODevice::WriteOnly)) {
						if (status) {
							status->setText(Tr::Get(
								u"Ошибка: не удалось создать временный файл."_q,
								u"Error: failed to create temporary file."_q));
						}
						if (btn) {
							btn->setEnabled(true);
							btn->setText(Tr::Value(u"Попробовать снова"_q, u"Try again"_q));
						}
						return;
					}

					auto request = QNetworkRequest(QUrl(release.asset.url));
					request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
					request.setRawHeader("User-Agent", "MakuGram-App");

					const auto reply = _network->get(request);
					session->reply = reply;

					connect(reply, &QNetworkReply::readyRead, this, [=]() {
						if (session->file && session->file->isOpen()) {
							session->file->write(reply->readAll());
						}
					});

					connect(reply, &QNetworkReply::downloadProgress, this, [=](qint64 received, qint64 total) {
						if (const auto lbl = weakStatus.data()) {
							if (total > 0) {
								const auto mbRec = double(received) / (1024.0 * 1024.0);
								const auto mbTot = double(total) / (1024.0 * 1024.0);
								const auto pct = int((received * 100) / total);
								lbl->setText(Tr::Get(
									QString::fromUtf8("Загрузка: %1 / %2 МБ (%3%)")
										.arg(QString::number(mbRec, 'f', 1))
										.arg(QString::number(mbTot, 'f', 1))
										.arg(pct),
									QString::fromUtf8("Downloading: %1 / %2 MB (%3%)")
										.arg(QString::number(mbRec, 'f', 1))
										.arg(QString::number(mbTot, 'f', 1))
										.arg(pct)));
							} else {
								const auto mbRec = double(received) / (1024.0 * 1024.0);
								lbl->setText(Tr::Get(
									QString::fromUtf8("Загружено: %1 МБ...").arg(QString::number(mbRec, 'f', 1)),
									QString::fromUtf8("Downloaded: %1 MB...").arg(QString::number(mbRec, 'f', 1))));
							}
						}
					});

					connect(reply, &QNetworkReply::finished, this, [=]() {
						reply->deleteLater();
						if (session->file && session->file->isOpen()) {
							session->file->flush();
							session->file->close();
						}

						const auto b = weakActionBtn ? weakActionBtn->data() : nullptr;
						const auto lbl = weakStatus.data();

						if (reply->error() != QNetworkReply::NoError) {
							if (reply->error() == QNetworkReply::OperationCanceledError) {
								QFile::remove(session->downloadPath);
								return;
							}
							QFile::remove(session->downloadPath);
							if (lbl) {
								lbl->setText(Tr::Get(
									QString::fromUtf8("Ошибка загрузки: %1").arg(reply->errorString()),
									QString::fromUtf8("Download error: %1").arg(reply->errorString())));
							}
							if (b) {
								b->setEnabled(true);
								b->setText(Tr::Value(u"Попробовать снова"_q, u"Try again"_q));
							}
							return;
						}

						const auto fi = QFileInfo(session->downloadPath);
						if (!fi.exists() || fi.size() < 10 * 1024 * 1024) {
							QFile::remove(session->downloadPath);
							if (lbl) {
								lbl->setText(Tr::Get(
									u"Ошибка: загруженный файл повреждён или не полон."_q,
									u"Error: downloaded file is damaged or incomplete."_q));
							}
							if (b) {
								b->setEnabled(true);
								b->setText(Tr::Value(u"Попробовать снова"_q, u"Try again"_q));
							}
							return;
						}

						QString newExePath;
						if (session->isZip) {
							if (lbl) {
								lbl->setText(Tr::Get(
									u"Распаковка обновления..."_q,
									u"Extracting update..."_q));
							}
							QCoreApplication::processEvents();

							const auto extractDir = updateDir + u"extracted/"_q;
							QDir(extractDir).removeRecursively();
							QDir().mkpath(extractDir);

							const auto hasFiles = [&]() {
								return !QDir(extractDir).entryList(
									QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty();
							};
							bool extracted = false;
							{
								QProcess tar;
#ifdef Q_OS_WIN
								const auto sysTar = u"C:/Windows/System32/tar.exe"_q;
								const auto tarBin = QFile::exists(sysTar) ? sysTar : u"tar"_q;
#else
								const auto tarBin = u"tar"_q;
#endif
								tar.start(tarBin, { u"-xf"_q, session->downloadPath, u"-C"_q, extractDir });
								if (tar.waitForFinished(60000)
									&& tar.exitStatus() == QProcess::NormalExit
									&& tar.exitCode() == 0
									&& hasFiles()) {
									extracted = true;
								}
							}
							if (!extracted) {
								QProcess ps;
								const auto psEscape = [](QString s) {
									return s.replace(u"'"_q, u"''"_q);
								};
								const auto nativeZip = psEscape(QDir::toNativeSeparators(session->downloadPath));
								const auto nativeDir = psEscape(QDir::toNativeSeparators(extractDir));
								ps.start(u"powershell"_q, {
									u"-NoProfile"_q,
									u"-NonInteractive"_q,
									u"-Command"_q,
									QString::fromUtf8("Expand-Archive -LiteralPath '%1' -DestinationPath '%2' -Force")
										.arg(nativeZip)
										.arg(nativeDir)
								});
								if (ps.waitForFinished(60000)
									&& ps.exitStatus() == QProcess::NormalExit
									&& ps.exitCode() == 0
									&& hasFiles()) {
									extracted = true;
								}
							}

							QFile::remove(session->downloadPath);

							if (!extracted) {
								if (lbl) {
									lbl->setText(Tr::Get(
										u"Ошибка распаковки архива обновления."_q,
										u"Failed to extract update archive."_q));
								}
								if (b) {
									b->setEnabled(true);
									b->setText(Tr::Value(u"Попробовать снова"_q, u"Try again"_q));
								}
								return;
							}

							QDirIterator it(extractDir, { u"*.exe"_q }, QDir::Files, QDirIterator::Subdirectories);
							while (it.hasNext()) {
								const auto found = it.next();
								const auto fn = QFileInfo(found).fileName();
								if (fn.contains(u"setup"_q, Qt::CaseInsensitive)
									|| fn.contains(u"installer"_q, Qt::CaseInsensitive)
									|| fn.contains(u"unins"_q, Qt::CaseInsensitive)) {
									continue;
								}
								if (fn.compare(cExeName(), Qt::CaseInsensitive) == 0) {
									newExePath = found;
									break;
								} else if (fn.compare(u"MakuGram.exe"_q, Qt::CaseInsensitive) == 0
									|| fn.compare(u"Telegram.exe"_q, Qt::CaseInsensitive) == 0) {
									newExePath = found;
									break;
								} else if (newExePath.isEmpty()) {
									newExePath = found;
								}
							}

							if (newExePath.isEmpty() || QFileInfo(newExePath).size() < 10 * 1024 * 1024) {
								if (lbl) {
									lbl->setText(Tr::Get(
										u"Ошибка: MakuGram.exe не найден в распакованном архиве."_q,
										u"Error: MakuGram.exe not found in extracted archive."_q));
								}
								if (b) {
									b->setEnabled(true);
									b->setText(Tr::Value(u"Попробовать снова"_q, u"Try again"_q));
								}
								return;
							}

						} else {
							newExePath = session->downloadPath;
						}

						session->extractedExePath = newExePath;
						session->readyToRestart = true;

						if (lbl) {
							lbl->setText(Tr::Get(
								u"Обновление загружено и готово к установке!\nНажмите кнопку ниже для перезапуска MakuGram."_q,
								u"Update downloaded and ready to install!\nClick the button below to restart MakuGram."_q));
						}
						if (b) {
							b->setEnabled(true);
							b->setText(Tr::Value(u"Перезапустить и обновить"_q, u"Restart and Update"_q));
						}
					});
				});

			*weakActionBtn = actionBtn;

			box->addLeftButton(tr::lng_cancel(), [=] {
				if (session->reply) {
					session->reply->abort();
				}
				box->closeBox();
			});

			box->lifetime().add([=] {
				if (session->reply) {
					session->reply->abort();
				}
			});
		}));
	}

	std::unique_ptr<QNetworkAccessManager> _network;
	bool _inProgress = false;
};

} // namespace

void CheckForUpdates(Window::SessionController *controller, bool silent) {
	if (!controller) {
		return;
	}
	if (KSandbox::isFlatpak()) {
		if (!silent) {
			Core::UpdateApplication();
		}
		return;
	}
	UpdateManager::instance().check(base::make_weak(controller), silent);
}

} // namespace MakuGram
