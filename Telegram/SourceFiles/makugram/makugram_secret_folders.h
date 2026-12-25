#pragma once

#include "base/basic_types.h"
#include "base/object_ptr.h"
#include "rpl/producer.h"

#include <QtCore/QString>
#include <vector>

class QWidget;

namespace Ui {
class RpWidget;
} // namespace Ui

namespace Window {
class SessionController;
} // namespace Window

namespace MakuGram::SecretFolders {

struct SecretFolder {
	QString id;
	QString name;
	QString pin;
	std::vector<uint64> peerIds;
};

[[nodiscard]] bool IsEnabled();
void SetEnabled(bool enabled);
[[nodiscard]] rpl::producer<bool> EnabledChanges();

[[nodiscard]] std::vector<SecretFolder> FoldersForAccount(uint64 accountUserId);
void SaveFolder(uint64 accountUserId, const SecretFolder &folder);
void DeleteFolder(uint64 accountUserId, const QString &folderId);
[[nodiscard]] bool IsPeerHiddenInSecretFolder(uint64 accountUserId, uint64 peerId);
[[nodiscard]] rpl::producer<> FoldersChanges();

void ShowManageFoldersBox(not_null<Window::SessionController*> controller);

[[nodiscard]] object_ptr<Ui::RpWidget> CreateArchiveFoldersWidget(
	QWidget *parent,
	not_null<Window::SessionController*> controller);

} // namespace MakuGram::SecretFolders
