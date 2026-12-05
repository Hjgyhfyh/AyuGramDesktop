#include "ayu/features/kontur/kontur_dialog.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QJsonArray>
#include <QtCore/QTimer>
#include <QtCore/QUuid>
#include <QtGui/QDesktopServices>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QDialog>
#include <QtWidgets/QDialogButtonBox>
#include <QtWidgets/QFormLayout>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QListWidget>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QPlainTextEdit>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QVBoxLayout>

namespace Ayu::Kontur {
namespace {

using Qt::StringLiterals::operator""_s;

constexpr auto kReviewBudget = 0.002;
constexpr auto kPollInterval = 1100;
constexpr auto kPollLimit = 420000;

QString Money(double amount) {
	return u"$"_s + QString::number(amount, 'f', 6);
}

QString ReportedCost(const QJsonObject &data, const QString &field) {
	if (data[field].isDouble()) {
		return u" · списано "_s + Money(data[field].toDouble());
	}
	if (data[u"estimatedUsd"_s].isDouble()) {
		return u" · по тарифу ≈ "_s + Money(data[u"estimatedUsd"_s].toDouble());
	}
	return {};
}

QString Category(const QString &value) {
	if (value == u"fact") {
		return u"Утверждение можно проверить"_s;
	} else if (value == u"logic") {
		return u"Есть что оспорить в логике"_s;
	}
	return u"Можно запросить подтверждение"_s;
}

QString Preview(const QString &text) {
	return text.size() > 260 ? (text.left(257) + u"…"_s) : text;
}

QString RunStatus(const QJsonObject &data) {
	const auto stage = data[u"stage"_s].toString();
	if (stage == u"candidates") {
		return u"Прогонов готово %1 из %2"_s
			.arg(data[u"finished"_s].toInt())
			.arg(data[u"total"_s].toInt());
	} else if (stage == u"judge" || stage == u"checking_judge") {
		return u"JEV проверяет аргументы…"_s;
	}
	const auto progress = data[u"progress"_s].toArray();
	const auto model = progress.isEmpty() ? QJsonObject() : progress.last().toObject();
	const auto phase = model[u"phase"_s].toString();
	if (phase == u"reasoning" || phase == u"writing") {
		return model[u"model"_s].toString() + (phase == u"reasoning" ? u" рассуждает…"_s : u" пишет ответ…"_s);
	}
	return u"Ждём ответ модели…"_s;
}

class Dialog final : public QDialog {
public:
	Dialog(
		QWidget *parent,
		Settings settings,
		QStringList messages,
		QString position,
		Actions actions);

private:
	void reset(QString status);
	QLabel *label(const QString &text);
	QPushButton *button(const QString &text, std::function<void()> action);
	QLineEdit *field(const QString &value, const QString &hint);
	void busy(bool running, const QString &status = {});
	bool handleResult(const Result &result);
	void connectPage(const QString &message = {});
	void load(Settings settings);
	void reviewPage();
	void reviewStart(QJsonObject request);
	void reviewResult(const QJsonObject &result);
	void draftPage();
	void chooseModels(QPushButton *summary, QComboBox *editor);
	void syncModels(QPushButton *summary, QComboBox *editor);
	void quoteDraft(QListWidget *chosen, QPlainTextEdit *position, QComboBox *editor,
		QLineEdit *budget, QCheckBox *deep);
	void draftStart(QJsonObject request);
	void draftResult(const QJsonObject &result);
	void poll(bool review, const QUuid &id, bool resume);
	void localEdit(QPlainTextEdit *draft);

	Api _api;
	Settings _settings;
	QStringList _messages;
	QString _position;
	Actions _actions;
	QJsonArray _models;
	QStringList _selectedModels;
	QJsonObject _review;
	QUuid _reviewId;
	QUuid _draftId;
	QElapsedTimer _elapsed;
	QVBoxLayout *_layout = nullptr;
	QWidget *_page = nullptr;
	QVBoxLayout *_content = nullptr;
	QLabel *_status = nullptr;
	QPlainTextEdit *_preview = nullptr;

};

Dialog::Dialog(
		QWidget *parent,
		Settings settings,
		QStringList messages,
		QString position,
		Actions actions)
: QDialog(parent)
, _api(this)
, _settings(std::move(settings))
, _messages(std::move(messages))
, _position(std::move(position))
, _actions(std::move(actions)) {
	setAttribute(Qt::WA_DeleteOnClose);
	setWindowTitle(u"Парирование"_s);
	setSizeGripEnabled(true);
	_layout = new QVBoxLayout(this);
	const auto close = new QDialogButtonBox(QDialogButtonBox::Close, this);
	connect(close, &QDialogButtonBox::rejected, this, &QDialog::reject);
	_layout->addWidget(close);
	if (ServerRoot(_settings.server).isEmpty() || !ValidToken(_settings.token)) {
		connectPage();
	} else {
		reset(u"Подключаем Контур…"_s);
		load(_settings);
	}
}

void Dialog::reset(QString status) {
	if (_page) {
		_layout->removeWidget(_page);
		_page->hide();
		_page->deleteLater();
	}
	_preview = nullptr;
	_page = new QWidget(this);
	_content = new QVBoxLayout(_page);
	_layout->insertWidget(0, _page);
	_status = label(status);
	_page->show();
}

QLabel *Dialog::label(const QString &text) {
	auto item = new QLabel(_page);
	item->setTextFormat(Qt::PlainText);
	item->setWordWrap(true);
	item->setText(text);
	_content->addWidget(item);
	return item;
}

QPushButton *Dialog::button(const QString &text, std::function<void()> action) {
	auto item = new QPushButton(text, _page);
	connect(item, &QPushButton::clicked, this, [action = std::move(action)] { action(); });
	_content->addWidget(item);
	return item;
}

QLineEdit *Dialog::field(const QString &value, const QString &hint) {
	auto item = new QLineEdit(value, _page);
	item->setPlaceholderText(hint);
	_content->addWidget(item);
	return item;
}

void Dialog::busy(bool running, const QString &status) {
	_page->setEnabled(!running);
	if (!status.isEmpty()) {
		_status->setText(status);
	}
}

bool Dialog::handleResult(const Result &result) {
	busy(false);
	if (result.error.isEmpty()) {
		return true;
	}
	if (result.status == 401 && result.error.contains(u"Токен парирования")) {
		_settings.token.clear();
		_actions.save(_settings);
		connectPage(u"Срок токена истёк. Выпусти новый в «Контуре»."_s);
	} else {
		_status->setText(result.error);
	}
	return false;
}

void Dialog::connectPage(const QString &message) {
	reset(message.isEmpty()
		? u"В «Контуре» открой «Парирование → Подключение устройства» и выпусти токен."_s
		: message);
	const auto server = field(_settings.server, u"HTTPS-адрес «Контура»"_s);
	const auto token = field({}, u"Токен устройства"_s);
	token->setEchoMode(QLineEdit::Password);
	button(u"Открыть Контур"_s, [=, this] {
		const auto base = ServerRoot(server->text());
		if (base.isEmpty()) {
			_status->setText(u"Укажи HTTPS-адрес «Контура»."_s);
		} else {
			QDesktopServices::openUrl(base.resolved(QUrl(u"parry"_s)));
		}
	});
	button(u"Подключить"_s, [=, this] {
		auto settings = _settings;
		settings.server = server->text().trimmed();
		settings.token = token->text().trimmed();
		load(std::move(settings));
	});
}

void Dialog::load(Settings settings) {
	busy(true, u"Загружаем модели…"_s);
	_api.get(settings, u"models"_s, [=, this](Result result) {
		if (!handleResult(result)) {
			if (_content->count() == 1) connectPage(result.error);
			return;
		}
		_settings = settings;
		_actions.save(_settings);
		_models = result.data[u"models"_s].toArray();
		const auto preferred = result.data[u"limits"_s].toObject()[u"defaultModel"_s].toString();
		_selectedModels.clear();
		for (const auto &item : _models) {
			if (item.toObject()[u"id"_s].toString() == preferred) {
				_selectedModels.push_back(preferred);
				break;
			}
		}
		if (_selectedModels.isEmpty() && !_models.isEmpty()) {
			_selectedModels.push_back(_models.first().toObject()[u"id"_s].toString());
		}
		reviewPage();
	});
}

void Dialog::reviewPage() {
	reset(u"JEV проверит только выбранные сообщения."_s);
	const auto list = new QListWidget(_page);
	for (const auto &message : _messages) {
		list->addItem(Preview(message));
	}
	_content->addWidget(list);
	auto messages = QJsonArray();
	for (const auto &text : _messages) {
		messages.append(text);
	}
	const auto request = QJsonObject{
		{ u"messages"_s, messages },
		{ u"budgetUsd"_s, kReviewBudget },
	};
	button(u"Подключение"_s, [=, this] { connectPage(); });
	busy(true, u"Считаем цену проверки…"_s);
	_api.post(_settings, u"review/quote"_s, request, [=, this](Result result) {
		if (!handleResult(result)) return;
		const auto reserve = result.data[u"upperUsd"_s].toDouble();
		_status->setText(u"Проверка JEV · резерв "_s + Money(reserve));
		button(u"Проверить с JEV"_s, [=, this] { reviewStart(request); })->setEnabled(reserve <= kReviewBudget);
	});
}

void Dialog::reviewStart(QJsonObject request) {
	if (_reviewId.isNull()) _reviewId = QUuid::createUuid();
	_elapsed.invalidate();
	const auto id = _reviewId;
	request.insert(u"id"_s, id.toString(QUuid::WithoutBraces));
	busy(true, u"JEV проверяет сообщения…"_s);
	_api.post(_settings, u"reviews"_s, request, [=, this](Result result) {
		if (result.status == 0 && !result.error.isEmpty()) {
			poll(true, id, true);
			return;
		}
		if (!handleResult(result)) return;
		if (result.data[u"stage"_s].toString() == u"checking") poll(true, id, false);
		else reviewResult(result.data);
	});
}

void Dialog::reviewResult(const QJsonObject &result) {
	if (result[u"stage"_s].toString() == u"error") {
		reset(result[u"note"_s].toString());
		button(u"К выбранным сообщениям"_s, [=, this] {
			_reviewId = {};
			reviewPage();
		});
		return;
	}
	_review = result;
	if (_review[u"category"_s].toString() == u"none") {
		reset(u"Нечего оспаривать. JEV не нашёл конкретного спорного тезиса."_s
			+ ReportedCost(result, u"costUsd"_s));
		return;
	}
	auto indices = QList<int>();
	for (const auto &match : result[u"matches"_s].toArray()) {
		const auto index = match.toObject()[u"index"_s].toInt(-1);
		if (index >= 0 && index < _messages.size() && !indices.contains(index)) {
			indices.push_back(index);
		}
	}
	if (!indices.isEmpty()) _actions.highlight(indices);
	draftPage();
}

void Dialog::draftPage() {
	reset(u"Выбери реплики для ответа."_s + ReportedCost(_review, u"costUsd"_s));
	const auto chosen = new QListWidget(_page);
	for (const auto &entry : _review[u"matches"_s].toArray()) {
		const auto match = entry.toObject();
		const auto index = match[u"index"_s].toInt(-1);
		if (index < 0 || index >= _messages.size()) continue;
		auto item = new QListWidgetItem(
			Category(match[u"category"_s].toString()) + u" · "_s + Preview(_messages[index]),
			chosen);
		item->setData(Qt::UserRole, index);
		item->setCheckState(Qt::Checked);
	}
	_content->addWidget(chosen);
	const auto position = new QPlainTextEdit(_position, _page);
	position->setPlaceholderText(u"Что защищаю"_s);
	_content->addWidget(position);
	const auto editor = new QComboBox(_page);
	const auto summary = button(u"Выбрать модели"_s, [] {});
	connect(summary, &QPushButton::clicked, this, [=, this] { chooseModels(summary, editor); });
	const auto form = new QFormLayout();
	form->addRow(u"Редактор ответа"_s, editor);
	const auto budget = new QLineEdit(u"0.005"_s, _page);
	form->addRow(u"Бюджет, USD"_s, budget);
	_content->addLayout(form);
	const auto deep = new QCheckBox(u"Три прогона на модель в панели"_s, _page);
	_content->addWidget(deep);
	syncModels(summary, editor);
	button(u"Оценить ответ"_s, [=, this] { quoteDraft(chosen, position, editor, budget, deep); });
}

void Dialog::chooseModels(QPushButton *summary, QComboBox *editor) {
	const auto picker = new QDialog(this);
	picker->setAttribute(Qt::WA_DeleteOnClose);
	picker->setWindowTitle(u"Выбери от одной до пяти моделей"_s);
	auto layout = new QVBoxLayout(picker);
	const auto list = new QListWidget(picker);
	layout->addWidget(list);
	for (const auto &entry : _models) {
		const auto model = entry.toObject();
		const auto rates = model[u"rates"_s].toObject();
		auto item = new QListWidgetItem(model[u"name"_s].toString() + u" · "_s
			+ Money(rates[u"prompt"_s].toDouble() * 1e6) + u" / "_s
			+ Money(rates[u"completion"_s].toDouble() * 1e6), list);
		const auto id = model[u"id"_s].toString();
		item->setData(Qt::UserRole, id);
		item->setCheckState(_selectedModels.contains(id) ? Qt::Checked : Qt::Unchecked);
	}
	auto hint = new QLabel(u"Вход / выход за 1 млн токенов"_s, picker);
	layout->addWidget(hint);
	auto buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, picker);
	layout->addWidget(buttons);
	connect(buttons, &QDialogButtonBox::rejected, picker, &QDialog::reject);
	connect(buttons, &QDialogButtonBox::accepted, picker, [=, this] {
		auto ids = QStringList();
		for (auto i = 0; i != list->count(); ++i) {
			if (const auto item = list->item(i); item->checkState() == Qt::Checked) {
				ids.push_back(item->data(Qt::UserRole).toString());
			}
		}
		if (ids.isEmpty() || ids.size() > 5) {
			hint->setText(u"Выбери от одной до пяти моделей."_s);
			return;
		}
		_selectedModels = ids;
		syncModels(summary, editor);
		picker->accept();
	});
	picker->open();
}

void Dialog::syncModels(QPushButton *summary, QComboBox *editor) {
	const auto previousEditor = editor->currentData();
	editor->clear();
	for (const auto &entry : _models) {
		const auto model = entry.toObject();
		const auto id = model[u"id"_s].toString();
		if (_selectedModels.contains(id)) editor->addItem(model[u"name"_s].toString(), id);
	}
	const auto previousIndex = editor->findData(previousEditor);
	if (previousIndex >= 0) editor->setCurrentIndex(previousIndex);
	summary->setText(_selectedModels.size() == 1
		? editor->currentText() + u" · выбрать модель"_s
		: u"Моделей: %1 · изменить"_s.arg(_selectedModels.size()));
}

void Dialog::quoteDraft(
		QListWidget *chosen,
		QPlainTextEdit *position,
		QComboBox *editor,
		QLineEdit *budget,
		QCheckBox *deep) {
	auto objections = QStringList();
	for (auto i = 0; i != chosen->count(); ++i) {
		if (const auto item = chosen->item(i); item->checkState() == Qt::Checked) {
			objections.push_back(_messages[item->data(Qt::UserRole).toInt()]);
		}
	}
	_position = position->toPlainText().trimmed();
	auto valid = false;
	const auto amount = budget->text().trimmed().replace(u',', u'.').toDouble(&valid);
	if (_position.isEmpty() || objections.isEmpty() || !valid || amount <= 0. || _selectedModels.isEmpty()) {
		_status->setText(u"Укажи позицию, выбери реплики, модель и бюджет."_s);
		return;
	}
	auto request = QJsonObject{
		{ u"position"_s, _position },
		{ u"objection"_s, objections.join(u"\n\n"_s) },
		{ u"mode"_s, u"economy"_s },
		{ u"model"_s, editor->currentData().toString() },
		{ u"budgetUsd"_s, amount },
	};
	if (_selectedModels.size() > 1) {
		request[u"mode"_s] = u"panel"_s;
		request[u"panelModels"_s] = QJsonArray::fromStringList(_selectedModels);
		request[u"passes"_s] = deep->isChecked() ? 3 : 2;
	}
	busy(true, u"Считаем цену ответа…"_s);
	_api.post(_settings, u"quote"_s, request, [=, this](Result result) {
		if (!handleResult(result)) return;
		const auto reserve = result.data[u"upperUsd"_s].toDouble();
		if (reserve > amount) {
			_status->setText(u"Резерв "_s + Money(reserve) + u" выше бюджета."_s);
			return;
		}
		const auto price = u"Прогноз %1 · резерв %2 · вызовов %3"_s
			.arg(Money(result.data[u"estimatedUsd"_s].toDouble()), Money(reserve))
			.arg(result.data[u"paidCalls"_s].toInt());
		const auto confirm = new QMessageBox(
			QMessageBox::Question,
			u"Собрать ответ"_s,
			price,
			QMessageBox::Yes | QMessageBox::No,
			this);
		confirm->setAttribute(Qt::WA_DeleteOnClose);
		confirm->setDefaultButton(QMessageBox::No);
		connect(confirm, &QMessageBox::buttonClicked, this, [=, this](QAbstractButton *clicked) {
			if (confirm->standardButton(clicked) == QMessageBox::Yes) draftStart(request);
		});
		confirm->open();
	});
}

void Dialog::draftStart(QJsonObject request) {
	reset(u"Начинаем подготовку ответа…"_s);
	_preview = new QPlainTextEdit(_page);
	_preview->setReadOnly(true);
	_content->addWidget(_preview);
	_elapsed.invalidate();
	_draftId = QUuid::createUuid();
	request.insert(u"id"_s, _draftId.toString(QUuid::WithoutBraces));
	busy(true);
	_api.post(_settings, u"runs"_s, request, [=, this](Result result) {
		if (result.status == 0 && !result.error.isEmpty()) {
			poll(false, _draftId, true);
			return;
		}
		if (!handleResult(result)) {
			if (result.status != 401) button(u"Вернуться к репликам"_s, [=, this] { draftPage(); });
			return;
		}
		const auto stage = result.data[u"stage"_s].toString();
		if (stage == u"done" || stage == u"error") draftResult(result.data);
		else poll(false, _draftId, false);
	});
}

void Dialog::poll(bool review, const QUuid &id, bool resume) {
	if (resume || !_elapsed.isValid()) _elapsed.restart();
	const auto path = (review ? u"reviews/"_s : u"runs/"_s) + id.toString(QUuid::WithoutBraces);
	busy(true);
	_api.get(_settings, path, [=, this](Result result) {
		if (!handleResult(result)) {
			if (result.status == 0) button(u"Проверить состояние"_s, [=, this] { poll(review, id, true); });
			_elapsed.invalidate();
			return;
		}
		const auto stage = result.data[u"stage"_s].toString();
		if (stage == u"done" || stage == u"error") {
			_elapsed.invalidate();
			if (review) reviewResult(result.data);
			else draftResult(result.data);
			return;
		}
		if (!review && _preview) {
			_preview->setPlainText(result.data[u"preview"_s].toString());
			_status->setText(RunStatus(result.data));
		}
		if (_elapsed.elapsed() >= kPollLimit) {
			_elapsed.invalidate();
			button(u"Проверить состояние"_s, [=, this] { poll(review, id, true); });
			return;
		}
		busy(true);
		QTimer::singleShot(kPollInterval, this, [=, this] { poll(review, id, false); });
	});
}

void Dialog::draftResult(const QJsonObject &result) {
	const auto draft = result[u"draft"_s].toString();
	const auto note = result[u"note"_s].toString(draft.isEmpty() ? u"Черновик не получен."_s : u"Черновик ответа"_s);
	reset(note + ReportedCost(result[u"cost"_s].toObject(), u"confirmedUsd"_s));
	if (draft.isEmpty()) {
		button(u"Вернуться к репликам"_s, [=, this] { draftPage(); });
		return;
	}
	const auto text = new QPlainTextEdit(draft, _page);
	_content->addWidget(text);
	button(u"Правка локальной моделью"_s, [=, this] { localEdit(text); });
	button(u"Вставить в чат"_s, [=, this] {
		const auto edited = text->toPlainText().trimmed();
		if (edited.isEmpty()) return;
		if (_actions.insert(edited)) {
			QDialog::accept();
		} else {
			_status->setText(u"Чат или исходный черновик изменился. Текст ответа сохранён здесь."_s);
		}
	});
}

void Dialog::localEdit(QPlainTextEdit *draft) {
	const auto settings = new QDialog(this);
	settings->setAttribute(Qt::WA_DeleteOnClose);
	settings->setWindowTitle(u"Локальная правка"_s);
	const auto form = new QFormLayout(settings);
	const auto endpoint = new QLineEdit(_settings.localServer, settings);
	endpoint->setPlaceholderText(u"http://127.0.0.1:11434/v1"_s);
	const auto model = new QLineEdit(_settings.localModel, settings);
	form->addRow(u"Адрес модели"_s, endpoint);
	form->addRow(u"ID модели"_s, model);
	const auto hint = new QLabel(settings);
	hint->setWordWrap(true);
	form->addRow(hint);
	const auto buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, settings);
	form->addRow(buttons);
	connect(buttons, &QDialogButtonBox::rejected, settings, &QDialog::reject);
	connect(buttons, &QDialogButtonBox::accepted, settings, [=, this] {
		if (LocalRoot(endpoint->text()).isEmpty() || model->text().trimmed().isEmpty()) {
			hint->setText(u"Укажи локальный адрес и ID модели."_s);
			return;
		}
		_settings.localServer = endpoint->text().trimmed();
		_settings.localModel = model->text().trimmed();
		_actions.save(_settings);
		settings->accept();
		busy(true, u"Локальная модель правит текст…"_s);
		_api.editLocal(_settings, draft->toPlainText(), [=, this](Result result) {
			if (!handleResult(result)) return;
			const auto variant = result.data[u"draft"_s].toString();
			const auto preview = new QDialog(this);
			preview->setAttribute(Qt::WA_DeleteOnClose);
			preview->setWindowTitle(u"Локальная версия"_s);
			const auto layout = new QVBoxLayout(preview);
			const auto text = new QPlainTextEdit(variant, preview);
			text->setReadOnly(true);
			layout->addWidget(text);
			const auto buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, preview);
			buttons->button(QDialogButtonBox::Ok)->setText(u"Использовать"_s);
			layout->addWidget(buttons);
			connect(buttons, &QDialogButtonBox::accepted, preview, [=] {
				draft->setPlainText(variant);
				preview->accept();
			});
			connect(buttons, &QDialogButtonBox::rejected, preview, &QDialog::reject);
			preview->open();
		});
	});
	settings->open();
}

} // namespace

void ShowDialog(
		QWidget *parent,
		Settings settings,
		QStringList messages,
		QString position,
		Actions actions) {
	(new Dialog(parent, std::move(settings), std::move(messages), std::move(position), std::move(actions)))->open();
}

} // namespace Ayu::Kontur
