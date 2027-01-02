#include "RunningBar.h"
#include "Icons.h"
#include <QCoreApplication>
#include <QKeyEvent>
#include <algorithm>
#include <QPainter>
#include <QStyle>
#include <QStyleOptionMenuItem>
#include <QWidgetAction>
#include <QActionGroup>
#include <QLabel>
#include <QMenu>
#include <QTimer>
#include <QToolButton>

using runningRules::Id;

namespace {
// A menu row in red for the destructive Hard reset. A plain QAction can't be coloured.
class RedItem : public QWidget {
 public:
    RedItem(QAction* action, QWidget* parent) : QWidget(parent), act(action) {
        setFocusPolicy(Qt::StrongFocus);
        setMouseTracking(true);
        setAttribute(Qt::WA_Hover);
        setEnabled(action->isEnabled());
        // The menu's arrow-key highlight moves without the mouse, so repaint when it does.
        if (auto* menu = qobject_cast<QMenu*>(parentWidget())) connect(menu, &QMenu::hovered, this, [this] { update(); });
    }
    QSize sizeHint() const override {
        const auto opt = option(false);
        return style()->sizeFromContents(QStyle::CT_MenuItem, &opt,
                                         {fontMetrics().horizontalAdvance(act->text()), fontMetrics().height()}, this);
    }
 protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        const auto* menu = qobject_cast<QMenu*>(parentWidget());
        const bool lit = isEnabled() && (underMouse() || hasFocus() || (menu && menu->activeAction() == act));
        const auto opt = option(lit);
        style()->drawControl(QStyle::CE_MenuItem, &opt, &p, this);
    }
    void mouseReleaseEvent(QMouseEvent* e) override {
        if (e->button() == Qt::LeftButton && rect().contains(e->position().toPoint())) choose();
    }
    void keyPressEvent(QKeyEvent* e) override {
        static const int navigation[] = {Qt::Key_Up, Qt::Key_Down, Qt::Key_Left, Qt::Key_Right, Qt::Key_Home, Qt::Key_End,
                                         Qt::Key_Escape};
        auto* menu = qobject_cast<QMenu*>(parentWidget());
        if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter || e->key() == Qt::Key_Space) choose();
        else if (menu && std::find(std::begin(navigation), std::end(navigation), e->key()) != std::end(navigation)) {
            // The menu walks its rows, this one included.
            QCoreApplication::sendEvent(menu, e);
            e->accept();
        } else QWidget::keyPressEvent(e);
    }
    void actionEvent(QActionEvent* e) override {
        if (e->type() == QEvent::ActionChanged) { setEnabled(act->isEnabled()); updateGeometry(); update(); }
    }
    void enterEvent(QEnterEvent*) override { update(); }
    void leaveEvent(QEvent*) override { update(); }
 private:
    void choose() {
        if (!isEnabled()) return;
        if (auto* menu = qobject_cast<QMenu*>(parentWidget())) menu->close();
        act->trigger();
    }
    // Drawn by the style like the menu's other rows, so the text lines up in any style; only the colour differs.
    QStyleOptionMenuItem option(bool lit) const {
        QStyleOptionMenuItem opt;
        opt.initFrom(this);
        opt.state.setFlag(QStyle::State_Selected, lit);
        opt.menuItemType = QStyleOptionMenuItem::Normal;
        opt.checkType = QStyleOptionMenuItem::NotCheckable;
        opt.text = act->text();
        opt.font = font();
        opt.rect = rect();
        int iconWidth = 0;
        if (const auto* menu = qobject_cast<QMenu*>(parentWidget())) {
            for (const auto* a : menu->actions()) {
                opt.menuHasCheckableItems |= a->isCheckable();
                if (!a->icon().isNull()) iconWidth = style()->pixelMetric(QStyle::PM_SmallIconSize, nullptr, this) + 4;
            }
        }
        opt.maxIconWidth = iconWidth;
        if (isEnabled() && !lit) {
            const QColor red(205, 40, 40);
            for (auto role : {QPalette::Text, QPalette::WindowText, QPalette::ButtonText}) opt.palette.setColor(role, red);
        }
        return opt;
    }
    QAction* act;
};
class RedAction : public QWidgetAction {
 public:
    using QWidgetAction::QWidgetAction;
 protected:
    QWidget* createWidget(QWidget* parent) override { return new RedItem(this, parent); }
};
}  // namespace

RunningBar::RunningBar(QWidget* parent) : QToolBar(parent) {
    setObjectName("runningBar");
    setMovable(false);
    setFloatable(false);
    setContextMenuPolicy(Qt::PreventContextMenu);
    setToolButtonStyle(Qt::ToolButtonIconOnly);
    setIconSize({20, 20});
    setFixedHeight(std::max(36, fontMetrics().height() + 14));
    machineMenu = new QMenu(tr("&Machine"), this);
    machineMenu->setToolTipsVisible(true);
    machineMenu->setObjectName("machineMenu");
    static const std::pair<Id, const char*> names[] = {
        {Id::Hold, "machineHold"}, {Id::Keyboard, "machineKeyboard"}, {Id::Gamepad, "machineGamepad"}, {Id::Microphone, "machineMicrophone"},
        {Id::Network, "machineNetwork"}, {Id::Phone, "machinePhone"}, {Id::SyncManager, "machineSyncManager"}, {Id::Applications, "machineApplications"}, {Id::Storage, "machineStorage"}, {Id::Display, "machineDisplay"}, {Id::Connections, "machineConnections"}, {Id::PcLink, "machinePcLink"},
        {Id::Screenshot, "machineScreenshot"}, {Id::TouchControls, "machineTouchControls"}, {Id::HideBar, "machineHideBar"}, {Id::FullScreen, "machineFullScreen"},
        {Id::Save, "machineSave"}, {Id::SaveCopy, "machineSaveCopy"}, {Id::Log, "machineLog"},
        {Id::Reset, "machineReset"}, {Id::UpdateMode, "machineUpdateMode"}, {Id::HardReset, "machineHardReset"}, {Id::SaveStop, "machineSaveStop"}};
    int group = 0;
    // Every row is made here; apply() shows the ones a device has.
    runningRules::Traits all;
    all.holdPresent = all.holdSupported = all.keyboard = all.microphone = all.network = all.hasKeyboard = all.hasMicrophone = all.hasNetwork = all.gamepad = all.syncManager = all.controls = all.pcLink = all.phone = all.phonePower = all.updateMode = true;
    for (const auto& row : runningRules::rows(all, {})) {
        if (row.group != group) { machineMenu->addSeparator(); group = row.group; }
        QAction* action;
        if (row.id == Id::Network) {
            networkMenu = machineMenu->addMenu(row.label);
            action = networkMenu->menuAction();
        } else {
            if (row.id == Id::HardReset) {
                action = new RedAction(machineMenu);
                action->setText(row.label);
                machineMenu->addAction(action);
            } else action = machineMenu->addAction(row.label);
            const auto id = row.id;
            connect(action, &QAction::triggered, this, [this, id] { emit chosen(id); });
        }
        for (const auto& pair : names) if (pair.first == row.id) action->setObjectName(pair.second);
        // The keys only show beside the row, as text after a tab. The window's own shortcuts do the
        // work, so no row owns a key and none can fire twice or clash.
        for (const auto& key : runningRules::shortcutKeys())
            if (runningRules::rowFor(key.what) == row.id)
                keyText[row.id] = QKeySequence(QString::fromLatin1(key.keys)).toString(QKeySequence::NativeText);
        if (!keyText[row.id].isEmpty() && row.id != Id::Network) action->setText(row.label + '\t' + keyText[row.id]);
        actions[row.id] = action;
    }
    for (auto id : {Id::Hold, Id::Keyboard, Id::Gamepad, Id::Microphone}) actions[id]->setCheckable(true);

    auto button = [this](const QString& icon, const QString& name, const QString& tip, Button which) {
        auto* action = addAction(frondIcons::icon(icon), tip);
        action->setObjectName(name);
        action->setToolTip(tip);
        connect(action, &QAction::triggered, this, [this, which] { emit pressed(which); });
        return action;
    };
    stopAction = button("back", "barStop", tr("Save and stop"), Button::Stop);
    nameLabel = new QLabel(this);
    nameLabel->setObjectName("barName");
    auto font = nameLabel->font(); font.setBold(true); nameLabel->setFont(font);
    subtitleLabel = new QLabel(this);
    subtitleLabel->setObjectName("barSubtitle");
    subtitleLabel->setEnabled(false);
    statusLabel = new QLabel(this);
    statusLabel->setObjectName("barStatus");
    for (auto* l : {nameLabel, subtitleLabel, statusLabel}) l->setContentsMargins(8, 0, 4, 0);
    addWidget(nameLabel); addWidget(subtitleLabel); addWidget(statusLabel);
    forceAction = button({}, "barForceStop", tr("Force stop…"), Button::ForceStop);
    forceAction->setIcon(QIcon());
    forceAction->setText(tr("Force stop…"));
    forceAction->setVisible(false);
    // The one text button; the toolbar shows it as text.
    static_cast<QToolButton*>(widgetForAction(forceAction))->setToolButtonStyle(Qt::ToolButtonTextOnly);
    auto* spacer = new QWidget(this);
    spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    addWidget(spacer);
    keyboardAction = addAction(frondIcons::icon("keyboard"), tr("Infrared keyboard attached"));
    keyboardAction->setObjectName("barKeyboard");
    keyboardAction->setToolTip(tr("Infrared keyboard attached"));
    keyboardAction->setVisible(false);
    applicationsAction = button("apps", "barApplications", tr("Applications (Ctrl+1)"), Button::Applications);
    cardAction = button("card-out", "barCard", tr("Storage (Ctrl+2)"), Button::Card);
    syncAction = button("hotsync", "barSync", tr("HotSync"), Button::Sync);
    syncAction->setVisible(false);
    soundAction = button("sound-on", "barSound", tr("Sound"), Button::Sound);
    soundAction->setCheckable(true);
    rotateAction = button("rotate", "barRotate", tr("Rotate"), Button::Rotate);
    rotateAction->setVisible(false);
    recordAction = addAction(frondIcons::icon("mic"), tr("Record"));
    recordAction->setObjectName("barRecord");
    recordAction->setToolTip(tr("Record"));
    recordAction->setVisible(false);
    // Held down to record: the key follows the mouse button.
    auto* recordButton = static_cast<QToolButton*>(widgetForAction(recordAction));
    connect(recordButton, &QToolButton::pressed, this, [this] { emit recordHeld(true); });
    connect(recordButton, &QToolButton::released, this, [this] { emit recordHeld(false); });
    powerAction = button("power", "barPower", tr("Power"), Button::Power);
    auto* more = new QToolButton(this);
    more->setObjectName("barMore");
    more->setIcon(frondIcons::icon("more"));
    more->setIconSize({20, 20});
    more->setToolTip(tr("Machine"));
    more->setAccessibleName(tr("Machine menu"));
    more->setPopupMode(QToolButton::InstantPopup);
    more->setMenu(machineMenu);
    more->setStyleSheet("QToolButton::menu-indicator { image: none; }");
    addWidget(more);
    statusTimer = new QTimer(this);
    statusTimer->setSingleShot(true);
    connect(statusTimer, &QTimer::timeout, statusLabel, &QLabel::clear);
    hide();
}

void RunningBar::setMachine(const QString& name, const QString& subtitle) {
    nameLabel->setText(name);
    subtitleLabel->setText(subtitle);
}

void RunningBar::say(const QString& text, int ms) {
    // The bar has no room for a long message; the tooltip has all of it. The width follows the font.
    statusLabel->setText(statusLabel->fontMetrics().elidedText(text, Qt::ElideRight, statusLabel->fontMetrics().averageCharWidth() * 18));
    statusLabel->setToolTip(text);
    if (ms > 0 && !text.isEmpty()) statusTimer->start(ms);
    else statusTimer->stop();
}

void RunningBar::setOpenPanel(int index) {
    applicationsAction->setCheckable(true);
    cardAction->setCheckable(true);
    applicationsAction->setChecked(index == 0);
    cardAction->setChecked(index == 1);
}

void RunningBar::setSyncButton(const QString& label, const QString& icon, bool enabled, const QString& reason) {
    if (syncIcon != icon) { syncIcon = icon; syncAction->setIcon(frondIcons::icon(icon)); }
    syncAction->setText(label);
    syncAction->setToolTip(reason.isEmpty() ? label : reason);
    syncAction->setVisible(!label.isEmpty());
    syncAction->setEnabled(enabled);
}

void RunningBar::setForceStop(bool on) { forceAction->setVisible(on); }

void RunningBar::setBarShown(bool on) {
    shown = on;
    setVisible(wantVisible && shown);
}

void RunningBar::apply(const runningRules::Traits& traits, const runningRules::State& state, runningRules::CardIcon card,
                       bool soundOn, const QList<QPair<QString, QString>>& networks) {
    wantVisible = state.running;
    shown = state.barShown;
    setVisible(wantVisible && shown);
    for (const auto& row : runningRules::rows(traits, state)) {
        auto* action = actions[row.id];
        action->setVisible(true);
        // A greyed row shows its reason in place of the key.
        const bool showValue = row.id == Id::Phone || row.id == Id::TouchControls ||
                               (row.id == Id::Microphone && !row.value.isEmpty());
        const auto suffix = !row.enabled && !row.reason.isEmpty() ? row.reason : showValue ? row.value : keyText[row.id];
        action->setText(suffix.isEmpty() ? row.label : row.label + '\t' + suffix);
        action->setEnabled(row.enabled);
        if (row.on) action->setChecked(*row.on);
        action->setToolTip(!row.enabled && !row.reason.isEmpty() ? row.reason : row.value);
        if (row.id == Id::Network) {
            // Built once, so a menu that is open isn't replaced under the pointer.
            const bool nested = wifiMenu && networkMenu->actions().contains(wifiMenu->menuAction());
            if (networkMenu->actions().size() != networks.size() + int(nested)) {
                networkMenu->clear();
                auto* group = new QActionGroup(networkMenu);
                for (const auto& [mode, label] : networks) {
                    auto* item = networkMenu->addAction(label);
                    item->setObjectName("machineNetwork_" + mode);
                    item->setData(mode);
                    item->setCheckable(true);
                    group->addAction(item);
                    connect(item, &QAction::triggered, this, [this, mode = mode] { emit networkChosen(mode); });
                }
            }
            for (auto* item : networkMenu->actions()) item->setChecked(item->data().toString() == row.value);
            for (const auto& [mode, label] : networks)
                if (mode == row.value) networkMenu->menuAction()->setText(row.label + QStringLiteral(": ") + label);
        }
    }
    if (!state.wifiSecurity.isEmpty() && !wifiMenu) {
        wifiMenu = new QMenu(tr("Wi-Fi security"), this);
        auto* group = new QActionGroup(wifiMenu);
        for (const auto& mode : frondFirmware::wifiModes) {
            auto* item = wifiMenu->addAction(frondFirmware::wifiLabel(mode));
            item->setData(mode);
            item->setCheckable(true);
            group->addAction(item);
            connect(item, &QAction::triggered, this, [this, mode] { emit wifiSecurityChosen(mode); });
        }
        wifiMenu->addAction(tr("The guest may not connect."))->setEnabled(false);
        wifiMenu->addAction(QString())->setEnabled(false);
    }
    if (wifiMenu) {
        auto* action = wifiMenu->menuAction();
        if (state.separateWifiSecurity && !machineMenu->actions().contains(action)) {
            networkMenu->removeAction(action);
            machineMenu->insertMenu(networkMenu->menuAction(), wifiMenu);
        } else if (!state.separateWifiSecurity && !networkMenu->actions().contains(action)) {
            machineMenu->removeAction(action);
            networkMenu->addMenu(wifiMenu);
        }
        action->setVisible(!state.wifiSecurity.isEmpty());
        action->setEnabled(state.ready);
        for (auto* item : wifiMenu->actions()) {
            if (!item->isCheckable()) continue;
            item->setText(frondFirmware::wifiChoice(state.wifiDevice, item->data().toString()));
            item->setVisible(state.wifiSecurityModes.contains(item->data().toString()));
            item->setChecked(item->data().toString() == state.wifiSecurity);
        }
        const auto items = wifiMenu->actions();
        items.at(items.size() - 2)->setVisible(frondFirmware::wifiDriverMode(state.wifiDevice, state.wifiSecurity));
        auto* password = items.last();
        password->setText(frondFirmware::wifiPasswordText(state.wifiSecurity));
        password->setVisible(state.wifiSecurity != "open");
    }
    // A 68k device leaves out the rows for hardware it lacks.
    const auto present = runningRules::rows(traits, state);
    for (auto& [id, action] : actions) {
        bool listed = false;
        for (const auto& row : present) listed = listed || row.id == id;
        action->setVisible(listed);
    }
    // Without the embedded Palm there is no strip to bring the bar back, so the row isn't offered.
    actions[Id::HideBar]->setVisible(state.embedded);
    const auto buttons = runningRules::buttons(traits, state);
    cardAction->setVisible(buttons.card);
    cardAction->setEnabled(buttons.cardEnabled);
    static const char* icons[] = {"card-none", "card-out", "card-in", "card-ejected"};
    static const char* tips[] = {"", "No card", "Card inserted", "Card ejected"};
    cardAction->setIcon(frondIcons::icon(icons[int(card)]));
    cardAction->setToolTip(card == runningRules::CardIcon::None ? tr("Storage (Ctrl+2)")
                                                                : tr("Storage: %1 (Ctrl+2)").arg(tr(tips[int(card)])));
    rotateAction->setVisible(buttons.rotate);
    rotateAction->setEnabled(buttons.rotateEnabled);
    recordAction->setVisible(buttons.record);
    recordAction->setEnabled(buttons.recordEnabled);
    powerAction->setVisible(buttons.power);
    powerAction->setEnabled(buttons.powerEnabled);
    keyboardAction->setVisible(buttons.keyboard);
    soundAction->setEnabled(buttons.soundEnabled);
    soundAction->setChecked(soundOn);
    soundAction->setIcon(frondIcons::icon(soundOn ? "sound-on" : "sound-off"));
    soundAction->setToolTip(soundOn ? tr("Sound on") : tr("Sound off"));
    applicationsAction->setVisible(buttons.applications);
    applicationsAction->setEnabled(true);
    stopAction->setEnabled(actions[Id::SaveStop]->isEnabled());
}
