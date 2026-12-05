#include "ayu/features/kontur/kontur_dialog.h"

#include "lang/lang_keys.h"
#include "styles/style_layers.h"
#include "styles/style_widgets.h"
#include "ui/layers/generic_box.h"
#include "ui/layers/show.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/fields/password_input.h"
#include "ui/widgets/labels.h"
#include "ui/widgets/popup_menu.h"
#include "ui/wrap/slide_wrap.h"

#include <QtCore/QElapsedTimer>
#include <QtCore/QJsonArray>
#include <QtCore/QPointer>
#include <QtCore/QTimer>
#include <QtCore/QUuid>
#include <QtGui/QDesktopServices>

#include <cmath>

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
	const auto line = text.simplified();
	return line.size() > 160 ? (line.left(157) + u"…"_s) : line;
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

class ParryBox final : public QObject {
public:
	ParryBox(
		not_null<Ui::GenericBox*> box,
		std::shared_ptr<Ui::Show> show,
		Settings settings,
		QStringList messages,
		QString position,
		Actions actions);

private:
	void reset(const QString &status);
	void resetButtons();
	Ui::FlatLabel *label(const QString &text);
	Ui::InputField *field(const QString &value, const QString &hint, bool multiline = false);
	Ui::RoundButton *rowButton(const QString &text, Fn<void()> action);
	void primary(const QString &text, Fn<void()> action);
	void busy(bool running, const QString &status = {});
	bool handleResult(const Result &result);

	void connectPage(const QString &message = {});
	void load(Settings settings);
	void reviewPage();
	void reviewStart(double budget);
	void reviewResult(const QJsonObject &result);
	void draftPage();
	void chooseModels();
	void chooseEditor(Ui::RoundButton *anchor);
	void syncModels();
	void quoteDraft();
	void draftStart(QJsonObject request);
	void draftResult(const QJsonObject &result);
	void poll(bool review, const QUuid &id, bool resume);
	void localEdit(Ui::InputField *draft);
	void previewEdit(Ui::InputField *draft, const QString &variant);

	const not_null<Ui::GenericBox*> _box;
	const std::shared_ptr<Ui::Show> _show;
	Api _api;
	Settings _settings;
	QStringList _messages;
	QString _position;
	Actions _actions;
	QJsonArray _models;
	QStringList _selectedModels;
	QString _editorModel;
	QJsonObject _review;
	double _reviewReserve = 0.;
	double _reviewBudget = kReviewBudget;
	double _draftBudget = 0.005;
	double _maxBudget = 0.50;
	int _serverMaxMessages = 16;
	int _serverReviewBytes = 12000;
	int _inputBytes = 8000;
	bool _deep = false;
	QUuid _reviewId;
	QUuid _draftId;
	QElapsedTimer _elapsed;
	Ui::VerticalLayout *_page = nullptr;
	Ui::FlatLabel *_status = nullptr;
	Ui::FlatLabel *_preview = nullptr;
	QPointer<Ui::RoundButton> _primary;
	Ui::RoundButton *_modelsButton = nullptr;
	Ui::SlideWrap<Ui::RoundButton> *_editorRow = nullptr;
	Ui::InputField *_positionField = nullptr;
	Ui::InputField *_budgetField = nullptr;
	Ui::SlideWrap<Ui::Checkbox> *_passesRow = nullptr;
	std::vector<std::pair<int, Ui::Checkbox*>> _objections;
	base::unique_qptr<Ui::PopupMenu> _editorMenu;

};

ParryBox::ParryBox(
		not_null<Ui::GenericBox*> box,
		std::shared_ptr<Ui::Show> show,
		Settings settings,
		QStringList messages,
		QString position,
		Actions actions)
: QObject(box)
, _box(box)
, _show(std::move(show))
, _api(this)
, _settings(std::move(settings))
, _messages(std::move(messages))
, _position(std::move(position))
, _actions(std::move(actions)) {
	_box->setWidth(st::boxWideWidth);
	_box->setMaxHeight(st::boxMaxListHeight);
	_box->setTitle(rpl::single(u"Парирование"_s));
	_box->setCloseByOutsideClick(false);
	if (ServerRoot(_settings.server).isEmpty() || !ValidToken(_settings.token)) {
		connectPage();
	} else {
		reset(u"Подключаем Контур…"_s);
		load(_settings);
	}
}

void ParryBox::reset(const QString &status) {
	_editorMenu = nullptr;
	resetButtons();
	_box->showLoading(false);
	_box->verticalLayout()->clear();
	_page = _box->addRow(object_ptr<Ui::VerticalLayout>(_box), style::margins());
	_status = label(status);
	_preview = nullptr;
	_modelsButton = nullptr;
	_editorRow = nullptr;
	_positionField = nullptr;
	_budgetField = nullptr;
	_passesRow = nullptr;
	_objections.clear();
}

void ParryBox::resetButtons() {
	_box->clearButtons();
	_box->addTopButton(st::boxTitleClose, [box = _box] { box->closeBox(); });
}

Ui::FlatLabel *ParryBox::label(const QString &text) {
	return _page->add(object_ptr<Ui::FlatLabel>(_page, text), st::boxRowPadding);
}

Ui::InputField *ParryBox::field(
		const QString &value,
		const QString &hint,
		bool multiline) {
	const auto result = _page->add(object_ptr<Ui::InputField>(
		_page,
		st::defaultInputField,
		multiline ? Ui::InputField::Mode::MultiLine : Ui::InputField::Mode::SingleLine,
		rpl::single(hint),
		value), st::boxRowPadding);
	if (multiline) {
		result->setMaxHeight(st::boxMaxListHeight / 2);
	}
	return result;
}

Ui::RoundButton *ParryBox::rowButton(const QString &text, Fn<void()> action) {
	const auto button = _page->add(object_ptr<Ui::RoundButton>(
		_page,
		rpl::single(text),
		st::defaultBoxButton), st::boxRowPadding);
	button->setClickedCallback(std::move(action));
	return button;
}

void ParryBox::primary(const QString &text, Fn<void()> action) {
	resetButtons();
	_primary = _box->addButton(rpl::single(text), [this, action = std::move(action)] {
		QTimer::singleShot(0, this, [action] { action(); });
	});
}

void ParryBox::busy(bool running, const QString &status) {
	_page->setEnabled(!running);
	if (_primary) _primary->setEnabled(!running);
	_box->showLoading(running);
	if (!status.isEmpty()) _status->setText(status);
}

bool ParryBox::handleResult(const Result &result) {
	busy(false);
	if (result.error.isEmpty()) return true;
	if (result.status == 401 && result.error.contains(u"Токен парирования")) {
		_settings.token.clear();
		_actions.save(_settings);
		connectPage(u"Срок токена истёк. Выпусти новый в «Контуре»."_s);
	} else {
		_status->setText(result.error);
	}
	return false;
}

void ParryBox::connectPage(const QString &message) {
	reset(message.isEmpty()
		? u"В «Контуре» открой «Парирование → Подключение устройства» и выпусти токен."_s
		: message);
	const auto server = field(_settings.server, u"HTTPS-адрес «Контура»"_s);
	const auto &fieldStyle = st::defaultInputField;
	const auto tokenRow = _page->add(object_ptr<Ui::RpWidget>(_page), st::boxRowPadding);
	tokenRow->resize(tokenRow->width(), fieldStyle.heightMin);
	const auto token = Ui::CreateChild<Ui::PasswordInput>(
		tokenRow,
		fieldStyle,
		rpl::single(u"Токен устройства"_s));
	tokenRow->sizeValue() | rpl::on_next([=](QSize size) {
		token->resize(size.width(), token->height());
	}, tokenRow->lifetime());
	_box->addLeftButton(rpl::single(u"Открыть Контур"_s), [=, this] {
		const auto base = ServerRoot(server->getLastText());
		if (base.isEmpty()) {
			server->showError();
			_status->setText(u"Укажи HTTPS-адрес «Контура»."_s);
		} else {
			QDesktopServices::openUrl(base.resolved(QUrl(u"parry"_s)));
		}
	});
	_primary = _box->addButton(rpl::single(u"Подключить"_s), [=, this] {
		auto settings = _settings;
		settings.server = server->getLastText().trimmed();
		settings.token = token->text().trimmed();
		load(std::move(settings));
	});
}

void ParryBox::load(Settings settings) {
	busy(true, u"Загружаем модели…"_s);
	_api.get(settings, u"models"_s, [=, this](Result result) {
		if (!handleResult(result)) {
			if (_page->count() == 1) connectPage(result.error);
			return;
		}
		_settings = settings;
		_actions.save(_settings);
		_models = result.data[u"models"_s].toArray();
		const auto limits = result.data[u"limits"_s].toObject();
		_serverMaxMessages = limits[u"maxReviewMessages"_s].toInt(_serverMaxMessages);
		_serverReviewBytes = limits[u"reviewBytes"_s].toInt(_serverReviewBytes);
		_inputBytes = limits[u"inputBytes"_s].toInt(_inputBytes);
		_maxBudget = limits[u"maxBudgetUsd"_s].toDouble(_maxBudget);
		const auto preferred = limits[u"defaultModel"_s].toString();
		_selectedModels.clear();
		for (const auto &entry : _models) {
			if (entry.toObject()[u"id"_s].toString() == preferred) {
				_selectedModels.push_back(preferred);
				break;
			}
		}
		if (_selectedModels.isEmpty() && !_models.isEmpty()) {
			_selectedModels.push_back(_models.first().toObject()[u"id"_s].toString());
		}
		_editorModel = _selectedModels.isEmpty() ? QString() : _selectedModels.front();
		reviewPage();
	});
}

void ParryBox::reviewPage() {
	reset(u"Сообщений для проверки: %1."_s.arg(_messages.size()));
	if (_messages.size() > _serverMaxMessages
		|| _messages.join(QString()).toUtf8().size() > _serverReviewBytes) {
		_status->setText(u"Сервер принимает до %1 сообщений, всего до %2 КБ."_s
			.arg(_serverMaxMessages)
			.arg(_serverReviewBytes / 1000));
		return;
	}
	const auto budget = field(QString::number(_reviewBudget), u"Бюджет проверки, USD"_s);
	rowButton(u"Подключение"_s, [=, this] {
		QTimer::singleShot(0, this, [=, this] { connectPage(); });
	});
	for (auto index = 0; index < qMin<qsizetype>(_messages.size(), 4); ++index) {
		label(Preview(_messages[index]));
	}
	if (_messages.size() > 4) {
		label(u"Ещё сообщений: %1."_s.arg(_messages.size() - 4));
	}
	const auto messages = QJsonArray::fromStringList(_messages);
	busy(true, u"Считаем цену проверки…"_s);
	_api.post(_settings, u"review/quote"_s, {
		{ u"messages"_s, messages },
		{ u"budgetUsd"_s, _reviewBudget },
	}, [=, this](Result result) {
		if (!handleResult(result)) return;
		_reviewReserve = result.data[u"upperUsd"_s].toDouble();
		_status->setText(u"Сообщений: %1 · запросов JEV: %2 · резерв %3"_s
			.arg(_messages.size())
			.arg(result.data[u"paidCalls"_s].toInt())
			.arg(Money(_reviewReserve)));
		primary(u"Проверить с JEV"_s, [=, this] {
			auto valid = false;
			const auto money = budget->getLastText().trimmed().replace(u',', u'.').toDouble(&valid);
			if (!valid || !std::isfinite(money) || money <= 0. || money > _maxBudget) {
				budget->showError();
				_status->setText(u"Укажи бюджет до %1."_s.arg(Money(_maxBudget)));
				return;
			}
			if (money < _reviewReserve) {
				budget->showError();
				_status->setText(u"Резерв проверки %1 выше бюджета."_s.arg(Money(_reviewReserve)));
				return;
			}
			reviewStart(money);
		});
	});
}

void ParryBox::reviewStart(double budget) {
	_reviewBudget = budget;
	_reviewId = QUuid::createUuid();
	_elapsed.invalidate();
	const auto id = _reviewId;
	busy(true, u"JEV проверяет сообщения…"_s);
	_api.post(_settings, u"reviews"_s, {
		{ u"messages"_s, QJsonArray::fromStringList(_messages) },
		{ u"budgetUsd"_s, budget },
		{ u"id"_s, id.toString(QUuid::WithoutBraces) },
	}, [=, this](Result result) {
		if (result.status == 0 && !result.error.isEmpty()) {
			poll(true, id, true);
			return;
		}
		if (!handleResult(result)) return;
		if (result.data[u"stage"_s].toString() == u"checking") poll(true, id, false);
		else reviewResult(result.data);
	});
}

void ParryBox::reviewResult(const QJsonObject &result) {
	if (result[u"stage"_s].toString() == u"error") {
		reset(result[u"note"_s].toString(u"Проверка прервалась."_s));
		primary(u"К выбранным сообщениям"_s, [=, this] { reviewPage(); });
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

void ParryBox::draftPage() {
	const auto note = _review[u"note"_s].toString();
	reset(u"JEV отметил реплики. Выбери, на какие ответить."_s
		+ ReportedCost(_review, u"costUsd"_s));
	if (!note.isEmpty()) label(note);
	_positionField = field(_position, u"Что защищаю"_s, true);
	_modelsButton = rowButton(u"Выбрать модели"_s, [=, this] { chooseModels(); });
	_editorRow = _page->add(object_ptr<Ui::SlideWrap<Ui::RoundButton>>(
		_page,
		object_ptr<Ui::RoundButton>(_page, rpl::single(u"Редактор ответа"_s), st::defaultBoxButton),
		st::boxRowPadding));
	const auto editor = _editorRow->entity();
	editor->setClickedCallback([=, this] { chooseEditor(editor); });
	_budgetField = field(QString::number(_draftBudget), u"Бюджет ответа, USD"_s);
	_passesRow = _page->add(object_ptr<Ui::SlideWrap<Ui::Checkbox>>(
		_page,
		object_ptr<Ui::Checkbox>(_page, u"Три прогона на модель"_s, _deep, st::defaultBoxCheckbox),
		st::boxRowPadding));
	auto used = _position.toUtf8().size();
	for (const auto &entry : _review[u"matches"_s].toArray()) {
		const auto match = entry.toObject();
		const auto index = match[u"index"_s].toInt(-1);
		if (index < 0 || index >= _messages.size()) continue;
		const auto addition = _messages[index].toUtf8().size() + 2;
		const auto selected = used + addition <= _inputBytes;
		if (selected) used += addition;
		const auto check = _page->add(object_ptr<Ui::Checkbox>(
			_page,
			Category(match[u"category"_s].toString()) + u" · "_s + Preview(_messages[index]),
			selected,
			st::defaultBoxCheckbox), st::boxRowPadding);
		check->setAllowTextLines(3);
		_objections.emplace_back(index, check);
	}
	syncModels();
	primary(u"Оценить ответ"_s, [=, this] { quoteDraft(); });
}

void ParryBox::chooseModels() {
	struct Picker {
		QStringList ids;
	};
	const auto state = std::make_shared<Picker>();
	state->ids = _selectedModels;
	const auto guard = QPointer<ParryBox>(this);
	_show->showBox(Box<Ui::GenericBox>([=](not_null<Ui::GenericBox*> box) {
		if (!guard) return;
		box->setTitle(rpl::single(u"Модели для ответа"_s));
		box->setWidth(st::boxWideWidth);
		box->setMaxHeight(st::boxMaxListHeight);
		const auto search = box->addRow(object_ptr<Ui::InputField>(
			box, st::defaultInputField, rpl::single(u"Поиск модели"_s)));
		const auto hint = box->addRow(object_ptr<Ui::FlatLabel>(
			box, u"Выбери от одной до пяти моделей · вход / выход за 1 млн токенов"_s));
		const auto list = box->addRow(object_ptr<Ui::VerticalLayout>(box), style::margins());
		const auto render = [=] {
			if (!guard) return;
			list->clear();
			const auto query = search->getLastText().trimmed();
			for (const auto &entry : guard->_models) {
				const auto model = entry.toObject();
				const auto id = model[u"id"_s].toString();
				const auto name = model[u"name"_s].toString();
				if (!query.isEmpty() && !name.contains(query, Qt::CaseInsensitive)
					&& !id.contains(query, Qt::CaseInsensitive)) continue;
				const auto rates = model[u"rates"_s].toObject();
				const auto price = Money(rates[u"prompt"_s].toDouble() * 1e6)
					+ u" / "_s + Money(rates[u"completion"_s].toDouble() * 1e6);
				const auto check = list->add(object_ptr<Ui::Checkbox>(
					list, name + u" · "_s + price, state->ids.contains(id), st::defaultBoxCheckbox),
					st::boxRowPadding);
				check->setAllowTextLines(2);
				check->checkedChanges() | rpl::on_next([=](bool enabled) {
					if (!enabled) {
						state->ids.removeAll(id);
					} else if (state->ids.size() < 5) {
						state->ids.push_back(id);
					} else {
						check->setChecked(false, Ui::Checkbox::NotifyAboutChange::DontNotify);
						hint->setText(u"Можно выбрать до пяти моделей."_s);
					}
				}, check->lifetime());
			}
			if (!list->count()) {
				list->add(object_ptr<Ui::FlatLabel>(list, u"Модели не найдены."_s), st::boxRowPadding);
			}
		};
		search->changes() | rpl::on_next(render, search->lifetime());
		box->setFocusCallback([=] { search->setFocusFast(); });
		box->addButton(rpl::single(u"Выбрать"_s), [=] {
			if (state->ids.isEmpty()) {
				hint->setText(u"Выбери хотя бы одну модель."_s);
				return;
			}
			if (guard) {
				guard->_selectedModels = state->ids;
				guard->syncModels();
			}
			box->closeBox();
		});
		box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
		render();
	}));
}

void ParryBox::chooseEditor(Ui::RoundButton *anchor) {
	_editorMenu = base::make_unique_q<Ui::PopupMenu>(_box, st::defaultPopupMenu);
	for (const auto &entry : _models) {
		const auto model = entry.toObject();
		const auto id = model[u"id"_s].toString();
		if (_selectedModels.contains(id)) {
			_editorMenu->addAction(model[u"name"_s].toString(), [=, this] {
				_editorModel = id;
				syncModels();
			});
		}
	}
	_editorMenu->popup(anchor->mapToGlobal(QPoint(0, anchor->height())));
}

void ParryBox::syncModels() {
	if (!_selectedModels.contains(_editorModel)) {
		_editorModel = _selectedModels.isEmpty() ? QString() : _selectedModels.front();
	}
	auto name = QString();
	for (const auto &entry : _models) {
		const auto model = entry.toObject();
		if (model[u"id"_s].toString() == _editorModel) {
			name = model[u"name"_s].toString();
			break;
		}
	}
	const auto multi = _selectedModels.size() > 1;
	_modelsButton->setText(rpl::single(multi
		? u"Выбрано моделей: %1"_s.arg(_selectedModels.size())
		: (name.isEmpty() ? u"Выбрать модель"_s : name)));
	_editorRow->entity()->setText(rpl::single(u"Редактор: %1"_s.arg(name)));
	_editorRow->toggle(multi, anim::type::instant);
	_passesRow->toggle(multi, anim::type::instant);
}

void ParryBox::quoteDraft() {
	auto objections = QStringList();
	for (const auto &[index, check] : _objections) {
		if (check->checked()) objections.push_back(_messages[index]);
	}
	_position = _positionField->getLastText().trimmed();
	const auto objection = objections.join(u"\n\n"_s);
	auto valid = false;
	const auto amount = _budgetField->getLastText().trimmed().replace(u',', u'.').toDouble(&valid);
	if (_position.isEmpty() || objection.isEmpty() || !valid
		|| !std::isfinite(amount) || amount <= 0. || amount > _maxBudget || _editorModel.isEmpty()) {
		_status->setText(u"Укажи позицию, выбери реплики и модель, проверь бюджет."_s);
		return;
	}
	if (_position.toUtf8().size() + objection.toUtf8().size() > _inputBytes) {
		_status->setText(u"Позиция и реплики вместе должны занимать до %1 КБ. Сними лишние отметки."_s
			.arg(_inputBytes / 1000));
		return;
	}
	_draftBudget = amount;
	_deep = _passesRow->entity()->checked();
	auto request = QJsonObject{
		{ u"position"_s, _position },
		{ u"objection"_s, objection },
		{ u"mode"_s, u"economy"_s },
		{ u"model"_s, _editorModel },
		{ u"budgetUsd"_s, amount },
	};
	if (_selectedModels.size() > 1) {
		request[u"mode"_s] = u"panel"_s;
		request[u"panelModels"_s] = QJsonArray::fromStringList(_selectedModels);
		request[u"passes"_s] = _deep ? 3 : 2;
	}
	busy(true, u"Считаем цену ответа…"_s);
	_api.post(_settings, u"quote"_s, request, [=, this](Result result) {
		if (!handleResult(result)) return;
		const auto reserve = result.data[u"upperUsd"_s].toDouble();
		if (reserve > amount) {
			_status->setText(u"Резерв %1 выше бюджета."_s.arg(Money(reserve)));
			return;
		}
		const auto price = u"Прогноз %1 · резерв %2 · запросов %3"_s
			.arg(Money(result.data[u"estimatedUsd"_s].toDouble()), Money(reserve))
			.arg(result.data[u"paidCalls"_s].toInt());
		const auto guard = QPointer<ParryBox>(this);
		_show->showBox(Box<Ui::GenericBox>([=](not_null<Ui::GenericBox*> box) {
			box->setTitle(rpl::single(u"Собрать ответ"_s));
			box->addRow(object_ptr<Ui::FlatLabel>(box, price));
			box->addButton(rpl::single(u"Запустить"_s), [=] {
				box->closeBox();
				if (guard) guard->draftStart(request);
			});
			box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
		}));
	});
}

void ParryBox::draftStart(QJsonObject request) {
	reset(u"Начинаем подготовку ответа…"_s);
	_preview = label(QString());
	_preview->setSelectable(true);
	_elapsed.invalidate();
	_draftId = QUuid::createUuid();
	const auto id = _draftId;
	request.insert(u"id"_s, id.toString(QUuid::WithoutBraces));
	busy(true);
	_api.post(_settings, u"runs"_s, request, [=, this](Result result) {
		if (result.status == 0 && !result.error.isEmpty()) {
			poll(false, id, true);
			return;
		}
		if (!handleResult(result)) {
			if (result.status != 401) primary(u"К репликам"_s, [=, this] { draftPage(); });
			return;
		}
		const auto stage = result.data[u"stage"_s].toString();
		if (stage == u"done" || stage == u"error") draftResult(result.data);
		else poll(false, id, false);
	});
}

void ParryBox::poll(bool review, const QUuid &id, bool resume) {
	if (resume || !_elapsed.isValid()) _elapsed.restart();
	const auto path = (review ? u"reviews/"_s : u"runs/"_s) + id.toString(QUuid::WithoutBraces);
	busy(true);
	_api.get(_settings, path, [=, this](Result result) {
		if (!handleResult(result)) {
			if (result.status == 0) {
				primary(u"Проверить состояние"_s, [=, this] { poll(review, id, true); });
			} else if (result.status != 401) {
				primary(u"Вернуться"_s, [=, this] { if (review) reviewPage(); else draftPage(); });
			}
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
		if (review && result.data[u"total"_s].toInt() > 0) {
			_status->setText(u"JEV · обработано %1 из %2"_s
				.arg(result.data[u"finished"_s].toInt())
				.arg(result.data[u"total"_s].toInt()));
		} else if (!review && _preview) {
			_preview->setText(result.data[u"preview"_s].toString());
			_status->setText(RunStatus(result.data));
		}
		if (_elapsed.elapsed() >= kPollLimit) {
			_elapsed.invalidate();
			primary(u"Проверить состояние"_s, [=, this] { poll(review, id, true); });
			return;
		}
		busy(true);
		QTimer::singleShot(kPollInterval, this, [=, this] { poll(review, id, false); });
	});
}

void ParryBox::draftResult(const QJsonObject &result) {
	const auto draft = result[u"draft"_s].toString();
	const auto note = result[u"note"_s].toString(draft.isEmpty() ? u"Черновик не получен."_s : u"Черновик ответа"_s);
	reset(note + ReportedCost(result[u"cost"_s].toObject(), u"confirmedUsd"_s));
	if (draft.isEmpty()) {
		primary(u"К репликам"_s, [=, this] { draftPage(); });
		return;
	}
	const auto text = field(draft, u"Черновик"_s, true);
	rowButton(u"Правка локальной моделью"_s, [=, this] { localEdit(text); });
	primary(u"Вставить в чат"_s, [=, this] {
		const auto edited = text->getLastText().trimmed();
		if (edited.isEmpty()) return;
		if (_actions.insert(edited)) {
			_box->closeBox();
		} else {
			_status->setText(u"Чат или исходный черновик изменился. Текст ответа сохранён здесь."_s);
		}
	});
}

void ParryBox::localEdit(Ui::InputField *draft) {
	const auto guard = QPointer<ParryBox>(this);
	_show->showBox(Box<Ui::GenericBox>([=](not_null<Ui::GenericBox*> box) {
		if (!guard) return;
		box->setTitle(rpl::single(u"Локальная правка"_s));
		const auto endpoint = box->addRow(object_ptr<Ui::InputField>(
			box, st::defaultInputField,
			rpl::single(u"http://127.0.0.1:11434/v1"_s),
			guard->_settings.localServer));
		const auto model = box->addRow(object_ptr<Ui::InputField>(
			box, st::defaultInputField,
			rpl::single(u"ID модели"_s),
			guard->_settings.localModel));
		box->addButton(rpl::single(u"Подготовить правку"_s), [=] {
			if (!guard) return;
			const auto address = endpoint->getLastText().trimmed();
			const auto name = model->getLastText().trimmed();
			if (LocalRoot(address).isEmpty()) {
				endpoint->showError();
				return;
			}
			if (name.isEmpty()) {
				model->showError();
				return;
			}
			guard->_settings.localServer = address;
			guard->_settings.localModel = name;
			guard->_actions.save(guard->_settings);
			box->closeBox();
			guard->busy(true, u"Локальная модель правит текст…"_s);
			guard->_api.editLocal(guard->_settings, draft->getLastText(), [=](Result result) {
				if (guard && guard->handleResult(result)) {
					guard->previewEdit(draft, result.data[u"draft"_s].toString());
				}
			});
		});
		box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
	}));
}

void ParryBox::previewEdit(Ui::InputField *draft, const QString &variant) {
	const auto guard = QPointer<Ui::InputField>(draft);
	_show->showBox(Box<Ui::GenericBox>([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(u"Локальная версия"_s));
		box->setWidth(st::boxWideWidth);
		box->setMaxHeight(st::boxMaxListHeight);
		const auto text = box->addRow(object_ptr<Ui::FlatLabel>(box, variant));
		text->setSelectable(true);
		box->addButton(rpl::single(u"Использовать"_s), [=] {
			if (guard) guard->setText(variant);
			box->closeBox();
		});
		box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
	}));
}

} // namespace

void ShowDialog(
		std::shared_ptr<Ui::Show> show,
		Settings settings,
		QStringList messages,
		QString position,
		Actions actions) {
	show->showBox(Box<Ui::GenericBox>([=,
			settings = std::move(settings),
			messages = std::move(messages),
			position = std::move(position),
			actions = std::move(actions)](not_null<Ui::GenericBox*> box) mutable {
		new ParryBox(box, show, std::move(settings), std::move(messages),
			std::move(position), std::move(actions));
	}));
}

} // namespace Ayu::Kontur
