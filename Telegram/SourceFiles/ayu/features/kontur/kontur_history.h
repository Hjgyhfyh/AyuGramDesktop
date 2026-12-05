#pragma once

#include "data/data_types.h"

#include <functional>

class QWidget;

namespace Window {
class SessionController;
} // namespace Window

namespace Ayu::Kontur {

void ShowForMessages(
	QWidget *parent,
	Window::SessionController &controller,
	const MessageIdsList &ids,
	QString position,
	std::function<void(const MessageIdsList &)> highlight,
	std::function<bool(const QString &)> insert);

} // namespace Ayu::Kontur
