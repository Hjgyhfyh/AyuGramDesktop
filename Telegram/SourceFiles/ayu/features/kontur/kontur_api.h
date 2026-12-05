#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QJsonObject>
#include <QtCore/QString>
#include <QtCore/QUrl>
#include <QtNetwork/QNetworkAccessManager>

#include <functional>
#include <optional>

namespace Ayu::Kontur {

struct Settings {
	QString server;
	QString token;
	QString localServer;
	QString localModel;
};

struct Result {
	QJsonObject data = {};
	QString error = {};
	int status = 0;
};

using Done = std::function<void(Result)>;

[[nodiscard]] QUrl ServerRoot(const QString &url);
[[nodiscard]] QUrl LocalRoot(const QString &url);
[[nodiscard]] bool ValidToken(const QString &token);
[[nodiscard]] bool PreservesReferences(const QString &before, const QString &after);

class Api final : public QObject {
public:
	explicit Api(QObject *parent);

	void get(const Settings &settings, const QString &path, Done done);
	void post(const Settings &settings, const QString &path, QJsonObject body, Done done);
	void editLocal(const Settings &settings, const QString &draft, Done done);

private:
	void remote(
		const Settings &settings,
		const QString &path,
		std::optional<QJsonObject> body,
		Done done);
	void request(
		QNetworkAccessManager &network,
		QUrl url,
		QByteArray token,
		std::optional<QJsonObject> body,
		int timeout,
		Done done);

	QNetworkAccessManager _remote;
	QNetworkAccessManager _local;

};

} // namespace Ayu::Kontur
