#pragma once

#include "ayu/features/kontur/kontur_api.h"

#include <QtCore/QList>
#include <QtCore/QStringList>

class QWidget;

namespace Ayu::Kontur {

struct Actions {
	std::function<void(const Settings &)> save;
	std::function<void(const QList<int> &)> highlight;
	std::function<bool(const QString &)> insert;
};

void ShowDialog(
	QWidget *parent,
	Settings settings,
	QStringList messages,
	QString position,
	Actions actions);

} // namespace Ayu::Kontur
