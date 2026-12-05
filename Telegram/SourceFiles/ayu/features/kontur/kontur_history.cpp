#include "ayu/features/kontur/kontur_history.h"

#include "ayu/features/kontur/kontur_dialog.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "history/history.h"
#include "history/history_item.h"
#include "main/main_session.h"
#include "storage/storage_account.h"

#include <QtCore/QJsonDocument>
#include <QtWidgets/QMessageBox>

namespace Ayu::Kontur {
namespace {

constexpr auto kPref = "kontur.parry.connection";

Settings LoadSettings(Storage::Account &storage) {
	const auto data = QJsonDocument::fromJson(storage.readPref<QByteArray>(kPref)).object();
	return {
		.server = data[u"server"_q].toString(),
		.token = data[u"token"_q].toString(),
		.localServer = data[u"localServer"_q].toString(),
		.localModel = data[u"localModel"_q].toString(),
	};
}

void SaveSettings(Storage::Account &storage, const Settings &settings) {
	const auto data = QJsonObject{
		{ u"server"_q, settings.server },
		{ u"token"_q, settings.token },
		{ u"localServer"_q, settings.localServer },
		{ u"localModel"_q, settings.localModel },
	};
	storage.writePref<QByteArray>(kPref, QJsonDocument(data).toJson(QJsonDocument::Compact));
}

} // namespace

void ShowForMessages(
		QWidget *parent,
		Main::Session &session,
		const MessageIdsList &ids,
		QString position,
		std::function<void(const MessageIdsList &)> highlight,
		std::function<bool(const QString &)> insert) {
	auto eligible = MessageIdsList();
	auto texts = QStringList();
	auto bytes = qsizetype(0);
	for (const auto &id : ids) {
		const auto item = session.data().message(id);
		if (!item
			|| !item->isRegular()
			|| item->isEphemeral()
			|| item->forbidsForward()
			|| !item->history()->peer->allowsForwarding()) {
			continue;
		}
		auto text = item->originalText().text.trimmed();
		if (!text.isEmpty()) {
			bytes += text.toUtf8().size();
			eligible.push_back(id);
			texts.push_back(std::move(text));
		}
	}
	if (texts.isEmpty() || texts.size() > 16 || bytes > 12000) {
		QMessageBox::information(
			parent,
			u"Парирование"_q,
			u"Выбери от 1 до 16 доступных сообщений общим размером до 12 КБ."_q);
		return;
	}
	const auto storage = &session.local();
	ShowDialog(parent, LoadSettings(*storage), std::move(texts), std::move(position), {
		.save = [=](const Settings &settings) { SaveSettings(*storage, settings); },
		.highlight = [eligible = std::move(eligible), highlight = std::move(highlight)](const QList<int> &indices) {
			auto selected = MessageIdsList();
			for (const auto index : indices) {
				if (index >= 0 && size_t(index) < eligible.size()) {
					selected.push_back(eligible[index]);
				}
			}
			highlight(selected);
		},
		.insert = std::move(insert),
	});
}

} // namespace Ayu::Kontur
