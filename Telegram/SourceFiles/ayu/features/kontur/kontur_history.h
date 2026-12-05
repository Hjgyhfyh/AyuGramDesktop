#pragma once

#include "data/data_types.h"

#include <functional>

class QWidget;

namespace Main {
class Session;
} // namespace Main

namespace Ayu::Kontur {

void ShowForMessages(
	QWidget *parent,
	Main::Session &session,
	const MessageIdsList &ids,
	QString position,
	std::function<void(const MessageIdsList &)> highlight,
	std::function<bool(const QString &)> insert);

} // namespace Ayu::Kontur
