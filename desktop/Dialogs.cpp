#include <QStandardItemModel>
#include <QScrollArea>
#include "DanaViewControls.h"
#include <algorithm>
#include <cmath>
#include "Dialogs.h"
#include "MachineControl.h"
#include "SizeBox.h"
#include "../core/src/uarm/native/SiboWindowFit.h"
#include "FirmwareStore.h"
#include "CardStore.h"
#include "AudioQualification.h"
#include "RunningRules.h"
#include <QCheckBox>
#include <QStorageInfo>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileDialog>
#include "Confirm.h"
#include <QFormLayout>
#include <QListWidget>
#include <functional>
#include <vector>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QSettings>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QProcess>
#include <QProgressDialog>
#include <QRegularExpression>
#include <QTimer>
#include <QThread>
#include <QEventLoop>
#include <memory>
#include <QSlider>
#include <QVBoxLayout>
#include <QGuiApplication>
#include <QScreen>
#include <QSignalBlocker>
#include "WindowScale.h"
#include "ClieHheWindowFit.h"
#include "FoldWindowFit.h"
#include "PsionWindowFit.h"
#include "Rx5915WindowFit.h"
#include "Tg50WindowFit.h"
#include "Treo650WindowFit.h"
#include "TungstenTWindowFit.h"
#include "UpstreamDWindowFit.h"
#include "ZaurusWindowFit.h"
#include <QSpinBox>
#include "LinkCommon.h"
#include "ControlsEditor.h"
#include "QtMailConnection.h"

using frondFirmware::Device;

// Puts a dialog's long settings in a scroll area so the buttons stay on screen, and keeps the dialog
// within the screen's height.
static QScrollArea* scrolled(QWidget* settings, QDialog* dialog) {
    auto* area = new QScrollArea(dialog);
    area->setWidget(settings);
    area->setWidgetResizable(true);
    area->setFrameShape(QFrame::NoFrame);
    // The area's own hint is small; start from the settings' size and let the screen bound it.
    area->setMinimumWidth(settings->sizeHint().width() + 24);
    if (const auto* screen = dialog->screen()) {
        const auto available = screen->availableGeometry();
        dialog->setMaximumHeight(available.height());
        // The settings' full height unless the screen can't hold it with the rows and buttons around it.
        area->setMinimumHeight(std::max(200, std::min(settings->sizeHint().height(), available.height() - 360)));
    }
    return area;
}

FirmwareDialog::FirmwareDialog(const QString& root, Device preselect, QWidget* parent,
                               const frondSessions::Preferences* initialSettings, bool automaticScale) : QDialog(parent), root(root) {
    setWindowTitle(initialSettings ? tr("Add machine") : tr("Import firmware"));
    setObjectName("firmwareDialog");
    form = new QFormLayout;
    // The combo holds the choice (its items are the device's fixed name; empty detects) and stays hidden. The
    // button opens the menu: Detect, then a submenu for each group.
    device = new QComboBox(this);
    device->setObjectName("device");
    device->setVisible(false);
    device->addItem(tr("Detect from the firmware"), QString());
    // The Zaurus has its own setup, offered only when making a machine.
    const auto offered = [initialSettings](Device d) { return !frondFirmware::isZaurus(d) || initialSettings; };
    for (auto d : frondFirmware::devices)
        if (offered(d)) device->addItem(frondFirmware::deviceName(d), frondFirmware::deviceId(d));
    device->setCurrentIndex(std::max(0, device->findData(frondFirmware::deviceId(preselect))));
    auto* deviceButton = new QPushButton(this);
    deviceButton->setObjectName("deviceButton");
    deviceButton->setStyleSheet("text-align: left; padding: 4px 8px;");
    auto* menu = new QMenu(deviceButton);
    menu->setObjectName("deviceMenu");
    deviceButton->setMenu(menu);
    auto pick = [this](const QString& id) { device->setCurrentIndex(std::max(0, device->findData(id))); };
    auto fillMenu = [this, menu, pick, offered] {
        menu->clear();
        auto* detect = menu->addAction(tr("Detect from the firmware"));
        detect->setObjectName("deviceDetect");
        connect(detect, &QAction::triggered, this, [pick] { pick(QString()); });
        for (auto group : deviceGroups5) {
            auto members = frondFirmware::devicesInGroup(group);
            // The Zaurus models go by model number, not release date.
            if (group == DeviceGroup5::sharp)
                std::stable_sort(members.begin(), members.end(), [](Device a, Device b) {
                    return frondFirmware::deviceName(a).localeAwareCompare(frondFirmware::deviceName(b)) < 0;
                });
            members.erase(std::remove_if(members.begin(), members.end(), [&](Device d) { return !offered(d); }), members.end());
            if (members.empty()) continue;
            auto* sub = menu->addMenu(QString::fromUtf8(deviceGroupName5(group)));
            sub->setObjectName(QString("deviceGroup%1").arg(int(group)));
            for (auto d : members) {
                const auto id = frondFirmware::deviceId(d);
                auto* action = sub->addAction(frondFirmware::deviceName(d));
                action->setEnabled(frondFirmware::pickerOffers(int(d)));
                action->setData(id);
                connect(action, &QAction::triggered, this, [pick, id] { pick(id); });
            }
        }
    };
    connect(menu, &QMenu::aboutToShow, this, fillMenu);
    fillMenu();
    // With Detect chosen the button names the device the picked firmware is for.
    auto showChoice = [this, deviceButton] {
        auto text = device->currentText();
        if (device->currentData().toString().isEmpty() && nor && !nor->text().isEmpty())
            if (const auto detected = frondFirmware::detectPicked(nor->text()); detected != Device::automatic)
                text = tr("%1 (detected)").arg(frondFirmware::deviceName(detected));
        deviceButton->setText(text);
    };
    nor = nullptr;
    connect(device, &QComboBox::currentIndexChanged, this, showChoice);
    showChoice();
    form->addRow(tr("Device"), deviceButton);
    const auto images = tr("Firmware images (*.bin *.rom *.img *.zip *.exe *.prc *.nbf *.nb0 *.DBK *.dbk *.raw *.pd1 *.pd2 *.pd3 *.001 *.c01 *.l?? *.u??);;All files (*)");
    auto field = [&](const QString& label, const QString& key, QLabel** labelWidget, const QString& filter) {
        auto* row = new QHBoxLayout;
        auto* edit = new QLineEdit(this);
        edit->setObjectName(key);
        edit->setMinimumWidth(280);
        auto* choose = new QPushButton(tr("Choose…"), this);
        choose->setObjectName(key + "Choose");
        row->addWidget(edit, 1); row->addWidget(choose);
        auto* text = new QLabel(label, this);
        connect(choose, &QPushButton::clicked, this, [this, edit, text, filter] {
            const auto file = QFileDialog::getOpenFileName(this, text->text(), edit->text(), filter);
            if (!file.isEmpty()) edit->setText(file);
        });
        form->addRow(text, row);
        if (labelWidget) *labelWidget = text;
        return edit;
    };
    nor = field(tr("Firmware image"), "nor", &norLabel, images);
    connect(nor, &QLineEdit::textChanged, this, showChoice);
    showChoice();
    nand = field(tr("NAND image (optional)"), "nand", &nandLabel, images);
    ritaLanguage = field(tr("Language pack"), "ritaLanguage", &ritaLanguageLabel, images);
    ritaDrive = field(tr("C: drive image"), "ritaDrive", &ritaDriveLabel, images);
    treoChoice = new QComboBox(this);
    treoChoice->setObjectName("treoFirmwareChoice");
    form->addRow(tr("Firmware variant"), treoChoice);
    mdeChoice = new QComboBox(this);
    mdeChoice->setObjectName("mdeImage");
    form->addRow(tr("Image (OS, edition, screen)"), mdeChoice);
    if (initialSettings) {
        const auto rawImages = tr("Raw images (*.bin *.rom *.img);;All files (*)");
        threeLinkRom = field(tr("3-Link ROM (optional)"), "threeLinkRom", &threeLinkRomLabel, rawImages);
        threeFaxRom = field(tr("3Fax ROM (optional)"), "threeFaxRom", &threeFaxRomLabel, rawImages);
        acornSpell = field(tr("Acorn Spell SSD (optional)"), "acornSpell", &acornSpellLabel, rawImages);
        psionBootMode = new QComboBox(this);
        psionBootMode->setObjectName("psionBootMode");
        psionBootMode->addItem(tr("OS image"));
        psionBootMode->addItem(tr("CompactFlash boot card"));
        form->addRow(tr("Boot source"), psionBootMode);
        psionBoot = field(tr("OS image (SYS$ROM.BIN)"), "psionBoot", &psionBootLabel,
                          tr("Boot images (*.bin *.img *.raw *.zip);;All files (*)"));
        netBookCard = field(tr("CompactFlash image (optional)"), "netBookCard", &netBookCardLabel,
                           tr("Disk images (*.img *.raw);;All files (*)"));
        connect(psionBootMode, &QComboBox::currentIndexChanged, psionBoot, &QLineEdit::clear);
        nokiaGeosMmc = field(tr("MMC image (optional)"), "nokiaGeosMmc", &nokiaGeosMmcLabel,
                            tr("Disk images (*.img *.raw *.bin);;All files (*)"));

        cfMode = new QComboBox(this);
        cfMode->setObjectName("zaurusCfMode");
        cfMode->addItem(tr("Import a CF image"));
        cfMode->addItem(tr("Create from HDD1 archive"));
        form->addRow(tr("Internal CF"), cfMode);
        cfImage = field(tr("Existing CF image"), "zaurusCfImage", &cfImageLabel, tr("CF images (*.img *.raw *.bin);;All files (*)"));
        cfArchive = field(tr("HDD1 archive"), "zaurusCfArchive", &cfArchiveLabel,
                          tr("HDD1 and SYSPART archives (*.tar *.tar.gz *.tgz *.zip);;All files (*)"));
        cfSize = new QSpinBox(this);
        cfSize->setObjectName("zaurusCfSize");
        cfSize->setRange(4, 32);
        cfSize->setSuffix(tr(" GB"));
        form->addRow(tr("Size"), cfSize);
        cfWarning = new QLabel(this);
        cfWarning->setObjectName("zaurusCfWarning");
        cfWarning->setWordWrap(true);
        cfWarning->setStyleSheet("color: #b00020;");
        form->addRow(QString(), cfWarning);
        connect(cfSize, &QSpinBox::valueChanged, this, [this] { showCfWarning(); });
    }
    auto nandShown = [this] {
        auto selected = frondFirmware::deviceFromId(device->currentData().toString());
        if (selected == Device::automatic) {
            const auto detected = frondFirmware::detectPicked(nor->text());
            if (detected != Device::automatic) selected = detected;
        }
        const bool treo = frondFirmware::isTreo(selected);
        const bool mde = frondFirmware::isMde(selected);
        const bool ipaq210 = frondFirmware::isIpaq210(selected);
        const bool x51v = selected == frondFirmware::aximX51vDevice;
        const bool clieSplit = frondFirmware::isClieSplit(selected);
        const bool palmUpdater = frondFirmware::isPalmUpdater(selected) || frondFirmware::treoSdUpdater(selected);
        const auto id = mdeChoice->currentData().toString();
        mdeChoice->clear();
        if (mde) {
            if (nor->text().isEmpty()) {
                for (const auto& installed : frondFirmware::mdeImages(this->root))
                    mdeChoice->addItem(frondFirmware::mdeImageLabel(this->root, installed), installed);
            } else {
                QFile file(nor->text());
                if (file.open(QIODevice::ReadOnly)) {
                    if (const auto* image = frondFirmware::mdeImage(file))
                        mdeChoice->addItem(QString::fromStdString(deviceEmulator::ImageLabel(*image)), QString::fromLatin1(image->id));
                    else if (const auto other = frondFirmware::mdeOtherImage(file); !other.isEmpty())
                        mdeChoice->addItem(frondFirmware::mdeOtherImageInfo(file, other).label, other);
                }
            }
            mdeChoice->setCurrentIndex(std::max(0, mdeChoice->findData(id)));
        }
        form->setRowVisible(mdeChoice, mde);
        const QString selectedVariant = treoChoice->currentData().toString();
        const auto variants = treo && nor->text().isEmpty() ? frondFirmware::treoInstalled(this->root) : QStringList();
        treoChoice->clear();
        for (const auto& variant : variants)
            treoChoice->addItem(variant == "sprint" ? tr("Sprint 1.12") : variant == "other" ? tr("Other") : tr("GSM 1.20"), variant);
        const auto value = selectedVariant.isEmpty() ? frondFirmware::treoSelected(this->root) : selectedVariant;
        treoChoice->setCurrentIndex(std::max(0, treoChoice->findData(value)));
        form->setRowVisible(treoChoice, !variants.isEmpty());
        const bool rita = frondFirmware::splitFirmware(selected);
        form->setRowVisible(ritaLanguageLabel, rita);
        form->setRowVisible(ritaDriveLabel, rita);
        ritaDriveLabel->setText(frondFirmware::folds(selected) ? tr("User disk") : tr("C: drive image"));
        const bool zaurus = frondFirmware::isZaurus(selected);
        const bool tosa = frondFirmware::isTosa(selected);
        const bool psionPro = frondFirmware::isPsionPro(selected);
        const bool netBook = frondFirmware::isNetBook(selected);
        const bool bootNand = frondFirmware::singleNandDevice(selected);
        const bool none = treo || bootNand || ipaq210 || clieSplit || palmUpdater || frondFirmware::profile(selected).nandSize == 0;
        const bool noNand = selected != Device::automatic && !zaurus && frondFirmware::profile(selected).nandSize == 0 &&
                            frondFirmware::profile(selected).board != DeviceBoard5::s3c2442Rx1950;
        form->setRowVisible(nandLabel, !treo && !mde && !bootNand && !ipaq210 && !clieSplit && !palmUpdater && !noNand &&
                           !frondFirmware::isPsion(selected) && !frondFirmware::isTungstenSlider(selected));
        nand->setEnabled(!none);
        if (auto* choose = findChild<QPushButton*>("nandChoose")) choose->setEnabled(!none);
        // A Zaurus lists its NAND backup, the CF rows, then the CS0 dump; other devices list the firmware image first.
        if (cfWarning && zaurus != norAfterCf) {
            norAfterCf = zaurus;
            int row = 0;
            QFormLayout::ItemRole role;
            form->getWidgetPosition(norLabel, &row, &role);
            auto taken = form->takeRow(row);
            delete taken.labelItem;
            int at = 0;
            form->getWidgetPosition(zaurus ? static_cast<QWidget*>(cfWarning) : static_cast<QWidget*>(nandLabel), &at, &role);
            form->insertRow(zaurus ? at + 1 : at, norLabel, taken.fieldItem->layout());
        }
        form->setRowVisible(norLabel, !tosa && !deviceTypeIsPoodle5(int(selected)) && !deviceTypeIsCorgi5(int(selected)));
        const bool microdrive = frondFirmware::hasZaurusMicrodrive(selected);
        const bool create = microdrive && cfMode && cfMode->currentIndex() == 1;
        const bool c3000 = selected == Device::zaurus;
        norLabel->setText(zaurus ? (c3000 && create ? tr("CS0 font source (optional)")
                                    : c3000 ? tr("CS0 boot PROM (optional)") : tr("CS0 dump (optional)"))
                                 : mde ? tr("Image file")
                                 : rita ? tr("Core image")
                                 : ipaq210 ? tr("Firmware image (HPImage.bin)")
                                 : x51v ? tr("Firmware image (.nb0, ZIP or updater)")
                                 : clieSplit ? tr("Split ROM ZIP")
                                 : int(selected) == deviceTypePalmCentro ? tr("Centro split ROM ZIP")
                                 : frondFirmware::treoSdUpdater(selected) ? tr("SD updater ZIP")
                                 : treo || palmUpdater ? tr("Firmware updater (ZIP or EXE)")
                                 : selected == frondFirmware::treo600Device ? tr("Firmware updater (ZIP or PRC)")
                                 : frondFirmware::isTungstenSlider(selected) ? tr("Split ROM ZIP")
                                 : frondFirmware::isH4350(selected) ? tr("DiskOnChip image")
                                 : frondFirmware::isRx5915(selected) ? tr("Firmware image (DSK1 dump)")
                                 : frondFirmware::isNokiaN900(selected) ? tr("Prepared machine")
                                 : frondFirmware::isNokiaN8x0(selected) ? tr("OneNAND image (onenand.bin)")
                                 : int(selected) == deviceTypeCasioBe300 ? tr("Boot ROM")
                                 : frondFirmware::isCollie(selected) ? tr("NOR image (OSPACK)")
                                 : bootNand ? tr("NAND image")
                                 : psionPro ? tr("Bootloader image (v1.09)")
                                 : netBook ? tr("Boot flash (v011)")
                                 : frondFirmware::isNetPad(selected) ? tr("ROM image or updater")
                                 : deviceTypeIsNewton5(int(selected)) ? tr("Newton ROM or MAME ZIP")
                                 : frondFirmware::runs68k(selected) || frondFirmware::isPsion(selected) ||
                                   frondFirmware::isHp360lx(selected) ? tr("ROM image")
                                 : frondFirmware::isLinda(selected) ? tr("Packed NOR image")
                                 : selected == Device::automatic ? tr("Firmware image") : tr("NOR image"));
        const bool rx1950 = frondFirmware::profile(selected).board == DeviceBoard5::s3c2442Rx1950;
        nandLabel->setText(zaurus ? tr("NAND backup") :
                           int(selected) == deviceTypePalmCentro ? tr("Treo 680 SD updater ZIP") : rx1950 ? tr("OS image (CEOS.nbf)")
                           : frondFirmware::profile(selected).requiresExplicitNand ? tr("NAND image") : tr("NAND image (optional)"));
        norLabel->setToolTip(zaurus ? tr("A dump of the boot PROM on chip select 0 (CS0).")
                             : mde ? tr("The Device Emulator image: the OS, edition and screen it was built for.")
                             : treo || psionPro || clieSplit || palmUpdater || int(selected) == deviceTypePalmCentro || x51v || frondFirmware::isRx5915(selected) || selected == Device::automatic ? QString()
                             : int(selected) == deviceTypeCasioBe300 ? tr("The 16 KiB boot ROM.")
                             : bootNand ? tr("The NAND flash image the device boots from.")
                             : tr("The device's NOR flash: the ROM it boots from."));
        nandLabel->setToolTip(int(selected) == deviceTypePalmCentro ? QString() : zaurus ? tr("A backup of the NAND flash with its spare bytes.")
                              : int(selected) == deviceTypeCasioBe300 ? tr("The Windows CE 3.0 NAND image.")
                              : tr("The NAND flash: the device's storage. Some devices keep part of the OS here."));
        if (threeLinkRom) {
            form->setRowVisible(threeLinkRomLabel, sibo::supportsThreeLinkRom(int(selected)));
            form->setRowVisible(threeFaxRomLabel, sibo::supportsThreeFax(int(selected)));
            form->setRowVisible(acornSpellLabel, int(selected) == deviceTypeAcornPocketBook);
        }
        if (psionBootMode) {
            form->setRowVisible(psionBootMode, psionPro);
            form->setRowVisible(psionBootLabel, psionPro || netBook);
            form->setRowVisible(netBookCardLabel, netBook);
            form->setRowVisible(nokiaGeosMmcLabel, frondFirmware::isNokiaGeosMmc(selected));
            psionBootLabel->setText(netBook ? tr("OS image (OS.IMG or ZIP)") :
                                   psionBootUsesCard() ? tr("CompactFlash boot card image") : tr("OS image (SYS$ROM.BIN)"));
            QString storedImage;
            if ((psionPro || netBook || ipaq210 || clieSplit || palmUpdater || int(selected) == deviceTypePalmCentro || rita) && frondFirmware::ready(this->root, selected))
                storedImage = rita || int(selected) == deviceTypePalmCentro ? tr("Use imported firmware") : clieSplit ? tr("Use imported split ROM") : palmUpdater ? tr("Use imported updater") : ipaq210 ? tr("Use imported HPImage.bin") : tr("Use imported bootloader");
            nor->setPlaceholderText(storedImage);
        }
        if (cfMode) {
            form->setRowVisible(cfMode, microdrive);
            form->setRowVisible(cfImageLabel, microdrive && !create);
            form->setRowVisible(cfArchiveLabel, create);
            form->setRowVisible(cfSize, create);
            cfSize->setMinimum(selected == Device::zaurusC3200 ? 6 : 4);
            cfMode->setItemText(1, c3000 ? tr("Create from HDD1 archive") : tr("Create from HDD1 or SYSPART archive"));
            cfArchiveLabel->setText(c3000 ? tr("HDD1 archive") : tr("HDD1 or SYSPART archive"));
            showCfWarning();
        }
    };
    connect(device, &QComboBox::currentIndexChanged, this, [this, nandShown] {
        nandShown();
        if (cfSize) cfSize->setValue(cfSize->minimum());
    });
    connect(nor, &QLineEdit::textChanged, this, nandShown);
    if (cfMode) connect(cfMode, &QComboBox::currentIndexChanged, this, nandShown);
    if (psionBootMode) connect(psionBootMode, &QComboBox::currentIndexChanged, this, nandShown);
    nandShown();
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    auto* import = buttons->addButton(initialSettings ? tr("Add") : tr("Import"), QDialogButtonBox::AcceptRole);
    import->setObjectName("import");
    import->setDefault(true);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(import, &QPushButton::clicked, this, [this] {
        const auto chosen = chosenCards();
        if (chosen.size() == 2 && !chosen[0].isEmpty() && chosen[0] == chosen[1])
            return void(QMessageBox::critical(this, tr("Frond"), tr("Pick a different card for each slot.")));
        const auto error = importImages();
        if (error.isEmpty()) {
            const bool any = allowUnsupportedRoms();
            if (importedUnsupported)
                QMessageBox::warning(this, tr("Frond"), frondFirmware::unsupportedWarning());
            else if (const auto warning = frondFirmware::importWarning(stored, nand->text(), any); !warning.isEmpty())
                QMessageBox::warning(this, tr("Frond"), warning);
            accept();
        } else if (error != frondSessions::cancelledText()) QMessageBox::critical(this, tr("Frond"), error);
    });
    auto* layout = new QVBoxLayout(this);
    layout->addLayout(form);
    if (initialSettings) {
        machineSettings = new MachineSettings(*initialSettings, automaticScale, this);
        machineSettings->setFirmwareRoot(root);
        machineSettings->setNewMachine();
        machineSettings->showPeripherals(true);
        auto update = [this] {
            auto selected = frondFirmware::deviceFromId(device->currentData().toString());
            if (selected == Device::automatic) selected = frondFirmware::detectPicked(nor->text());
            machineSettings->setDevice(selected);
            machineSettings->setMdeImage(mdeChoice->currentData().toString());
            const bool serialFree = !sibo::supportsThreeFax(int(selected)) || threeFaxRom->text().isEmpty();
            machineSettings->serial->setEnabled(serialFree && frondFirmware::runs(selected, DeviceHardware5::serial));
            machineSettings->serialPort->setEnabled(machineSettings->serial->isEnabled());
        };
        connect(device, &QComboBox::currentIndexChanged, this, update);
        connect(nor, &QLineEdit::textChanged, this, update);
        connect(threeFaxRom, &QLineEdit::textChanged, this, update);
        connect(mdeChoice, &QComboBox::currentIndexChanged, this, [this] {
            machineSettings->setMdeImage(mdeChoice->currentData().toString());
        });
        update();
        layout->addWidget(scrolled(machineSettings, this), 1);
    }
    layout->addWidget(buttons);
}

void FirmwareDialog::offerCards(const QString& folder) {
    sessions = folder;
    for (int n = 0; n < 2; ++n) {
        cards[n] = new QComboBox(this);
        cards[n]->setObjectName(n ? "card2Choice" : "card1Choice");
        form->addRow(n ? tr("Card 2") : tr("Card 1"), cards[n]);
    }
    connect(device, &QComboBox::currentIndexChanged, this, &FirmwareDialog::fillCards);
    connect(nor, &QLineEdit::textChanged, this, &FirmwareDialog::fillCards);
    connect(cards[0], &QComboBox::currentIndexChanged, this, &FirmwareDialog::fillCards);
    fillCards();
}
// No card, then the drawer cards slot n takes, by name; shown only for a two-slot machine. Card 2
// leaves out the card picked for card 1.
void FirmwareDialog::fillCards() {
    if (!cards[0]) return;
    auto selected = frondFirmware::deviceFromId(device->currentData().toString());
    if (selected == Device::automatic) selected = frondFirmware::detectPicked(nor->text());
    const bool two = frondCards::slotsOf(selected) > 1;
    QList<frondCards::Entry> drawer;
    if (two)
        for (const auto& e : frondCards::entries(frondCards::libraryFor(sessions)))
            if (e.inDrawer) drawer << e;
    std::sort(drawer.begin(), drawer.end(), [](const auto& a, const auto& b) { return a.card.name.localeAwareCompare(b.card.name) < 0; });
    for (int n = 0; n < 2; ++n) {
        const QSignalBlocker blocked(cards[n]);
        const auto keep = cards[n]->currentData().toString();
        const auto first = n ? cards[0]->currentData().toString() : QString();
        cards[n]->clear();
        cards[n]->addItem(tr("No card"), QString());
        for (const auto& e : drawer)
            if ((first.isEmpty() || e.card.id != first) &&
                frondCards::deviceTakes(selected, frondCards::takeKind(e.card), frondCards::sizeOf(e.card.kind, e.card.bytes), nullptr, n))
                cards[n]->addItem(e.card.name + QStringLiteral(" · ") + frondCards::cardSizeText(e.card), e.card.id);
        cards[n]->setCurrentIndex(std::max(0, cards[n]->findData(keep)));
        form->setRowVisible(cards[n], two);
    }
}
QStringList FirmwareDialog::chosenCards() const {
    if (!cards[0] || !cards[0]->isVisibleTo(this)) return {};
    return {cards[0]->currentData().toString(), cards[1]->currentData().toString()};
}
QString FirmwareDialog::psionBootSource() const { return psionBoot ? psionBoot->text() : QString(); }
QString FirmwareDialog::netBookCardSource() const { return netBookCard ? netBookCard->text().trimmed() : QString(); }
QString FirmwareDialog::nokiaGeosMmcSource() const { return nokiaGeosMmc ? nokiaGeosMmc->text().trimmed() : QString(); }
bool FirmwareDialog::psionBootUsesCard() const { return psionBootMode && psionBootMode->currentIndex() == 1; }

void FirmwareDialog::reject() {
    if (!importing) QDialog::reject();
}

// The firmware stored for each device, with Remove. Machines of a device can't start without its firmware.
void showStoredFirmware(QWidget* parent, const QString& root, const QString& sessionsFolder) {
    struct Entry { QString label; std::function<void()> remove; Device device{}; };
    QDialog dialog(parent);
    dialog.setWindowTitle(QObject::tr("Stored firmware"));
    dialog.setObjectName("storedFirmwareDialog");
    auto* layout = new QVBoxLayout(&dialog);
    auto* list = new QListWidget(&dialog);
    list->setObjectName("storedFirmwareList");
    auto* empty = new QLabel(QObject::tr("No firmware stored"), &dialog);
    auto* remove = new QPushButton(QObject::tr("Remove"), &dialog);
    remove->setObjectName("removeFirmware");
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(list, 1);
    layout->addWidget(empty);
    layout->addWidget(remove, 0, Qt::AlignLeft);
    layout->addWidget(buttons);
    std::vector<Entry> entries;
    auto fill = [&] {
        entries.clear();
        list->clear();
        for (auto d : frondFirmware::devices) {
            const auto before = entries.size();
            struct Tag { std::vector<Entry>& all; size_t from; Device device; ~Tag() { for (auto i = from; i < all.size(); ++i) all[i].device = device; } } tag{entries, before, d};
            if (frondFirmware::isMde(d)) {
                for (const auto& id : frondFirmware::mdeImages(root))
                    entries.push_back({frondFirmware::deviceName(d) + QStringLiteral(" · ") + frondFirmware::mdeImageLabel(root, id),
                                       [root, id] { QFile::remove(frondFirmware::mdeImagePath(root, id)); }});
            } else if (frondFirmware::isTreo(d)) {
                for (const auto& variant : frondFirmware::treoInstalled(root))
                    entries.push_back({frondFirmware::deviceName(d) + QStringLiteral(" · ") + variant, [root, variant] {
                        for (const char* file : {"/nor.bin", "/nand.bin"}) QFile::remove(frondFirmware::treoVariantFolder(root, variant) + file);
                        if (frondFirmware::treoSelected(root) == variant || frondFirmware::treoSelected(root).isEmpty())
                            if (const auto left = frondFirmware::treoInstalled(root); !left.isEmpty()) frondFirmware::selectTreo(root, left.first());
                    }});
            } else if (frondFirmware::splitFirmware(d) && QFileInfo::exists(frondFirmware::folder(root, d) + "/active-set")) {
                entries.push_back({frondFirmware::deviceName(d), [root, d, &dialog] {
                    const auto error = frondFirmware::removeRitaSet(root, d);
                    if (!error.isEmpty()) QMessageBox::warning(&dialog, QObject::tr("Frond"), error);
                }});
            } else if (frondFirmware::ready(root, d)) {
                entries.push_back({frondFirmware::deviceName(d), [root, d] {
                    // Only the images go; the any-firmware mark stays for the machines added with it.
                    if (frondFirmware::isClieSplit(d) || frondFirmware::isPalmUpdater(d)) QFile::remove(frondFirmware::storedPrimaryFirmware(root, d));
                    else for (const char* file : {"/nor.bin", "/nand.bin", "/boot-nand.bin"})
                        QFile::remove(frondFirmware::folder(root, d) + file);
                }});
            }
        }
        for (const auto& e : entries) list->addItem(e.label);
        if (list->count()) list->setCurrentRow(0);
        empty->setVisible(entries.empty());
        list->setVisible(!entries.empty());
        remove->setEnabled(!entries.empty());
    };
    fill();
    QObject::connect(remove, &QPushButton::clicked, &dialog, [&] {
        const int row = list->currentRow();
        if (row < 0 || row >= int(entries.size())) return;
        QStringList users;
        for (const auto& info : frondSessions::list(sessionsFolder))
            if (info.device == frondFirmware::deviceId(entries[row].device)) users << info.name;
        auto text = QObject::tr("Remove the %1 firmware? Saved machines still start. New machines of this device need the firmware again.").arg(entries[row].label);
        if (!users.isEmpty()) text += QStringLiteral("\n\n") + QObject::tr("Machines of this device: %1").arg(users.join(QStringLiteral(", ")));
        if (!confirmVerb(&dialog, QObject::tr("Remove firmware"), text, QObject::tr("Remove"))) return;
        entries[row].remove();
        fill();
    });
    dialog.exec();
}

static bool sameContents(const QString& a, const QString& b) {
    QFile x(a), y(b);
    if (!x.open(QIODevice::ReadOnly) || !y.open(QIODevice::ReadOnly) || x.size() != y.size()) return false;
    while (!x.atEnd()) if (x.read(1 << 20) != y.read(1 << 20)) return false;
    return true;
}
QString FirmwareDialog::importImages() {
    if (importing) return frondSessions::cancelledText();
    auto chosen = frondFirmware::deviceFromId(device->currentData().toString());
    if (frondFirmware::isTreo(chosen) && nor->text().isEmpty() && treoChoice->currentIndex() >= 0) {
        const auto error = frondFirmware::selectTreo(root, treoChoice->currentData().toString());
        if (error.isEmpty()) stored = chosen;
        return error;
    }
    const auto detected = chosen == Device::automatic ? frondFirmware::detectPicked(nor->text()) : chosen;
    const bool rita = frondFirmware::splitFirmware(detected);
    frondFirmware::RitaFirmwareSet ritaSet;
    if (rita) {
        const QStringList ritaFiles{nor->text(), ritaLanguage->text(), ritaDrive->text()};
        const bool installed = frondFirmware::ready(root, detected);
        if (installed && ritaFiles == QStringList{QString(), QString(), QString()}) {
            stored = detected;
            return {};
        }
        if (const auto error = frondFirmware::readRitaSet(detected, ritaFiles, allowUnsupportedRoms(), ritaSet);
            !error.isEmpty()) return error;
        if (installed && !confirmVerb(this, tr("Replace firmware"),
                                      tr("Replace the stored %1 firmware set?").arg(frondFirmware::deviceName(detected)),
                                      tr("Replace")))
            return frondSessions::cancelledText();
        chosen = detected;
    }
    if (frondFirmware::isMde(detected) && nor->text().isEmpty() && mdeChoice->currentIndex() >= 0) {
        stored = detected;
        return {};
    }
    if ((frondFirmware::isIpaq210(detected) || frondFirmware::isClieSplit(detected) || frondFirmware::isPalmUpdater(detected) ||
         frondFirmware::treoSdUpdater(detected) || int(detected) == deviceTypePalmCentro) &&
        machineSettings && nor->text().isEmpty() && frondFirmware::ready(root, detected)) {
        stored = detected;
        return {};
    }
    if (frondFirmware::psionBootSetup(detected) && psionBootMode) {
        const bool netBook = frondFirmware::isNetBook(detected);
        const bool reuse = nor->text().isEmpty() && frondFirmware::ready(root, detected);
        if (!reuse) {
            const auto error = frondFirmware::validateFiles(detected, nor->text(), {});
            if (!error.isEmpty()) return error;
        }
        if (const auto error = frondFirmware::validatePsionBoot(detected, psionBootSource(), !netBook && psionBootUsesCard());
            !error.isEmpty()) return error;
        if (netBook && !netBookCardSource().isEmpty()) {
            if (const auto error = frondFirmware::validatePsionBoot(detected, netBookCardSource(), true); !error.isEmpty())
                return error;
        }
        if (reuse) {
            stored = detected;
            return {};
        }
    }
    // Importing over firmware that's already stored with a different file asks first.
    // Treo variants add side by side and an MDE image is stored by its own id, so only a device with one NOR is compared; the
    // Zodiac's update is compared by the ROM it holds.
    QTemporaryDir compareScratch;
    const bool normalizeNor = frondFirmware::isZodiac(detected) || frondFirmware::isTungstenSlider(detected) ||
                              (frondFirmware::isNokiaGeos(detected) && QFileInfo(nor->text()).suffix() == "001");
    const auto compareNor = !nor->text().isEmpty() && normalizeNor
        ? frondFirmware::norFile(nor->text(), detected, compareScratch) : nor->text();
    if (!rita && !nor->text().isEmpty() && !compareNor.isEmpty() && !frondFirmware::isZaurus(chosen) && detected != Device::automatic &&
        !frondFirmware::isMde(detected) && !frondFirmware::isTreo(detected) &&
        frondFirmware::ready(root, detected) && !sameContents(compareNor, frondFirmware::storedPrimaryFirmware(root, detected))) {
        // A file that isn't for the chosen device gets its error before the replace question.
        frondFirmware::Unsupported unsupported{allowUnsupportedRoms()};
        if (const auto error = frondFirmware::validateFiles(chosen, compareNor, nand->isEnabled() ? nand->text() : QString(), nullptr,
                                                           allowUnsupportedRoms(), frondFirmware::storedPrimaryFirmware(root, chosen), &unsupported);
            !error.isEmpty() && chosen != Device::automatic)
            return error;
        if (!confirmVerb(this, tr("Replace firmware"), tr("The %1 firmware is already stored. Replace it with this file?").arg(frondFirmware::deviceName(detected)), tr("Replace")))
            return frondSessions::cancelledText();
    }
    QString error;
    if (frondFirmware::isZaurus(chosen)) error = prepareZaurus();
    else {
        // The copy runs on a worker so the dialog keeps painting; a progress box shows if it takes a moment.
        const auto norPath = nor->text();
        const auto nandPath = nand->isEnabled() ? nand->text() : QString();
        const bool any = allowUnsupportedRoms();
        bool unsupported = false;
        // The checks use caches that only one thread may touch, so the dialog takes no input while the worker runs.
        importing = true;
        setEnabled(false);
        std::unique_ptr<QThread> worker(QThread::create([&] {
            if (rita) {
                error = frondFirmware::storeRitaSet(root, chosen, ritaSet, frondFirmware::ritaFamily(chosen));
                unsupported = ritaSet.unsupported;
            } else error = frondFirmware::importImages(root, chosen, norPath, nandPath, &chosen, any, &unsupported);
        }));
        QProgressDialog progress(tr("Copying the firmware…"), QString(), 0, 0, this);
        progress.setWindowModality(Qt::WindowModal);
        progress.setCancelButton(nullptr);
        // A busy bar from the moment the dialog locks.
        progress.setMinimumDuration(0);
        progress.show();
        QEventLoop loop;
        connect(worker.get(), &QThread::finished, &loop, &QEventLoop::quit);
        worker->start();
        loop.exec();
        worker->wait();
        importing = false;
        setEnabled(true);
        importedUnsupported = unsupported;
    }
    if (!error.isEmpty()) return error;
    stored = chosen;
    return prepareSiboAccessories();
}

// Under the size row when the card can't fill up on this storage.
void FirmwareDialog::showCfWarning() {
    if (!cfWarning || !cfSize) return;
    const auto selected = frondFirmware::deviceFromId(device->currentData().toString());
    const qint64 sizeGb = cfSize->value();
    const bool smallest = sizeGb == (selected == Device::zaurusC3200 ? 6 : 4);
    const qint64 need = smallest ? (selected == Device::zaurusC3200 ? qint64(12000240) : qint64(7999488)) * 512
                                 : sizeGb * 1000000000 / 512 * 512;
    QStorageInfo storage(QFileInfo::exists(sessions) ? sessions : root);
    const qint64 free = storage.isValid() ? storage.bytesAvailable() : -1;
    const bool create = frondFirmware::hasZaurusMicrodrive(selected) && cfMode && cfMode->currentIndex() == 1;
    cfWarning->setText(free < 0 || free >= need ? QString() : tr("Only %1 GB free here, so the card can't fill up.")
                                                                  .arg(QString::number(free / 1e9, 'f', 1)));
    form->setRowVisible(cfWarning, create && !cfWarning->text().isEmpty());
}

QString FirmwareDialog::prepareZaurus() {
    const auto nandPath = nand->text();
    const auto chosen = frondFirmware::deviceFromId(device->currentData().toString());
    const auto promPath = frondFirmware::isTosa(chosen) || deviceTypeIsPoodle5(int(chosen)) || deviceTypeIsCorgi5(int(chosen)) ? QString() : nor->text();
    const auto& profile = frondFirmware::profile(chosen);
    const bool c3000 = chosen == Device::zaurus;
    const bool microdrive = frondFirmware::hasZaurusMicrodrive(chosen);
    {
        QFile backup(nandPath);
        if (!QFileInfo(nandPath).isFile() || !frondSessions::validZaurusNand(backup, chosen))
            return tr("Choose a %1 NAND backup with spare bytes.").arg(frondFirmware::deviceName(chosen));
    }
    if (!promPath.isEmpty()) {
        QFile prom(promPath);
        if (!QFileInfo(promPath).isFile() || !prom.open(QIODevice::ReadOnly) || prom.size() != qint64(profile.norSize) ||
            prom.read(4) == QByteArray(4, char(0xff))) return tr("Choose an 8 MiB Zaurus CS0 dump.");
    }

    const bool create = microdrive && cfMode->currentIndex() == 1;
    const auto selected = create ? cfArchive->text() : cfImage->text();
    QFileInfo input(selected);
    if (microdrive && (!input.isFile() || !input.isReadable()))
        return create ? tr("Choose a readable Sharp HDD1 archive.") : tr("Choose a readable CF image.");
    if (microdrive && !create && (input.size() <= 0 || input.size() % 512 || input.size() > (qint64(512) << 28)))
        return tr("Choose a raw CF image with 512-byte sectors.");
    if (!QDir().mkpath(sessions)) return tr("Couldn't create the machine storage folder. Free some space and try again.");
    auto stage = std::make_unique<QTemporaryDir>(sessions + "/.dup-zaurus-XXXXXX");
    if (!stage->isValid()) return tr("Couldn't create the machine storage folder. Free some space and try again.");
    QLockFile stageLock(stage->path() + ".lock");
    stageLock.setStaleLockTime(0);
    if (!stageLock.tryLock()) return tr("Another import is still running. Try again when it's done.");

    const auto cf = stage->filePath(frondSessions::zaurusCf);
    QProgressDialog progress(create ? tr("Creating the CF image…") : tr("Copying the CF image…"), tr("Cancel"),
                             0, create ? 100 : 1000, this);
    progress.setWindowModality(Qt::WindowModal);
    progress.setAutoReset(false);
    progress.setAutoClose(false);
    if (create) {
        // The core builds the image (frond-core --zaurus-cf), printing "progress N" lines in percent.
        const auto core = frondCards::defaultCore();
        if (core.isEmpty()) return tr("The Zaurus CF builder is missing.");
        QStringList arguments{"--zaurus-cf", "--hdd1", input.absoluteFilePath(), "--size-gb",
                              QString::number(cfSize->value()), "--progress", "--output", cf};
        if (c3000) {
            arguments << "--require-fonts";
            if (!promPath.isEmpty()) arguments << "--font-rom" << QFileInfo(promPath).absoluteFilePath();
        } else arguments << "--device" << frondFirmware::deviceId(chosen);

        QProcess builder;
        builder.start(core, arguments);
        if (!builder.waitForStarted()) return tr("Could not start the Zaurus CF builder.");
        progress.setValue(0);
        progress.show();
        QByteArray output;
        const auto readProgress = [&] {
            output += builder.readAllStandardOutput();
            for (int end; (end = output.indexOf('\n')) >= 0; output.remove(0, end + 1)) {
                const auto line = output.left(end).trimmed();
                bool number = false;
                const int percent = line.startsWith("progress ") ? line.mid(9).toInt(&number) : 0;
                if (number) progress.setValue(std::clamp(percent, 0, 100));
            }
        };
        while (builder.state() != QProcess::NotRunning && !builder.waitForFinished(40)) {
            readProgress();
            QCoreApplication::processEvents();
            if (!progress.wasCanceled()) continue;
            builder.kill();
            builder.waitForFinished();
            return frondSessions::cancelledText();
        }
        readProgress();
        QCoreApplication::processEvents();
        if (progress.wasCanceled()) return frondSessions::cancelledText();
        if (builder.exitStatus() != QProcess::NormalExit || builder.exitCode() != 0 || !QFileInfo(cf).isFile()) {
            const auto error = QString::fromUtf8(builder.readAllStandardError()).trimmed();
            return error.isEmpty() ? tr("Could not create the CF image.") : error;
        }
    } else if (microdrive) {
        progress.setValue(0);
        progress.show();
        qint64 copied = 0;
        const bool complete = frondSessions::copyChunked(input.absoluteFilePath(), cf, &copied, input.size(),
            [&](qint64 done, qint64 total) {
                progress.setValue(int(done * 1000 / total));
                QCoreApplication::processEvents();
                return !progress.wasCanceled();
            }, true);
        if (progress.wasCanceled()) return frondSessions::cancelledText();
        if (!complete || copied != input.size()) return tr("Could not copy the CF image. Check the storage space and close any machine using the image.");
    }
    if (!QFile::copy(QFileInfo(nandPath).absoluteFilePath(), stage->filePath(frondSessions::zaurusNand)) ||
        ((!create || !c3000) && !promPath.isEmpty() &&
         !QFile::copy(QFileInfo(promPath).absoluteFilePath(), stage->filePath(frondSessions::zaurusProm))))
        return tr("Could not copy the Zaurus firmware.");
    if (microdrive && !QFile::setPermissions(cf, QFileDevice::ReadOwner | QFileDevice::WriteOwner))
        return tr("Could not make the machine's CF image writable.");
    zaurusStage = std::move(stage);
    return {};
}

QString FirmwareDialog::prepareSiboAccessories() {
    const auto link = threeLinkRom && sibo::supportsThreeLinkRom(int(stored)) ? threeLinkRom->text() : QString();
    const auto spell = acornSpell && int(stored) == deviceTypeAcornPocketBook ? acornSpell->text() : QString();
    const auto fax = threeFaxRom && sibo::supportsThreeFax(int(stored)) ? threeFaxRom->text() : QString();
    if (link.isEmpty() && spell.isEmpty() && fax.isEmpty()) return {};
    if (!fax.isEmpty() && machineSettings->values().siboRamKib == 256)
        return tr("3Fax requires at least 512 KiB of RAM.");
    if (!QDir().mkpath(sessions)) return tr("Couldn't create the machine storage folder. Free some space and try again.");
    auto stage = std::make_unique<QTemporaryDir>(sessions + "/.sibo-setup-XXXXXX");
    if (!stage->isValid()) return tr("Could not stage the SIBO accessory images.");
    if (const auto error = frondSessions::installSiboAccessories(stage->path(), link, spell, fax); !error.isEmpty()) return error;
    siboStage = std::move(stage);
    return {};
}

QString FirmwareDialog::storeSiboAccessories(const QString& folder) const {
    if (!siboStage || QDir().rename(siboStage->filePath("cards"), folder + "/cards")) return {};
    return tr("Could not save the SIBO accessory images.");
}

QString FirmwareDialog::storeZaurus(QString& path) {
    const auto name = frondSessions::freeName(sessions, frondFirmware::deviceName(stored));
    const auto prepared = zaurusStage->filePath(name + ".frond");
    if (const auto error = frondSessions::writePreferences(prepared, machineSettings->values()); !error.isEmpty())
        return error;
    QSaveFile marker(frondSessions::markerPath(prepared));
    const auto id = frondFirmware::deviceId(stored).toUtf8();
    if (!marker.open(QIODevice::WriteOnly) || marker.write(id) != id.size() || !marker.commit() ||
        !QDir().rename(zaurusStage->path(), frondSessions::machineDir(sessions, name)))
        return tr("Could not save the Zaurus machine.");
    path = frondSessions::filePath(sessions, name);
    return {};
}

namespace {
QString midiCore;
}
void setMidiPortsCore(const QString& core) { midiCore = core; }
void listMidiOutputPorts(QObject* context, std::function<void(const QStringList&)> done) {
    if (midiCore.isEmpty()) {
        done({});
        return;
    }
    auto* core = new QProcess(context);
    auto* timeout = new QTimer(core);
    timeout->setSingleShot(true);
    QObject::connect(timeout, &QTimer::timeout, core, [core] { core->kill(); });
    QObject::connect(core, &QProcess::finished, context, [core, done](int, QProcess::ExitStatus status) {
        QStringList ports;
        // "N: name" a line.
        if (status == QProcess::NormalExit)
            for (const auto& line : QString::fromUtf8(core->readAllStandardOutput()).split('\n')) {
                const int colon = line.indexOf(QStringLiteral(": "));
                bool number = false;
                if (colon > 0) line.left(colon).toUInt(&number);
                if (number) ports << line.mid(colon + 2).trimmed();
            }
        core->deleteLater();
        done(ports);
    });
    QObject::connect(core, &QProcess::errorOccurred, context, [core, done](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart) return;
        core->deleteLater();
        done({});
    });
    core->start(midiCore, {"--music-midi-ports"});
    // A first start of a newly installed core can take seconds on Windows while it's scanned.
    timeout->start(20000);
}

QString midiPortKey(const QString& name) {
    static const QRegularExpression clientPort(QStringLiteral("\\s+\\d+:\\d+$"));
    static const QRegularExpression bracketed(QStringLiteral("\\s*\\(\\d+(:\\d+)?\\)"));
    QString key = name;
    key.remove(clientPort);
    key.remove(bracketed);
    return key.trimmed().toLower();
}

MachineSettings::MachineSettings(const frondSessions::Preferences& prefs, bool automaticScale, QWidget* parent)
    : QWidget(parent), automaticScale(automaticScale), originalPreferences(prefs), controllerPrefs(prefs) {
    auto* layout = new QVBoxLayout(this);
    psionModelLabel = new QLabel(tr("Model"), this);
    psionModel = new QComboBox(this);
    psionModel->setObjectName("psionModel");
    psionModel->addItem(tr("Revo Plus"), QStringLiteral("revo-plus"));
    psionModel->addItem(tr("Diamond Mako"), QStringLiteral("mako"));
    psionModel->setCurrentIndex(prefs.mako ? 1 : 0);
    psionModel->setToolTip(tr("A running Revo takes the new model's locale at its next reset."));
    psionModelLabel->setBuddy(psionModel);
    auto* modelRow = new QHBoxLayout;
    modelRow->addWidget(psionModelLabel);
    modelRow->addWidget(psionModel, 1);
    osarisRamLabel = new QLabel(tr("RAM"), this);
    osarisRam = new QComboBox(this);
    osarisRam->setObjectName("osarisRam");
    for (int size : {4, 8, 16}) osarisRam->addItem(tr("%1 MiB").arg(size), size);
    osarisRam->setCurrentIndex(osarisRam->findData(prefs.osarisRamMib));
    osarisRamLabel->setBuddy(osarisRam);
    auto* ramRow = new QHBoxLayout;
    ramRow->addWidget(osarisRamLabel);
    ramRow->addWidget(osarisRam, 1);
    siboRamLabel = new QLabel(tr("RAM"), this);
    siboRam = new QComboBox(this);
    siboRam->setObjectName("siboRam");
    siboRam->addItem(tr("Default"), 0);
    for (int size : {128, 256, 512, 1024, 2048}) siboRam->addItem(tr("%1 KiB").arg(size), size);
    siboRam->setCurrentIndex(std::max(0, siboRam->findData(prefs.siboRamKib)));
    siboRamLabel->setBuddy(siboRam);
    ramRow->addWidget(siboRamLabel);
    ramRow->addWidget(siboRam, 1);
    series5RamLabel = new QLabel(tr("RAM"), this);
    series5Ram = new QComboBox(this);
    series5Ram->setObjectName("series5Ram");
    for (int size : {4, 8}) series5Ram->addItem(tr("%1 MiB").arg(size), size);
    series5Ram->setCurrentIndex(series5Ram->findData(prefs.series5RamMib));
    series5RamLabel->setBuddy(series5Ram);
    ramRow->addWidget(series5RamLabel);
    ramRow->addWidget(series5Ram, 1);
    geofoxRamLabel = new QLabel(tr("RAM"), this);
    geofoxRam = new QComboBox(this);
    geofoxRam->setObjectName("geofoxRam");
    for (int size : {4, 16}) geofoxRam->addItem(tr("%1 MiB").arg(size), size);
    geofoxRam->setCurrentIndex(geofoxRam->findData(prefs.geofoxRamMib));
    geofoxRamLabel->setBuddy(geofoxRam);
    ramRow->addWidget(geofoxRamLabel);
    ramRow->addWidget(geofoxRam, 1);
    geofoxKeyboardLabel = new QLabel(tr("Keyboard"), this);
    geofoxKeyboard = new QComboBox(this);
    geofoxKeyboard->setObjectName("geofoxKeyboard");
    geofoxKeyboard->addItem(tr("Automatic"), QString());
    geofoxKeyboard->addItem(tr("UK"), QStringLiteral("uk"));
    geofoxKeyboard->addItem(tr("US"), QStringLiteral("us"));
    geofoxKeyboard->setCurrentIndex(geofoxKeyboard->findData(prefs.geofoxKeyboard));
    geofoxKeyboard->setToolTip(tr("Applies at the next reset"));
    geofoxKeyboardLabel->setBuddy(geofoxKeyboard);
    modelRow->addWidget(geofoxKeyboardLabel);
    modelRow->addWidget(geofoxKeyboard, 1);
    strongArmRam = new QComboBox(this);
    strongArmRam->setObjectName("strongArmRam");
    strongArmRam->addItem(tr("Default"), 0);
    strongArmRamLabel = new QLabel(tr("RAM"), this);
    strongArmRamLabel->setBuddy(strongArmRam);
    ramRow->addWidget(strongArmRamLabel);
    ramRow->addWidget(strongArmRam, 1);
    // RAM and the netPad's case sit in their own group, shown only for the devices that have those choices.
    deviceGroup = new QGroupBox(tr("Device"), this);
    auto* deviceLayout = new QVBoxLayout(deviceGroup);
    deviceLayout->addLayout(ramRow);
    netPadSettings = new QWidget(deviceGroup);
    auto* netPadForm = new QFormLayout(netPadSettings);
    netPadForm->setContentsMargins(0, 0, 0, 0);
    netPadPanel = new QComboBox(netPadSettings);
    netPadPanel->setObjectName("netPadPanel");
    netPadPanel->addItems({tr("Reflective"), tr("Transflective")});
    netPadPanel->setCurrentIndex(prefs.netPadTransflective ? 1 : 0);
    netPadForm->addRow(tr("Panel type"), netPadPanel);
    netPadOrientation = new QComboBox(netPadSettings);
    netPadOrientation->setObjectName("netPadOrientation");
    netPadOrientation->addItems({tr("Landscape"), tr("Portrait")});
    netPadOrientation->setCurrentIndex(prefs.netPadPortrait ? 1 : 0);
    netPadForm->addRow(tr("Case orientation"), netPadOrientation);
    connect(netPadOrientation, &QComboBox::currentIndexChanged, this, [this] { setDevice(device); });
    deviceLayout->addWidget(netPadSettings);
    deviceGroup->setVisible(false);
    layout->addWidget(deviceGroup);
    workaboutSettings = new QWidget(this);
    auto* workaboutForm = new QFormLayout(workaboutSettings);
    workaboutForm->setContentsMargins(0, 0, 0, 0);
    workaboutSerial = new QComboBox(workaboutSettings);
    workaboutSerial->addItem(tr("Default"), QString());
    workaboutSerial->addItem(tr("LIF dock (C)"), "dock");
    workaboutSerial->addItem(tr("RS-232 (A)"), "a");
    workaboutSerial->addItem(tr("Second expansion port"), "b");
    if (prefs.workaboutSerial == "laser") workaboutSerial->addItem(tr("LIF dock and integrated laser"), "laser");
    workaboutSerial->setCurrentIndex(std::max(0, workaboutSerial->findData(prefs.workaboutSerial)));
    workaboutBattery = new QComboBox(workaboutSettings);
    workaboutBattery->addItem(tr("AA alkaline cells"), false);
    workaboutBattery->addItem(tr("NiCd pack"), true);
    workaboutBattery->setCurrentIndex(prefs.workaboutNicd ? 1 : 0);
    workaboutForm->addRow(tr("Serial connector"), workaboutSerial);
    workaboutForm->addRow(tr("Main battery"), workaboutBattery);
    layout->addWidget(workaboutSettings);
    sienaSettings = new QWidget(this);
    auto* sienaForm = new QFormLayout(sienaSettings);
    sienaForm->setContentsMargins(0, 0, 0, 0);
    sienaLanguage = new QComboBox(sienaSettings);
    sienaLanguage->addItem(tr("English (UK)"), QString());
    sienaLanguage->addItem(tr("English (US)"), "us");
    sienaLanguage->addItem(tr("Swedish"), "swedish");
    sienaLanguage->addItem(tr("Spanish"), "spanish");
    sienaLanguage->setCurrentIndex(std::max(0, sienaLanguage->findData(prefs.sienaLanguage)));
    sienaForm->addRow(tr("Language"), sienaLanguage);
    layout->addWidget(sienaSettings);
    romLanguageSettings = new QWidget(this);
    auto* romLanguageForm = new QFormLayout(romLanguageSettings);
    romLanguageForm->setContentsMargins(0, 0, 0, 0);
    romLanguage = new QComboBox(romLanguageSettings);
    romLanguage->setObjectName("romLanguage");
    romLanguage->addItem(tr("Original"), QString());
    romLanguage->addItem(tr("English"), "english");
    romLanguage->setCurrentIndex(std::max(0, romLanguage->findData(prefs.romLanguage)));
    romLanguageForm->addRow(tr("Language"), romLanguage);
    romLanguageNote = new QLabel(tr("A change takes effect at the next hard reset."), romLanguageSettings);
    romLanguageNote->setWordWrap(true);
    romLanguageForm->addRow(romLanguageNote);
    layout->addWidget(romLanguageSettings);
    auto* display = new QGroupBox(tr("Display"), this);
    auto* displayLayout = new QVBoxLayout(display);
    displayLayout->addLayout(modelRow);
    scaleLabel = new QLabel(display);
    windowScale = new SizeBox(display);
    windowScale->setObjectName("windowScale");
    scaleLabel->setText(tr("Size"));
    smoothLcd = new QCheckBox(tr("Smooth pixels"), display);
    smoothLcd->setObjectName("smoothLcd");
    showMips = new QCheckBox(tr("Show CPU speed"), display);
    showMips->setObjectName("showMips");
    contrastLabel = new QLabel(display);
    contrast = new QSlider(Qt::Horizontal, display);
    contrast->setObjectName("contrast");
    contrast->setRange(0, 100);
    contrast->setPageStep(10);
    contrastLabel->setBuddy(contrast);

    showKeyboard = new QCheckBox(tr("Show keyboard"), display);
    showKeyboard->setObjectName("showKeyboard");
    screenOnly = new QCheckBox(tr("Screen only"), display);
    screenOnly->setObjectName("screenOnly");
    screenOnly->setChecked(prefs.screenOnly);
    connect(screenOnly, &QCheckBox::toggled, this, [this](bool screen) {
        showKeyboard->setDisabled(screen && !frondFirmware::hasSlider(device));
    });
    touchControlsLabel = new QLabel(tr("Touch controls"), display);
    touchControls = new QComboBox(display);
    touchControls->setObjectName("touchControls");
    touchControls->addItem(tr("App setting"), QString());
    for (const auto* value : {"show", "hide", "controller"})
        touchControls->addItem(frondSessions::touchControlsLabel(QString::fromLatin1(value)), QString::fromLatin1(value));
    touchControls->setCurrentIndex(std::max(0, touchControls->findData(prefs.touchControls)));
    touchControlsLabel->setBuddy(touchControls);
    barModeLabel = new QLabel(tr("Top bar"), display);
    barMode = new QComboBox(display);
    barMode->setObjectName("barMode");
    barMode->addItem(tr("Auto-hide"), "autohide");
    barMode->addItem(tr("Own space"), "space");
    barMode->setCurrentIndex(std::max(0, barMode->findData(prefs.barMode)));
    barModeLabel->setBuddy(barMode);
    // The bar only floats over the Palm where the Palm sits in Frond's window.
    for (QWidget* w : {static_cast<QWidget*>(barModeLabel), static_cast<QWidget*>(barMode)})
        w->setVisible(runningRules::embedPossible(QGuiApplication::platformName(), qEnvironmentVariableIsSet("FROND_TRY_EMBED")));
    jogControlsLabel = new QLabel(tr("Jog controls"), display);
    jogControls = new QComboBox(display);
    jogControls->setObjectName("jogControls");
    for (auto jog : {frondSessions::JogControls::hidden, frondSessions::JogControls::screen, frondSessions::JogControls::keyboard})
        jogControls->addItem(frondSessions::jogControlsLabel(jog, false), int(jog));
    jogControlsLabel->setBuddy(jogControls);
    showKeyboard->setChecked(prefs.showKeyboard);
    connect(showKeyboard, &QCheckBox::toggled, this, [this] {
        if (deviceTypeIsPsionStrongArm5(int(device))) setDevice(device);
    });
    jogControls->setCurrentIndex(jogControls->findData(int(prefs.jogControls)));
    jogLandscapeLabel = new QLabel(tr("Jog in landscape"), display);
    jogLandscape = new QComboBox(display);
    jogLandscape->setObjectName("jogLandscape");
    for (auto jog : {frondSessions::JogLandscape::hidden, frondSessions::JogLandscape::beside,
                     frondSessions::JogLandscape::under, frondSessions::JogLandscape::over})
        jogLandscape->addItem(frondSessions::jogLandscapeLabel(jog), int(jog));
    jogLandscapeLabel->setBuddy(jogLandscape);
    jogLandscape->setCurrentIndex(jogLandscape->findData(int(prefs.jogLandscape)));
    danaView = new DanaViewControls(display);
    danaView->setValues(prefs.danaView);
    displayLayout->addWidget(danaView);
    displayLayout->addWidget(scaleLabel);
    displayLayout->addWidget(windowScale);
    displayLayout->addWidget(smoothLcd);
    displayLayout->addWidget(showMips);
    displayLayout->addWidget(contrastLabel);
    displayLayout->addWidget(contrast);
    auto* barModeRow = new QHBoxLayout;
    barModeRow->addWidget(barModeLabel);
    barModeRow->addWidget(barMode, 1);
    displayLayout->addLayout(barModeRow);
    auto* touchRow = new QHBoxLayout;
    touchRow->addWidget(touchControlsLabel);
    touchRow->addWidget(touchControls, 1);
    displayLayout->addLayout(touchRow);
    displayLayout->addWidget(screenOnly);
    displayLayout->addWidget(showKeyboard);
    auto* jogRow = new QHBoxLayout;
    jogRow->addWidget(jogControlsLabel);
    jogRow->addWidget(jogControls, 1);
    displayLayout->addLayout(jogRow);
    auto* jogLandscapeRow = new QHBoxLayout;
    jogLandscapeRow->addWidget(jogLandscapeLabel);
    jogLandscapeRow->addWidget(jogLandscape, 1);
    displayLayout->addLayout(jogLandscapeRow);
    displayLayout->addWidget(cliePendingRow(display, "nokiaPendingDisplay"));
    layout->addWidget(display);
    auto* sound = new QGroupBox(tr("Audio"), this);
    auto* soundLayout = new QVBoxLayout(sound);
    audio = new QCheckBox(tr("Sound"), sound);
    audio->setObjectName("audio");
    fastAudio = new QCheckBox(tr("Low-latency audio"), sound);
    fastAudio->setObjectName("fastAudio");
    soundLayout->addWidget(audio);
    headphonesIn = new QCheckBox(tr("Headphones in"), sound);
    headphonesIn->setObjectName("headphonesIn");
    soundLayout->addWidget(headphonesIn);
    soundLayout->addWidget(cliePendingRow(sound, "cliePendingAudio"));
    soundLayout->addWidget(fastAudio);
    audioNote = new QLabel(sound);
    audioNote->setObjectName("audioNote");
    audioNote->setEnabled(false);
    audioNote->setWordWrap(true);
    soundLayout->addWidget(audioNote);
    rumble = new QCheckBox(tr("Rumble"), sound);
    rumble->setObjectName("rumble");
    soundLayout->addWidget(rumble);
    musicOutputLabel = new QLabel(tr("Music output"), sound);
    musicOutput = new QComboBox(sound);
    musicOutput->setObjectName("musicOutput");
    musicOutput->addItem(tr("Built-in FM Synth"), "fm");
    musicOutput->addItem(tr("SoundFont"), "soundfont");
    musicOutput->addItem(tr("MIDI device"), "midi");
    musicOutput->setCurrentIndex(std::max(0, musicOutput->findData(prefs.musicOutput)));
    musicOutputLabel->setBuddy(musicOutput);
    auto* musicRow = new QHBoxLayout;
    musicRow->addWidget(musicOutputLabel);
    musicRow->addWidget(musicOutput, 1);
    soundLayout->addLayout(musicRow);
    soundFontRow = new QWidget(sound);
    auto* soundFontLayout = new QHBoxLayout(soundFontRow);
    soundFontLayout->setContentsMargins(0, 0, 0, 0);
    soundFont = new QLineEdit(prefs.soundFont, soundFontRow);
    soundFont->setObjectName("soundFont");
    soundFont->setPlaceholderText(tr("SoundFont file (.sf2)"));
    soundFontChoose = new QPushButton(tr("Choose…"), soundFontRow);
    soundFontChoose->setObjectName("soundFontChoose");
    soundFontLayout->addWidget(soundFont, 1);
    soundFontLayout->addWidget(soundFontChoose);
    soundLayout->addWidget(soundFontRow);
    connect(soundFontChoose, &QPushButton::clicked, this, [this] {
        const auto file = QFileDialog::getOpenFileName(this, tr("Choose a SoundFont"), QFileInfo(soundFont->text()).absolutePath(),
                                                       tr("SoundFont (*.sf2);;All files (*)"));
        if (!file.isEmpty()) soundFont->setText(file);
    });
    midiPortRow = new QWidget(sound);
    auto* midiLayout = new QHBoxLayout(midiPortRow);
    midiLayout->setContentsMargins(0, 0, 0, 0);
    midiPort = new QComboBox(midiPortRow);
    midiPort->setObjectName("midiPort");
    // Filled from the core when MIDI device is first shown; the saved port stays chosen meanwhile.
    if (!prefs.midiOutPort.isEmpty()) midiPort->addItem(prefs.midiOutPort == "virtual" ? tr("Frond's own port") : prefs.midiOutPort, prefs.midiOutPort);
    midiLayout->addWidget(midiPort, 1);
    soundLayout->addWidget(midiPortRow);
    connect(musicOutput, &QComboBox::currentIndexChanged, this, [this] { showMusic(); });
    showMusic();
    layout->addWidget(sound);
    controllerGroup = new QGroupBox(tr("Game controller"), this);
    auto* controllerLayout = new QHBoxLayout(controllerGroup);
    auto* controls = new QPushButton(tr("Controls…"), controllerGroup);
    controls->setObjectName("machineControls");
    controllerLayout->addWidget(controls);
    controllerLayout->addStretch();
    connect(controls, &QPushButton::clicked, this, [this] {
        if (device == Device::automatic) return;
        const auto& profile = frondFirmware::profile(device);
        ControlsDialog dialog(profile, controllerMapFor(controllerPrefs, profile), this);
        connect(&dialog, &ControlsDialog::changed, this, [this](const ControllerMap& map, bool defaults) {
            controllerPrefs.controllerMapSet = !defaults;
            controllerPrefs.controllerMap = defaults ? QString() : QString::fromStdString(map.encode());
        });
        dialog.setCopySources(controlsSources);
        dialog.exec();
    });
    layout->addWidget(controllerGroup);
    auto* batteryGroup = new QGroupBox(tr("Battery"), this);
    auto* batteryLayout = new QVBoxLayout(batteryGroup);
    batteryMode = new QComboBox(batteryGroup);
    batteryMode->setObjectName("batteryMode");
    batteryMode->addItem(tr("Maximum"), "max");
    batteryMode->addItem(tr("Set level"), "level");
    batteryMode->addItem(tr("Computer battery"), "host");
    batteryMode->setCurrentIndex(std::max(0, batteryMode->findData(prefs.batteryMode)));
    batteryLevelLabel = new QLabel(batteryGroup);
    batteryLevel = new QSlider(Qt::Horizontal, batteryGroup);
    batteryLevel->setObjectName("batteryLevel");
    batteryLevel->setRange(0, 100);
    batteryLevel->setPageStep(10);
    batteryLevel->setValue(prefs.batteryLevel);
    batteryCharging = new QCheckBox(tr("Charging"), batteryGroup);
    batteryCharging->setObjectName("batteryCharging");
    batteryCharging->setChecked(prefs.batteryCharging);
    batteryLayout->addWidget(batteryMode);
    batteryLayout->addWidget(batteryLevelLabel);
    batteryLayout->addWidget(batteryLevel);
    batteryLayout->addWidget(batteryCharging);
    auto batteryShow = [this] {
        const auto mode = batteryMode->currentData().toString();
        batteryLevelLabel->setText(tr("Level: %1").arg(batteryLevel->value()));
        batteryLevelLabel->setVisible(mode == "level");
        batteryLevel->setVisible(mode == "level");
        batteryCharging->setVisible(mode != "host");
    };
    connect(batteryMode, &QComboBox::currentIndexChanged, this, batteryShow);
    connect(batteryLevel, &QSlider::valueChanged, this, batteryShow);
    batteryShow();
    layout->addWidget(batteryGroup);
    mdeSettings = new QGroupBox(tr("Device Emulator"), this);
    auto* mdeMainForm = new QFormLayout(mdeSettings);
    auto* mdeForm = mdeMainForm;
    // Developer choices (network adapter, ActiveSync, serial ports, cellular) go in this group.
    auto* mdeAdvanced = new QGroupBox(tr("Advanced"), mdeSettings);
    auto* mdeAdvancedForm = new QFormLayout(mdeAdvanced);
    mdeImageLabel = new QLabel(mdeSettings);
    mdeForm->addRow(mdeImageLabel);
    const auto choice = [&](const QString& label, const QList<QPair<QString, QString>>& choices,
                            const QString& selected) {
        auto* box = new QComboBox(mdeSettings);
        for (const auto& [text, value] : choices) box->addItem(text, value);
        box->setCurrentIndex(std::max(0, box->findData(selected)));
        mdeForm->addRow(label, box);
        return box;
    };
    const auto line = [&](const QString& label, const QString& value) {
        auto* field = new QLineEdit(value, mdeSettings);
        mdeForm->addRow(label, field);
        return field;
    };
    mdeRam = choice(tr("RAM"), {{tr("Image default"), "0"}, {"64 MiB", "64"},
                                {"128 MiB", "128"}, {"256 MiB", "256"}}, QString::number(prefs.mdeRamMib));
    // WM5 and WM 6.x Storage; 0 keeps the image's 32 MiB.
    mdeStorage = choice(tr("Storage"), {{"32 MiB", "0"}, {"64 MiB", "64"}, {"128 MiB", "128"}},
                        QString::number(prefs.mdeStorageMib));
    mdeStorageNote = new QLabel(tr("Only 2 MiB of storage with 64 MiB of RAM"), mdeSettings);
    mdeForm->addRow(QString(), mdeStorageNote);
    connect(mdeRam, &QComboBox::currentIndexChanged, this, [this] { updateMdeStorage(); });
    // An image with no profile: the screen and keys it gets, set when the machine is made.
    QList<QPair<QString, QString>> screens;
    for (const auto& size : deviceEmulator::CustomScreenSizes())
        screens.append({QStringLiteral("%1 × %2").arg(size.width).arg(size.height),
                        QStringLiteral("%1x%2").arg(size.width).arg(size.height)});
    mdeScreen = choice(tr("Screen"), screens, prefs.mdeScreen.isEmpty() ? QStringLiteral("240x320") : prefs.mdeScreen);
    mdeEdition = choice(tr("Keys"), {{tr("Pocket PC"), "pocketpc"}, {tr("Smartphone"), "smartphone"}},
                        prefs.mdeEdition.isEmpty() ? QStringLiteral("pocketpc") : prefs.mdeEdition);
    mdeBar = choice(tr("Button bar"), {{tr("Phone"), "phone"}, {tr("Four buttons"), "numbered"},
                                       {tr("Four buttons, soft keys below"), "numbered-below"}}, prefs.mdeBar);
    connect(mdeEdition, &QComboBox::currentIndexChanged, this, [this] { setMdeImage(mdeImage); });
    mdeForm = mdeMainForm;
    mdeFolder = new QLineEdit(prefs.mdeFolder, mdeSettings);
    auto* folderRow = new QHBoxLayout;
    folderRow->addWidget(mdeFolder);
    auto* chooseFolder = new QPushButton(tr("Choose folder…"), mdeSettings);
    folderRow->addWidget(chooseFolder);
    mdeForm->addRow(tr("Folder share"), folderRow);
    connect(chooseFolder, &QPushButton::clicked, this, [this] {
        const auto path = QFileDialog::getExistingDirectory(this, tr("Folder share"), mdeFolder->text());
        if (!path.isEmpty()) mdeFolder->setText(path);
    });
    mdeForm = mdeAdvancedForm;
    mdeNetwork = choice(tr("Network adapter"), {{tr("Off"), "off"}, {"CS8900", "cs8900"},
                                                {"NE2000", "ne2000"}}, prefs.mdeNetwork);
    mdeSync = choice(tr("ActiveSync"), {{tr("Off"), "off"}, {"DMA", "dma"}, {"COM1", "serial"}}, prefs.mdeSync);
    const auto mdeSerial = [&](const QString& label, const QString& value, int port, bool activeSync,
                            QSpinBox*& spin) {
        auto* box = new QComboBox(mdeSettings);
        box->addItem(tr("Off"), "off");
        if (activeSync) box->addItem(tr("ActiveSync"), "activesync");
        box->addItem(tr("Terminal (PTY)"), "pty");
        box->addItem(tr("Wait for a peer"), "tcp");
        if (value.startsWith("unix:") && value.size() > 5) box->addItem(tr("Unix socket (%1)").arg(value.mid(5)), value);
        spin = new QSpinBox(mdeSettings);
        spin->setRange(1, 65535);
        spin->setPrefix(tr("Port "));
        const bool tcp = value.startsWith("tcp:") && value.mid(4).toInt() >= 1 && value.mid(4).toInt() <= 65535;
        spin->setValue(tcp ? value.mid(4).toInt() : port);
        box->setCurrentIndex(std::max(0, box->findData(tcp ? QString("tcp") : value)));
        spin->setVisible(box->currentData() == "tcp");
        auto* field = spin;
        connect(box, &QComboBox::currentIndexChanged, this, [box, field] { field->setVisible(box->currentData() == "tcp"); });
        auto* row = new QWidget(mdeSettings);
        auto* rowLayout = new QHBoxLayout(row);
        rowLayout->setContentsMargins(0, 0, 0, 0);
        rowLayout->addWidget(box, 1);
        rowLayout->addWidget(spin);
        mdeForm->addRow(label, row);
        return box;
    };
    mdeCom1 = mdeSerial("COM1", prefs.mdeSync == "serial" ? QString("activesync") : prefs.mdeCom1, 7000, true, mdeCom1Port);
    mdeCom2 = mdeSerial("COM2", prefs.mdeCom2, 7001, false, mdeCom2Port);
    mdeCom3 = mdeSerial("COM3", prefs.mdeCom3, 7003, false, mdeCom3Port);
    mdeInfrared = mdeSerial(tr("Infrared"), prefs.mdeInfrared, 7002, false, mdeInfraredPort);
#ifdef Q_OS_WIN
    for (auto* box : {mdeCom1, mdeCom2, mdeCom3, mdeInfrared}) {
        auto* model = qobject_cast<QStandardItemModel*>(box->model());
        for (int i = 0; model && i < box->count(); ++i)
            if (box->itemData(i) != "off") model->item(i)->setEnabled(false);
        box->setToolTip(tr("Host serial isn't available on Windows yet"));
    }
#endif
    mdeCellular = new QComboBox(mdeSettings);
    mdeCellular->addItem(tr("Off"), "off");
    mdeCellular->addItem(tr("Local"), "local");
    mdeCellular->addItem(tr("Linked"), "linked");
    mdeCellularLocal = new QSpinBox(mdeSettings);
    mdeCellularPeer = new QSpinBox(mdeSettings);
    int linkedLocal = 7010, linkedPeer = 7011;
    {
        const auto parts = prefs.mdeCellular.split(':');
        bool okLocal = false, okPeer = false;
        const int l = parts.size() == 2 ? parts[0].toInt(&okLocal) : 0, p = parts.size() == 2 ? parts[1].toInt(&okPeer) : 0;
        if (okLocal && okPeer && l >= 1 && l <= 65535 && p >= 1 && p <= 65535 && l != p) {
            linkedLocal = l;
            linkedPeer = p;
            mdeCellular->setCurrentIndex(2);
        } else if (prefs.mdeCellular == "local") {
            mdeCellular->setCurrentIndex(1);
        }
    }
    for (auto* spin : {mdeCellularLocal, mdeCellularPeer}) spin->setRange(1, 65535);
    mdeCellularLocal->setPrefix(tr("Local "));
    mdeCellularPeer->setPrefix(tr("Peer "));
    mdeCellularLocal->setValue(linkedLocal);
    mdeCellularPeer->setValue(linkedPeer);
    auto* cellularRow = new QWidget(mdeSettings);
    auto* cellularLayout = new QHBoxLayout(cellularRow);
    cellularLayout->setContentsMargins(0, 0, 0, 0);
    cellularLayout->addWidget(mdeCellular, 1);
    cellularLayout->addWidget(mdeCellularLocal);
    cellularLayout->addWidget(mdeCellularPeer);
    mdeForm->addRow(tr("Cellular radio"), cellularRow);
    mdeCellularLocal->setVisible(mdeCellular->currentIndex() == 2);
    mdeCellularPeer->setVisible(mdeCellular->currentIndex() == 2);
    connect(mdeCellular, &QComboBox::currentIndexChanged, this, [this] {
        mdeCellularLocal->setVisible(mdeCellular->currentData() == "linked");
        mdeCellularPeer->setVisible(mdeCellular->currentData() == "linked");
    });
    // The two linked ports differ: the one just edited wins and the other moves along.
    connect(mdeCellularLocal, &QSpinBox::valueChanged, this, [this](int value) {
        if (mdeCellularPeer->value() == value) mdeCellularPeer->setValue(value == 65535 ? 65534 : value + 1);
    });
    connect(mdeCellularPeer, &QSpinBox::valueChanged, this, [this](int value) {
        if (mdeCellularLocal->value() == value) mdeCellularLocal->setValue(value == 65535 ? 65534 : value + 1);
    });
    mdeForm = mdeMainForm;
    mdeSpeakerphone = new QCheckBox(tr("Speakerphone"), mdeSettings);
    mdeSpeakerphone->setChecked(prefs.mdeAudioRoute & frondAudio::HostAudio::speakerphone);
    mdeForm->addRow(mdeSpeakerphone);
    for (const auto& item : {qMakePair(tr("Bluetooth"), QString::fromLatin1(deviceImageReason5)),
                             qMakePair(tr("MMS"), QString::fromLatin1(deviceImageReason5))}) {
        auto* label = new QLabel(item.first, mdeSettings);
        label->setToolTip(item.second);
        label->setEnabled(false);
        mdeForm->addRow(label, new QLabel(item.second, mdeSettings));
    }
    mdeForm->addRow(mdeAdvanced);
    connect(mdeCellular, &QComboBox::currentIndexChanged, this, [this] { setMdeImage(mdeImage); });
    // COM1's ActiveSync choice and the ActiveSync row show the same state.
    connect(mdeSync, &QComboBox::currentIndexChanged, this, [this] {
        const QSignalBlocker block(mdeCom1);
        if (mdeSync->currentData() == "serial") mdeCom1->setCurrentIndex(mdeCom1->findData("activesync"));
        else if (mdeCom1->currentData() == "activesync") mdeCom1->setCurrentIndex(0);
        mdeCom1Port->setVisible(mdeCom1->currentData() == "tcp");
        setMdeImage(mdeImage);
    });
    connect(mdeCom1, &QComboBox::currentIndexChanged, this, [this] {
        const QSignalBlocker block(mdeSync);
        if (mdeCom1->currentData() == "activesync") mdeSync->setCurrentIndex(mdeSync->findData("serial"));
        else if (mdeSync->currentData() == "serial") mdeSync->setCurrentIndex(0);
        setMdeImage(mdeImage);
    });
    connect(mdeInfrared, &QComboBox::currentIndexChanged, this, [this] { setMdeImage(mdeImage); });
    setMdeImage(prefs.mdeImage);
    mdeScroll = new QScrollArea(this);
    mdeScroll->setWidget(mdeSettings);
    mdeScroll->setWidgetResizable(true);
    mdeScroll->setFrameShape(QFrame::NoFrame);
    mdeScroll->setMinimumHeight(265);
    mdeScroll->setMaximumHeight(360);
    mdeScroll->hide();
    layout->addWidget(mdeScroll);
    auto* speedBox = new QGroupBox(tr("Speed"), this);
    speedGroup = speedBox;
    auto* speedLayout = new QVBoxLayout(speedBox);
    auto* speedRow = new QHBoxLayout;
    speedLabel = new QLabel(tr("Speed"), speedBox);
    speed = new QComboBox(speedBox);
    speed->setObjectName("speed");
    chosenSpeed = frondSessions::speedName(prefs);
    fillSpeedBox(speed, false, chosenSpeed);
    connect(speed, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { chosenSpeed = speed->currentData().toString(); });
    speedLabel->setBuddy(speed);
    speedRow->addWidget(speedLabel);
    speedRow->addWidget(speed, 1);
    speedLayout->addLayout(speedRow);
    auto* engineRow = new QHBoxLayout;
    engineLabel = new QLabel(tr("Engine"), speedBox);
    engine = new QComboBox(speedBox);
    engine->setObjectName("engine");
    engine->addItem(tr("Exact"), false);
    engine->setItemData(0, tr("Matches the real device's timing."), Qt::ToolTipRole);
    engine->addItem(tr("Fast"), true);
    engine->setItemData(1, tr("Faster; timing can differ a little from the real device."), Qt::ToolTipRole);
    engine->setCurrentIndex(prefs.fastEngine ? 1 : 0);
    engineLabel->setBuddy(engine);
    engineRow->addWidget(engineLabel);
    engineRow->addWidget(engine, 1);
    speedLayout->addLayout(engineRow);
    directStick = new QCheckBox(tr("Direct stick"), speedBox);
    directStick->setObjectName("directStick");
    directStick->setChecked(prefs.directStick);
    speedLayout->addWidget(directStick);
    hostGpu3d = new QCheckBox(tr("Host GPU 3D"), speedBox);
    hostGpu3d->setObjectName("hostGpu3d");
    hostGpu3d->setChecked(prefs.hostGpu3d);
    speedLayout->addWidget(hostGpu3d);
    connect(engine, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this] {
                directStick->setEnabled(engine->currentData().toBool());
                directStick->setText(directStick->isEnabled() ? tr("Direct stick") : tr("Direct stick (Needs the Fast engine)"));
                hostGpu3d->setEnabled(engine->currentData().toBool());
                hostGpu3d->setText(hostGpu3d->isEnabled() ? tr("Host GPU 3D") : tr("Host GPU 3D (Needs the Fast engine)"));
            });
    {
        // Speed and Engine start at the same x.
        const int labelWidth = std::max(speedLabel->sizeHint().width(), engineLabel->sizeHint().width());
        speedLabel->setMinimumWidth(labelWidth);
        engineLabel->setMinimumWidth(labelWidth);
    }
    layout->addWidget(speedBox);
    peripherals = new QGroupBox(tr("Connections"), this);
    auto* peripheralsLayout = new QGridLayout(peripherals);
    // One row per peripheral: the local choices, then the connections, and a port for Wait for a peer.
    auto row = [&](int at, const QString& title, const QString& name, const QString& value, int port,
                   QLabel*& label, QComboBox*& combo, QSpinBox*& spin) {
        label = new QLabel(title, peripherals);
        combo = new QComboBox(peripherals);
        combo->setObjectName(name);
        combo->addItem(tr("Off"), "off");
        combo->addItem(tr("Terminal (PTY)"), "pty");
        combo->addItem(tr("Wait for a peer"), "tcp");
        frondLink::addConnectionChoices(combo, value);
        spin = new QSpinBox(peripherals);
        spin->setObjectName(name + "Port");
        spin->setRange(1, 65535);
        spin->setPrefix(tr("Port "));
        spin->setValue(value.startsWith("tcp:") ? value.mid(4).toInt() : port);
        combo->setCurrentIndex(std::max(0, combo->findData(value.startsWith("tcp:") ? QString("tcp") : value)));
        label->setBuddy(combo);
        peripheralsLayout->addWidget(label, at, 0);
        peripheralsLayout->addWidget(combo, at, 1);
        peripheralsLayout->addWidget(spin, at, 2);
        auto* box = combo; auto* field = spin;
        connect(combo, &QComboBox::currentIndexChanged, this, [box, field] { field->setVisible(box->currentData() == "tcp"); });
        spin->setVisible(combo->currentData() == "tcp");
    };
    row(0, tr("Infrared"), "machineInfrared", prefs.infrared, 5030, infraredLabel, infrared, infraredPort);
    infrared->addItem(tr("Unix socket"), "unix");
    infraredUnix = new QLineEdit(prefs.infrared.startsWith("unix:") ? prefs.infrared.mid(5) : QString(), peripherals);
    infraredUnix->setObjectName("machineInfraredUnix");
    infraredUnix->setPlaceholderText(tr("Absolute socket path"));
    peripheralsLayout->addWidget(infraredUnix, 0, 2);
    connect(infrared, &QComboBox::currentIndexChanged, this, [this] { infraredUnix->setVisible(infrared->currentData() == "unix"); });
    row(1, tr("Serial port"), "machineSerial", prefs.serial, 5023, serialLabel, serial, serialPort);
    infrared->insertItem(infrared->findData("tcp") + 1, tr("Printer"), "printer");
    infrared->setCurrentIndex(std::max(0, infrared->findData(prefs.infrared.startsWith("tcp:") || prefs.infrared.startsWith("unix:")
        ? prefs.infrared.section(':', 0, 0) : prefs.infrared)));
    if (prefs.infrared == "phone") { frondLink::setPhoneChoice(infrared, true); infrared->setCurrentIndex(infrared->findData("phone")); }
    if (prefs.serial == "modem") { frondLink::setModemChoice(serial, true); serial->setCurrentIndex(serial->findData("modem")); }
    if (prefs.serial == "printer") { frondLink::setPrinterChoice(serial, true); serial->setCurrentIndex(serial->findData("printer")); }
    if (prefs.serial == "plp-printer") { frondLink::setPcPrinterChoice(serial, true); serial->setCurrentIndex(serial->findData("plp-printer")); }
    if (prefs.serial == "ppp") { frondLink::setPppChoice(serial, true); serial->setCurrentIndex(serial->findData("ppp")); }
    if (prefs.serial == "keyboard") { frondLink::setKeyboardChoice(serial, true, true); serial->setCurrentIndex(serial->findData("keyboard")); }
    if (prefs.serial == "localtalk") {
        serial->addItem(frondLink::localTalkTitle(), "localtalk");
        serial->setCurrentIndex(serial->findData("localtalk"));
    }
    bluetoothLabel = new QLabel(tr("Bluetooth"), peripherals);
    bluetooth = new QComboBox(peripherals);
    bluetooth->setObjectName("machineBluetooth");
    bluetooth->addItem(tr("Off"), "off");
    bluetooth->addItem(tr("This Frond"), "radio");
    bluetooth->addItem(tr("Mobile phone"), "phone");
    bluetooth->addItem(tr("Controller socket"), "socket");
    frondLink::addConnectionChoices(bluetooth, prefs.bluetooth, false);
    bluetooth->setCurrentIndex(std::max(0, bluetooth->findData(prefs.bluetooth.startsWith("socket:") ? QString("socket") : prefs.bluetooth)));
    bluetoothSocket = new QLineEdit(prefs.bluetooth.startsWith("socket:") ? prefs.bluetooth.mid(7) : QString(), peripherals);
    bluetoothSocket->setObjectName("machineBluetoothSocket");
    bluetoothSocket->setPlaceholderText(tr("Absolute controller socket path"));
    bluetoothLabel->setBuddy(bluetooth);
    peripheralsLayout->addWidget(bluetoothLabel, 2, 0);
    peripheralsLayout->addWidget(bluetooth, 2, 1);
    peripheralsLayout->addWidget(bluetoothSocket, 3, 1, 1, 2);
    connect(bluetooth, &QComboBox::currentIndexChanged, this, [this] { bluetoothSocket->setVisible(bluetooth->currentData() == "socket"); });
    bluetoothSocket->setVisible(bluetooth->currentData() == "socket");
    networkLabel = new QLabel(tr("Network"), peripherals);
    network = new QComboBox(peripherals);
    network->setObjectName("machineNetwork");
    networkLabel->setBuddy(network);
    peripheralsLayout->addWidget(networkLabel, 4, 0);
    peripheralsLayout->addWidget(network, 4, 1);
    networkLabel->setVisible(false);
    network->setVisible(false);
    wifiSecurity = new QComboBox(peripherals);
    wifiSecurity->setObjectName("machineWifiSecurity");
    wifiLabel = new QLabel(tr("Wi-Fi security"), peripherals);
    wifiLabel->setBuddy(wifiSecurity);
    wifiPassword = new QLabel(peripherals);
    peripheralsLayout->addWidget(wifiLabel, 5, 0);
    peripheralsLayout->addWidget(wifiSecurity, 5, 1);
    peripheralsLayout->addWidget(wifiPassword, 5, 2);
    connect(network, qOverload<int>(&QComboBox::currentIndexChanged), this, &MachineSettings::showWifiSecurity);
    connect(wifiSecurity, qOverload<int>(&QComboBox::currentIndexChanged), this, &MachineSettings::showWifiSecurity);
    nokiaPhonePeerLabel = new QLabel(tr("Phone peer"), peripherals);
    nokiaPhonePeer = new QComboBox(peripherals);
    nokiaPhonePeer->setObjectName("machineNokiaPhonePeer");
    nokiaPhonePeer->addItem(tr("Off"), false);
    nokiaPhonePeer->addItem(tr("Frond test phone"), true);
    nokiaPhonePeer->setCurrentIndex(prefs.nokiaTestPhone ? 1 : 0);
    nokiaPhonePeerLabel->setBuddy(nokiaPhonePeer);
    peripheralsLayout->addWidget(nokiaPhonePeerLabel, 10, 0);
    peripheralsLayout->addWidget(nokiaPhonePeer, 10, 1);
    nokiaPhonePeerLabel->hide();
    nokiaPhonePeer->hide();
    webPages = new QCheckBox(tr("Web pages"), peripherals);
    webPages->setObjectName("machineWebPages");
    webPages->setChecked(prefs.webPages);
    webBlockLocal = new QCheckBox(tr("Block sites on this computer and home network"), peripherals);
    webBlockLocal->setObjectName("machineWebBlockLocal");
    webBlockLocal->setChecked(prefs.webBlockLocal);
    webBlockLocal->setEnabled(prefs.webPages);
    connect(webPages, &QCheckBox::toggled, webBlockLocal, &QWidget::setEnabled);
    peripheralsLayout->addWidget(webPages, 6, 0, 1, 3);
    peripheralsLayout->addWidget(webBlockLocal, 7, 0, 1, 3);
    webPages->setVisible(false);
    webBlockLocal->setVisible(false);
    peripheralsLayout->addWidget(cliePendingRow(peripherals, "cliePendingConnections"), 8, 0, 1, 3);
    auto* localTalk = new QLabel(frondLink::localTalkTitle(), peripherals);
    localTalk->setObjectName("machineLocalTalkUnavailable");
    localTalk->setEnabled(false);
    localTalk->hide();
    peripheralsLayout->addWidget(localTalk, 9, 0, 1, 3);
    peripheralsLayout->setColumnStretch(1, 1);
    layout->addWidget(peripherals);
    peripherals->setVisible(false);
    contrast->setValue(prefs.contrast);
    contrastLabel->setText(tr("Contrast: %1").arg(prefs.contrast));
    connect(contrast, &QSlider::valueChanged, this, [this](int value) { contrastLabel->setText(tr("Contrast: %1").arg(value)); });
    // setDevice shows the rows for the chosen device.
    for (QWidget* w : {static_cast<QWidget*>(contrastLabel), static_cast<QWidget*>(contrast),
                       static_cast<QWidget*>(speedLabel), static_cast<QWidget*>(speed)}) w->setVisible(false);
    speedGroup->setVisible(true);
    windowScale->setValue(prefs.scale);
    smoothLcd->setChecked(prefs.smooth);
    showMips->setChecked(prefs.showMips);
    audio->setChecked(prefs.audio);
    fastAudio->setChecked(prefs.fastAudio);
    headphonesIn->setChecked(prefs.headphonesIn);
    rumble->setChecked(prefs.rumble);
    connect(windowScale, &QComboBox::currentIndexChanged, this, [this] { this->automaticScale = false; });
}

// Music output and its file or port, on the Zodiac only. The ports are listed the first time MIDI device shows.
void MachineSettings::showMusic() {
    const bool zodiac = device != Device::automatic && frondFirmware::profile(device).board == DeviceBoard5::imx1Zodiac;
    const auto choice = musicOutput->currentData().toString();
    musicOutputLabel->setVisible(zodiac);
    musicOutput->setVisible(zodiac);
    soundFontRow->setVisible(zodiac && choice == "soundfont");
    midiPortRow->setVisible(zodiac && choice == "midi");
    if (!zodiac || choice != "midi" || midiPortsListed) return;
    midiPortsListed = true;
    listMidiOutputPorts(this, [this](const QStringList& ports) {
        // Nothing found is asked again the next time MIDI device is chosen.
        if (ports.isEmpty()) midiPortsListed = false;
        const auto keep = midiPort->currentData().toString();
        const QSignalBlocker blocked(midiPort);
        midiPort->clear();
#ifndef Q_OS_WIN
        midiPort->addItem(tr("Frond's own port"), "virtual");
#endif
        for (const auto& port : ports) midiPort->addItem(port, port);
        if (midiPort->count() == 0 && keep.isEmpty()) {
            midiPort->addItem(tr("No MIDI ports found"));
            midiPort->setItemData(0, false, Qt::UserRole - 1);  // disabled
        }
        int index = keep.isEmpty() ? 0 : midiPort->findData(keep);
        // The same port under new client numbers.
        if (index < 0)
            for (int i = 0; i < midiPort->count() && index < 0; ++i)
                if (midiPortKey(midiPort->itemData(i).toString()) == midiPortKey(keep)) index = i;
        // A saved port that isn't there now stays, so the choice isn't lost while the device is unplugged.
        if (index < 0) {
            midiPort->addItem(tr("%1 (not found)").arg(keep), keep);
            index = midiPort->count() - 1;
        }
        midiPort->setCurrentIndex(index);
    });
}

void fillSpeedBox(QComboBox* box, bool m68k, const QString& name) {
    const QSignalBlocker blocked(box);
    box->clear();
    for (const auto& choice : frondSessions::speedChoices(m68k)) {
        box->addItem(frondSessions::speedLabel(choice), choice);
        const auto line = choice == QLatin1String("original") ? QObject::tr("The real device's speed.")
            : choice == QLatin1String("uncapped") ? QObject::tr("As fast as this computer can go.")
            : QObject::tr("%1 times the real device's speed.").arg(QString(choice).remove('x'));
        box->setItemData(box->count() - 1, line, Qt::ToolTipRole);
    }
    box->setCurrentIndex(std::max(0, box->findData(m68k && name == QLatin1String("8x") ? QStringLiteral("uncapped") : name)));
}

QString greyedTitle(const QString& title, const QString& reason) {
    return QStringLiteral("%1 (%2)").arg(title, reason);
}

QLabel* cliePendingRow(QWidget* parent, const char* name) {
    auto* label = new QLabel(parent);
    label->setObjectName(name);
    label->setToolTip(frondFirmware::hardwareReason());
    label->setEnabled(false);
    label->hide();
    return label;
}

void updateCliePendingRows(QWidget* parent, Device device) {
    using Part = DeviceHardware5;
    const auto update = [parent, device](const char* name, std::initializer_list<std::pair<Part, const char*>> parts,
                                          QStringList pending = {}) {
        auto* label = parent->findChild<QLabel*>(name);
        if (!label) return;
        for (const auto& [part, title] : parts)
            if (frondFirmware::has(device, part) && !frondFirmware::runs(device, part))
                pending << QCoreApplication::translate("CliePeripherals", title);
        for (auto& line : pending) line = greyedTitle(line, frondFirmware::hardwareReason());
        label->setText(pending.join(QLatin1Char('\n')));
        label->setVisible(!pending.isEmpty());
    };
    update("cliePendingAudio", {{Part::atrac, QT_TRANSLATE_NOOP("CliePeripherals", "ATRAC/OpenMG")},
                               {Part::smaf, QT_TRANSLATE_NOOP("CliePeripherals", "SMF/SMAF")},
                               {Part::wiredRemote, QT_TRANSLATE_NOOP("CliePeripherals", "Headphone remote")},
                               {Part::callAudio, QT_TRANSLATE_NOOP("CliePeripherals", "Call audio")}});
    update("nokiaPendingDisplay", {}, frondFirmware::folds(device) &&
           !frondFirmware::runs(device, Part::backlight) ? QStringList{QObject::tr("Backlight")} : QStringList{});
    const auto more = int(device) == deviceTypeNokiaE90
        ? QStringList{QObject::tr("microSD"), QObject::tr("Calls and messages"), QObject::tr("Sync"),
                      QObject::tr("Wi-Fi"), QObject::tr("Internal GPS receiver")}
        : frondFirmware::isClieHhe(device)
        ? QStringList{QCoreApplication::translate("CliePeripherals", "USB Data Import")}
        : deviceTypeIsClieNx5(DeviceType5(int(device))) && !frondFirmware::hasCompactFlash(device)
        ? QStringList{QCoreApplication::translate("CliePeripherals", "CompactFlash")} : QStringList{};
    update("cliePendingConnections", {{Part::phs, QT_TRANSLATE_NOOP("CliePeripherals", "PHS card")},
                                     {Part::infraredRemote, QT_TRANSLATE_NOOP("CliePeripherals", "Infrared remote")},
                                     {Part::compactFlashModem, QT_TRANSLATE_NOOP("CliePeripherals", "CompactFlash modem")}},
           more);
}

void fillJogPlacementBox(QComboBox* box, Device device) {
    using frondSessions::JogControls;
    const QSignalBlocker blocked(box);
    const int keyboard = box->findData(int(JogControls::keyboard));
    if (int(device) == deviceTypeClieTH55) {
        if (keyboard < 0) return;
        if (box->currentIndex() == keyboard) box->setCurrentIndex(box->findData(int(JogControls::screen)));
        box->removeItem(keyboard);
    } else {
        const auto label = frondSessions::jogControlsLabel(JogControls::keyboard,
            frondSessions::jogBesideButtons(frondFirmware::profile(device).frontend));
        if (keyboard < 0) box->addItem(label, int(JogControls::keyboard));
        else box->setItemText(keyboard, label);
    }
}

QSize deviceWindowSize(Device device, bool keyboard, frondSessions::JogControls jog, bool screenOnly, bool portrait, bool closed) {
    const auto& display = frondFirmware::profile(device).frontend;
    if (frondFirmware::folds(device)) {
        const auto fit = frondFirmware::isLinda(device) ? nokia9210WindowFit(!closed, keyboard, screenOnly)
                       : int(device) == deviceTypeNokiaE90 ? nokiaE90WindowFit(!closed, keyboard, screenOnly)
                       : int(device) == deviceTypeNokia9500 ? nokia9500WindowFit(!closed, keyboard, screenOnly)
                                                           : nokia9300WindowFit(!closed, keyboard, screenOnly);
        // The small cover screen is drawn at twice its pixel size at 1×.
        return QSize(fit.width, fit.height) * (closed ? 2 : 1);
    }
    int width = display.width + display.sideTabWidth, height = display.height + display.silkscreenHeight + display.stripHeight;
    if (frondFirmware::isTungstenSlider(device)) {
        const auto model = device == frondFirmware::tungstenT2Device ? TungstenTFitModel::tungstenT2
                                                                    : TungstenTFitModel::tungstenT;
        const auto fit = tungstenTWindowFit(model, keyboard);
        return {fit.width, fit.height - (screenOnly ? display.stripHeight : 0)};
    }
    if (int(device) == deviceTypePalmTungstenT3) {
        const auto fit = upstreamDWindowFit(UpstreamDModel::tungstenT3, keyboard);
        return {fit.width, fit.height - (screenOnly ? display.stripHeight : 0)};
    }
    if (!screenOnly && (frondFirmware::treoSdUpdater(device) || int(device) == deviceTypePalmCentro)) {
        const auto model = int(device) == deviceTypePalmCentro ? UpstreamDModel::centro
                         : int(device) == deviceTypePalmTreo700p ? UpstreamDModel::treo700p
                         : int(device) == deviceTypePalmTreo755p ? UpstreamDModel::treo755p : UpstreamDModel::treo680;
        const auto fit = upstreamDWindowFit(model, false, keyboard);
        return {fit.width, fit.height};
    }
    if ((int(device) == deviceTypePalmZire71 || device == frondFirmware::treo600Device) && !screenOnly) {
        const auto fit = upstreamDWindowFit(device == frondFirmware::treo600Device ? UpstreamDModel::treo600 : UpstreamDModel::zire71, keyboard, keyboard);
        return {fit.width, fit.height};
    }
    if (frondFirmware::isRx5915(device) && !screenOnly) {
        // It starts in landscape, with the strip beside the screen.
        const auto fit = rx5915WindowFit(true);
        return {fit.width, fit.height};
    }
    if (screenOnly) {
        // Only the LCD and a Palm's silkscreen; the Zaurus clamshell shows its panel turned a quarter.
        width = display.width;
        height = display.height + display.silkscreenHeight;
        if (frondFirmware::isZaurus(device) && !deviceTypeIsPoodle5(int(device))) std::swap(width, height);
    } else if (frondFirmware::isZaurus(device) && !deviceTypeIsPoodle5(int(device))) {
        // The clamshell with its keyboard, as the core lays it out.
        const auto fit = zaurusWindowFit(keyboard);
        width = fit.width;
        height = fit.height;
    } else if (device == frondFirmware::deviceFromId("sony-clie-tg50")) {
        // The TG50 sizes the core lays out.
        const auto fit = tg50WindowFit(keyboard, jog == frondSessions::JogControls::hidden, jog == frondSessions::JogControls::keyboard);
        width = fit.width;
        height = fit.height;
    } else if (frondFirmware::isClieHhe(device)) {
        const auto model = int(device) == deviceTypeClieUX50 ? ClieHhe::ux50
                         : int(device) == deviceTypeClieUX40 ? ClieHhe::ux40
                         : int(device) == deviceTypeClieTH55 ? ClieHhe::th55 : ClieHhe::vz90;
        const auto fit = clieHheWindowFit(model, keyboard, jog == frondSessions::JogControls::hidden,
                                          jog == frondSessions::JogControls::keyboard);
        width = fit.width;
        height = fit.height;
    } else if (frondFirmware::isSibo(device)) {
        const auto variant = siboVariant(DeviceType5(device));
        const auto size = siboWindowFit(variant, keyboard);
        width = size.width;
        height = size.height;
    } else if (frondFirmware::isPsion(device)) {
        // The core's Psion bodies (RevoGeometry): the lid and keyboard, or with the keyboard
        // hidden only the touch panel and its printed names.
        const auto fit = psionWindowFit(int(device), keyboard, portrait);
        width = fit.width;
        height = fit.height;
    } else if (frondFirmware::isTreo(device)) {
        // The Treo's strip is 97 high with the keyboard hidden.
        const auto fit = treo650WindowFit(keyboard);
        width = fit.width;
        height = fit.height;
    } else if (frondFirmware::isH4350(device) && !keyboard) {
        height = display.height + 44;
    } else if (frondFirmware::isHp360lx(device) && !keyboard) {
        // The whole HP strip is its keyboard: hidden, only the screen is left.
        height = display.height;
    } else if (frondSessions::jogBesideButtons(display)) {
        // Hidden takes the tab off; beside the LCD the jog column runs beside the strip, which
        // keeps its height; beside the buttons the LCD spans the width and the silkscreen and strip
        // shrink beside the tab, rounded as the core does: the silkscreen to whole rows, the strip up.
        if (jog == frondSessions::JogControls::hidden) width = display.width;
        if (jog == frondSessions::JogControls::screen)
            height = display.height + display.silkscreenHeight + display.stripHeight;
        if (jog == frondSessions::JogControls::keyboard) {
            const double scale = double(display.width - display.sideTabWidth) / display.width;
            width = display.width;
            height = display.height + int(std::lround(display.silkscreenHeight * scale)) + int(std::ceil(display.stripHeight * scale));
        }
    }
    // Draw a 160-pixel Palm LCD at twice its pixel size at 1×.
    if (display.width == 160) width *= 2, height *= 2;
    return {width, height};
}

int fittingScaleQuarters(Device device, bool keyboard, frondSessions::JogControls jog, bool screenOnly, bool portrait) {
    const auto size = deviceWindowSize(device, keyboard, jog, screenOnly, portrait);
    const auto* screen = QGuiApplication::primaryScreen();
    const auto available = screen ? screen->availableGeometry().size() : QSize();
    return int(4 * fittingWindowScale(size.width(), size.height(), available.width(), available.height()));
}

int sizeChoiceQuarters(int size, Device device, bool keyboard, frondSessions::JogControls jog, bool screenOnly, bool portrait,
                       bool closed) {
    if (size >= 4) return size;
    const auto device_ = deviceWindowSize(device, keyboard, jog, screenOnly, portrait, closed);
    const auto* screen = QGuiApplication::primaryScreen();
    const auto available = screen ? screen->availableGeometry().size() : QSize();
    // Room for the window's frame, the running bar and a panel opened at the right.
    const int panel = std::max(runningRules::panelWidth, QFontMetrics(QGuiApplication::font()).averageCharWidth() * 42);
    return frondSessions::sizeQuarters(size, device_.width(), device_.height(), available.width() - 16 - panel, available.height() - 96);
}

frondSessions::Preferences MachineSettings::values() const {
    auto prefs = originalPreferences;
    prefs.danaView = danaView->values();
    prefs.scale = windowScale->value();
    prefs.smooth = smoothLcd->isChecked();
    prefs.showMips = showMips->isChecked();
    if (frondFirmware::isMde(device)) {
        prefs.mdeImage = mdeImage;
        if (newMachine) {
            prefs.mdeRamMib = mdeRam->currentData().toInt();
            prefs.mdeStorageMib = mdeStorageShown() ? mdeStorage->currentData().toInt() : 0;
            const bool other = deviceEmulator::IsCustomImageId(mdeImage.toStdString());
            prefs.mdeScreen = other ? mdeScreen->currentData().toString() : QString();
            prefs.mdeEdition = other ? mdeEdition->currentData().toString() : QString();
        }
        prefs.mdeBar = mdeBar->currentData().toString();
        prefs.mdeNetwork = mdeNetwork->currentData().toString();
        prefs.mdeFolder = mdeFolder->text();
        prefs.mdeSync = mdeSync->currentData().toString();
        const auto serialValue = [](QComboBox* box, QSpinBox* spin) {
            const auto data = box->currentData().toString();
            if (data == "tcp") return QString("tcp:%1").arg(spin->value());
            return data == "activesync" ? QString("off") : data;
        };
        prefs.mdeCom1 = mdeCom1->isEnabled() ? serialValue(mdeCom1, mdeCom1Port) : "off";
        prefs.mdeCom2 = serialValue(mdeCom2, mdeCom2Port);
        prefs.mdeCom3 = mdeCom3->isEnabled() ? serialValue(mdeCom3, mdeCom3Port) : "off";
        prefs.mdeInfrared = serialValue(mdeInfrared, mdeInfraredPort);
        const auto radio = mdeCellular->currentData().toString();
        prefs.mdeCellular = !mdeCellular->isEnabled() ? QString("off") : radio == "linked" ?
            QString("%1:%2").arg(mdeCellularLocal->value()).arg(mdeCellularPeer->value()) : radio;
        prefs.mdeAudioRoute = mdeSpeakerphone->isChecked() ? frondAudio::HostAudio::speakerphone : 0;
    }
    prefs.batteryMode = batteryMode->currentData().toString();
    prefs.batteryLevel = batteryLevel->value();
    prefs.batteryCharging = batteryCharging->isChecked();
    prefs.audio = audio->isChecked();
    prefs.fastAudio = fastAudio->isChecked();
    prefs.headphonesIn = headphonesIn->isChecked();
    prefs.rumble = rumble->isChecked();
    prefs.controllerMapSet = controllerPrefs.controllerMapSet;
    prefs.controllerMap = controllerPrefs.controllerMap;
    if (device != Device::automatic && frondFirmware::profile(device).board == DeviceBoard5::imx1Zodiac) {
        prefs.musicOutput = musicOutput->currentData().toString();
        prefs.soundFont = soundFont->text().trimmed();
        prefs.midiOutPort = midiPort->currentData().toString();
    }
    prefs.showKeyboard = showKeyboard->isChecked();
    prefs.screenOnly = screenOnly->isChecked();
    prefs.touchControls = touchControls->currentData().toString();
    prefs.barMode = barMode->currentData().toString();
    if (device == frondFirmware::deviceFromId("psion-revo-plus")) prefs.mako = psionModel->currentData() == "mako";
    if (newMachine && frondFirmware::isSibo(device)) prefs.siboRamKib = siboRam->currentData().toInt();
    if (deviceTypeIsWorkabout5(int(device))) {
        prefs.workaboutSerial = workaboutSerial->currentData().toString();
        prefs.workaboutNicd = workaboutBattery->currentData().toBool();
    }
    if (int(device) == deviceTypePsionSiena) prefs.sienaLanguage = sienaLanguage->currentData().toString();
    if (frondFirmware::isRx5915(device)) prefs.romLanguage = romLanguage->currentData().toString();
    if (newMachine && deviceTypeIsPsionStrongArm5(int(device))) {
        prefs.strongArmRamMib = strongArmRam->currentData().toInt();
        if (frondFirmware::isNetPad(device)) {
            prefs.netPadTransflective = netPadPanel->currentIndex() == 1;
            prefs.netPadPortrait = netPadOrientation->currentIndex() == 1;
        }
    }
    if (newMachine && int(device) == deviceTypePsionSeries5) prefs.series5RamMib = series5Ram->currentData().toInt();
    if (newMachine && int(device) == deviceTypeOregonOsaris) prefs.osarisRamMib = osarisRam->currentData().toInt();
    if (frondFirmware::isGeofox(device)) {
        if (newMachine) prefs.geofoxRamMib = geofoxRam->currentData().toInt();
        prefs.geofoxKeyboard = geofoxKeyboard->currentData().toString();
    }
    prefs.jogControls = frondSessions::JogControls(jogControls->currentData().toInt());
    prefs.jogLandscape = frondSessions::JogLandscape(jogLandscape->currentData().toInt());
    prefs.fastEngine = engine->currentData().toBool() && (device == Device::automatic || frondFirmware::engineChoice(device));
    prefs.directStick = directStick->isChecked();
    prefs.hostGpu3d = hostGpu3d->isChecked();
    if (contrast->value() != prefs.contrast) prefs.contrastSet = true;
    prefs.contrast = contrast->value();
    frondSessions::setSpeed(&prefs, speed->currentData().toString());
    const auto choice = [](QComboBox* combo, QSpinBox* port) {
        const auto mode = combo->currentData().toString();
        return mode == "tcp" ? "tcp:" + QString::number(port->value()) : mode;
    };
    if (peripheralsShown && device != Device::automatic && frondFirmware::capabilities(device).infrared) {
        const auto path = infraredUnix->text().trimmed();
        prefs.infrared = infrared->currentData() == "unix"
            ? (QDir::isAbsolutePath(path) ? "unix:" + path : QStringLiteral("off"))
            : choice(infrared, infraredPort);
        prefs.peripheralsSet = true;
    }
    if (peripheralsShown && device != Device::automatic && frondFirmware::capabilities(device).serial &&
        !frondFirmware::serialAbsent(device)) {
        prefs.serial = choice(serial, serialPort);
        prefs.peripheralsSet = true;
    }
    if (peripheralsShown && device != Device::automatic && frondFirmware::capabilities(device).bluetooth) {
        const auto mode = bluetooth->currentData().toString();
        const auto path = bluetoothSocket->text().trimmed();
        prefs.bluetooth = mode == "socket" ? (path.isEmpty() ? QStringLiteral("off") : "socket:" + path) : mode;
        prefs.peripheralsSet = true;
    }
    if (peripheralsShown && device != Device::automatic) {
        prefs.wifiSecurity = frondFirmware::secureWifi(device) ? wifiSecurity->currentData().toString() : QStringLiteral("open");
        prefs.network = network->count() ? network->currentData().toString() : QStringLiteral("disabled");
        prefs.nokiaTestPhone = frondFirmware::isNokiaGeos(device) && nokiaPhonePeer->currentData().toBool();
    }
    if (peripheralsShown && frondFirmware::webPages(device)) {
        prefs.webPages = webPages->isChecked();
        prefs.webBlockLocal = webBlockLocal->isChecked();
    }
    if (frondFirmware::isNokiaGeos(device)) frondSessions::dropAbsentPeripherals(device, &prefs);
    return prefs;
}
void MachineSettings::setNewMachine() {
    newMachine = true;
    automaticEngine = true;
    connect(engine, &QComboBox::activated, this, [this] { automaticEngine = false; });
    setDevice(device);
}
void MachineSettings::addToConnections(QWidget* widget) {
    auto* grid = qobject_cast<QGridLayout*>(peripherals->layout());
    widget->setParent(peripherals);
    // Connections shows for a device with no rows of its own (the Device Emulator) when it holds this button.
    peripherals->setVisible(true);
    grid->addWidget(widget, grid->rowCount(), 0, 1, 3, Qt::AlignLeft);
}
QString clieSerialSyncTip(Device device) {
    return int(device) == deviceTypeClieUX50
        ? QCoreApplication::translate("CliePeripherals", "Install FrondClieSerialSync.prc, then select Frond Serial in HotSync.")
        : QString();
}

void MachineSettings::offerSync(bool serialSync, bool infraredSync) {
    const auto offer = [](QComboBox* combo, bool on, const QString& saved, QStringList after) {
        int at = combo->findData("sync");
        if (!on && at >= 0) {
            if (combo->currentIndex() == at) combo->setCurrentIndex(combo->findData("off"));
            combo->removeItem(at);
        }
        if (!on) return;
        if (at < 0) {
            at = 0;
            for (const auto& data : after) at = std::max(at, combo->findData(data) + 1);
            combo->insertItem(at, tr("Sync Manager"), "sync");
        }
        if (saved == "sync") combo->setCurrentIndex(at);
    };
    offer(serial, serialSync, originalPreferences.serial, {"tcp"});
    if (serialSync) serial->setItemData(serial->findData("sync"), clieSerialSyncTip(device), Qt::ToolTipRole);
    offer(infrared, infraredSync, originalPreferences.infrared, {"tcp", "printer", "phone"});
}
void MachineSettings::showPeripherals(bool shown) {
    peripheralsShown = shown;
    setDevice(device);
}
void MachineSettings::setMdeImage(const QString& id) {
    mdeImage = id;
    const auto* image = deviceEmulator::FindInstalledImage(id.toStdString());
    const bool other = deviceEmulator::IsCustomImageId(id.toStdString());
    const auto label = image ? QString::fromStdString(deviceEmulator::ImageLabel(*image))
                             : other ? frondFirmware::mdeOtherImageInfo(firmwareRoot, id).label : QString();
    mdeImageLabel->setVisible(!label.isEmpty() && !newMachine);
    mdeImageLabel->setText(label);
    auto* form = qobject_cast<QFormLayout*>(mdeSettings->layout());
    form->setRowVisible(mdeScreen, other);
    form->setRowVisible(mdeEdition, other);
    mdeScreen->setEnabled(newMachine);
    mdeEdition->setEnabled(newMachine);
    // Pocket PC images take the Button bar choice; an image with no profile goes by its Keys.
    form->setRowVisible(mdeBar, image ? image->edition != deviceEmulator::Edition::standard
                                      : !other || mdeEdition->currentData() != "smartphone");
    updateMdeStorage();
    const bool cellular = image && deviceEmulator::HasCellular(*image);
    mdeCellular->setEnabled(cellular);
    mdeCellular->setToolTip(cellular ? QString() : QString::fromLatin1(deviceImageReason5));
    const bool radio = cellular && mdeCellular->currentData() != "off";
    auto* model = qobject_cast<QStandardItemModel*>(mdeSync->model());
    if (model) model->item(2)->setEnabled(!radio);
    auto* com1Model = qobject_cast<QStandardItemModel*>(mdeCom1->model());
    const int activeSyncItem = mdeCom1->findData("activesync");
    if (com1Model && activeSyncItem >= 0) {
#ifdef Q_OS_WIN
        com1Model->item(activeSyncItem)->setEnabled(false);
#else
        com1Model->item(activeSyncItem)->setEnabled(!radio);
#endif
    }
    if (radio && mdeSync->currentData() == "serial") mdeSync->setCurrentIndex(0);
    mdeCom1->setEnabled(!radio);
    mdeCom1->setToolTip(radio ? tr("COM1 is used by the cellular radio") : QString());
    const bool irOn = mdeInfrared->currentData() != "off";
    mdeCom3->setEnabled(!irOn);
    mdeCom3->setToolTip(irOn ? tr("COM3 is used by infrared") : QString());
#ifdef Q_OS_WIN
    for (auto* box : {mdeCom1, mdeCom2, mdeCom3, mdeInfrared})
        if (box->isEnabled()) box->setToolTip(tr("Host serial isn't available on Windows yet"));
#endif
}

// Known WM5 and WM 6.x images, and images with no profile where the board finds the store size.
bool MachineSettings::mdeStorageShown() const {
    if (const auto* image = deviceEmulator::FindInstalledImage(mdeImage.toStdString())) return deviceEmulator::HasStorageSetting(*image);
    return deviceEmulator::IsCustomImageId(mdeImage.toStdString()) && frondFirmware::mdeOtherImageInfo(firmwareRoot, mdeImage).storage;
}

void MachineSettings::updateMdeStorage() {
    const auto* image = deviceEmulator::FindInstalledImage(mdeImage.toStdString());
    const bool shown = mdeStorageShown();
    auto* form = qobject_cast<QFormLayout*>(mdeSettings->layout());
    form->setRowVisible(mdeStorage, shown);
    const unsigned defaultRam = image ? image->ramMib : deviceEmulator::IsCustomImageId(mdeImage.toStdString()) ? deviceEmulator::customRamMib : 0;
    const unsigned ram = mdeRam->currentData().toUInt() ? mdeRam->currentData().toUInt() : defaultRam;
    form->setRowVisible(mdeStorageNote, shown && ram == 64);
    mdeStorage->setEnabled(newMachine);
    if (!shown) return;
    auto* model = qobject_cast<QStandardItemModel*>(mdeStorage->model());
    int fitting = 0;
    for (int i = 0; i < mdeStorage->count(); ++i) {
        const unsigned storage = mdeStorage->itemData(i).toUInt();
        const bool fits = deviceEmulator::StorageFits(storage ? storage : deviceEmulator::defaultStorageMib, ram,
                                                      image ? deviceEmulator::StorageReserveMib(*image) : 64);
        if (model) model->item(i)->setEnabled(fits);
        if (fits && i <= mdeStorage->currentIndex()) fitting = i;
    }
    if (newMachine) mdeStorage->setCurrentIndex(fitting);
}

void MachineSettings::showWifiSecurity() {
    const bool show = peripheralsShown && wifiSecurity->count() && (!network->count() || network->currentData() == "wireless");
    const auto mode = wifiSecurity->currentData().toString();
    auto text = frondFirmware::wifiPasswordText(mode);
    if (frondFirmware::wifiDriverMode(device, mode)) text += tr("\nThe guest may not connect.");
    wifiPassword->setText(text);
    wifiLabel->setVisible(show);
    wifiSecurity->setVisible(show);
    wifiPassword->setVisible(show && wifiSecurity->currentData() != "open");
}

void MachineSettings::setDevice(Device device) {
    // A map made for another device starts again from the new one's defaults.
    if (device != this->device && this->device != Device::automatic) {
        controllerPrefs.controllerMapSet = false;
        controllerPrefs.controllerMap.clear();
    }
    const bool shown = frondFirmware::keyboardShownByDefault(device);
    if (newMachine && shown != frondFirmware::keyboardShownByDefault(this->device)) {
        const QSignalBlocker blocked(showKeyboard);
        showKeyboard->setChecked(shown);
    }
    this->device = device;
    controllerGroup->setVisible(device != Device::automatic && controlsShown(frondFirmware::profile(device)));
    const bool known = peripheralsShown && device != Device::automatic;
    const bool hasInfrared = known && frondFirmware::has(device, DeviceHardware5::infrared);
    const bool hasSerial = known && frondFirmware::has(device, DeviceHardware5::serial) && !frondFirmware::serialAbsent(device);
    const bool hasBluetooth = known && frondFirmware::has(device, DeviceHardware5::bluetooth);
    const auto networkChoices = known ? frondFirmware::networkModes(device) : QStringList();
    const bool hasNetwork = !networkChoices.isEmpty();
    {
        // The saved mode stays chosen while the list changes with the device.
        const auto keep = network->count() ? network->currentData().toString() : originalPreferences.network;
        const QSignalBlocker blocked(network);
        network->clear();
        for (const auto& mode : networkChoices) network->addItem(frondFirmware::networkModeLabel(mode), mode);
        network->setCurrentIndex(std::max(0, network->findData(keep)));
        networkLabel->setVisible(hasNetwork);
        network->setVisible(hasNetwork);
        const QSignalBlocker blockSecurity(wifiSecurity);
        const auto security = wifiSecurity->count() ? wifiSecurity->currentData().toString() : originalPreferences.wifiSecurity;
        wifiSecurity->clear();
        for (const auto& mode : frondFirmware::wifiSecurityModes(device))
            wifiSecurity->addItem(frondFirmware::wifiChoice(device, mode), mode);
        wifiSecurity->setCurrentIndex(std::max(0, wifiSecurity->findData(security)));
        showWifiSecurity();
    }
    const auto showPeripheral = [device](DeviceHardware5 part, bool present, std::initializer_list<QWidget*> widgets) {
        for (auto* widget : widgets) {
            widget->setVisible(present);
            widget->setEnabled(present && frondFirmware::runs(device, part));
            widget->setToolTip(frondFirmware::hardwareTip(device, part));
        }
    };
    const bool hasNokiaPhone = known && frondFirmware::isNokiaGeos(device);
    nokiaPhonePeerLabel->setVisible(hasNokiaPhone);
    nokiaPhonePeer->setVisible(hasNokiaPhone);
    const bool hasWebPages = known && frondFirmware::webPages(device);
    webPages->setVisible(hasWebPages);
    webBlockLocal->setVisible(hasWebPages);
    peripherals->setVisible(hasInfrared || hasSerial || hasBluetooth || hasNetwork || hasNokiaPhone || (known && wifiSecurity->count()) || hasWebPages || peripherals->findChild<QPushButton*>("machineSyncSettings") ||
                            (known && (frondFirmware::isClieHhe(device) || int(device) == deviceTypeNokiaE90)));
    {
        const QSignalBlocker blocked(bluetooth);
        frondLink::showEndpointChoice(bluetooth, "phone", !frondFirmware::isRita(device));
    }
    showPeripheral(DeviceHardware5::bluetooth, hasBluetooth, {bluetoothLabel, bluetooth});
    showPeripheral(DeviceHardware5::bluetooth, hasBluetooth && bluetooth->currentData() == "socket", {bluetoothSocket});
    showPeripheral(DeviceHardware5::infrared, hasInfrared, {infraredLabel, infrared});
    showPeripheral(DeviceHardware5::infrared, hasInfrared && infrared->currentData() == "tcp", {infraredPort});
    {
        const QSignalBlocker blocked(infrared);
        frondLink::showEndpointChoice(infrared, "unix", frondFirmware::isRita(device));
    }
    showPeripheral(DeviceHardware5::infrared, hasInfrared && infrared->currentData() == "unix", {infraredUnix});
    {
        const QSignalBlocker blocked(infrared);
        const auto mode = infrared->currentData();
        // Hidden peripherals keep the saved choice; a phone the device lacks or hasn't checked becomes Off.
        if (hasInfrared && frondFirmware::runs(device, DeviceHardware5::infrared)) {
            frondLink::setPhoneChoice(infrared, frondFirmware::capabilities(device).irPhone,
                                     frondFirmware::irPhoneUnchecked(device), frondFirmware::irPcLink(device));
            const int at = mode == "phone" && frondFirmware::irPhoneUnchecked(device) && !frondFirmware::irPcLink(device)
                ? -1 : infrared->findData(mode);
            infrared->setCurrentIndex(at >= 0 ? at : infrared->findData("off"));
        }
        frondLink::setInfraredPrinterChoice(infrared, frondFirmware::infraredPrinter(device),
            (frondFirmware::isRita(device) || frondFirmware::isNokiaGeos(device))
                ? frondFirmware::hardwareReason() : QString());
    }
    {
        const QSignalBlocker blocked(serial);
        const auto mode = serial->currentData();
        frondLink::setModemChoice(serial, known && frondFirmware::capabilities(device).modem);
        frondLink::setPrinterChoice(serial, known && frondFirmware::serialPrinter(device));
        frondLink::setPcPrinterChoice(serial, known && frondFirmware::psionLink(device));
        frondLink::setPppChoice(serial, hasSerial && frondFirmware::directPpp(device));
        frondLink::setKeyboardChoice(serial, known && frondFirmware::has(device, DeviceHardware5::serialKeyboard),
                                     known && frondFirmware::runs(device, DeviceHardware5::serialKeyboard), frondFirmware::hardwareReason());
        const int at = serial->findData(mode);
        serial->setCurrentIndex(at >= 0 ? at : std::max(0, serial->findData("off")));
        frondLink::setLocalTalkChoice(serial, frondFirmware::profile(device));
    }
    if (auto* localTalk = peripherals->findChild<QLabel*>("machineLocalTalkUnavailable")) {
        localTalk->setToolTip(frondLink::localTalkReason(frondFirmware::profile(device)));
        localTalk->setVisible(known && frondFirmware::has(device, DeviceHardware5::localTalk) &&
                              !frondFirmware::runs(device, DeviceHardware5::serial));
    }
    showPeripheral(DeviceHardware5::serial, hasSerial, {serialLabel, serial});
    showPeripheral(DeviceHardware5::serial, hasSerial && serial->currentData() == "tcp", {serialPort});
    const bool dana = frondFirmware::isDana(device);
    danaView->setVisible(dana);
    windowScale->setVisible(!dana); scaleLabel->setVisible(!dana);
    const auto& frontend = frondFirmware::profile(device).frontend;
    showKeyboard->setVisible(deviceKeyboardChoice5(int(device)));
    const frondControl::MachineControl power{int(device)};
    batteryCharging->setText(power.externalPowerLabel() ? tr("External power") : tr("Charging"));
    const bool chargingEmulated = device == Device::automatic || power.chargingEmulated();
    if (!chargingEmulated) {
        batteryCharging->setText(greyedTitle(batteryCharging->text(), frondFirmware::hardwareReason()));
    }
    batteryCharging->setEnabled(chargingEmulated);
    showKeyboard->setText(frondFirmware::hasSlider(device) ? tr("Open slider") : tr("Show keyboard"));
    showKeyboard->setDisabled(!frondFirmware::hasSlider(device) && screenOnly->isChecked());
    const bool revoPlus = device == frondFirmware::deviceFromId("psion-revo-plus");
    mdeScroll->setVisible(frondFirmware::isMde(device));
    mdeRam->setEnabled(newMachine);
    updateMdeStorage();
    const bool osarisSetup = newMachine && int(device) == deviceTypeOregonOsaris;
    workaboutSettings->setVisible(deviceTypeIsWorkabout5(int(device)));
    sienaSettings->setVisible(newMachine && int(device) == deviceTypePsionSiena);
    romLanguageSettings->setVisible(frondFirmware::isRx5915(device));
    romLanguageNote->setVisible(!newMachine);
    const int laser = workaboutSerial->findData("laser");
    const bool originalWorkabout = int(device) == deviceTypePsionWorkabout;
    const bool lockedLaser = originalWorkabout && !newMachine && originalPreferences.workaboutSerial == "laser";
    if (originalWorkabout && (newMachine || lockedLaser)) {
        if (laser < 0) workaboutSerial->addItem(tr("LIF dock and integrated laser"), "laser");
        if (lockedLaser) workaboutSerial->setCurrentIndex(workaboutSerial->findData("laser"));
    } else if (laser >= 0) {
        if (workaboutSerial->currentIndex() == laser) workaboutSerial->setCurrentIndex(0);
        workaboutSerial->removeItem(laser);
    }
    workaboutSerial->setEnabled(!lockedLaser);
    siboRamLabel->setVisible(newMachine && frondFirmware::isSibo(device));
    siboRam->setVisible(newMachine && frondFirmware::isSibo(device));
    if (newMachine && frondFirmware::isSibo(device)) {
        const int saved = siboRam->currentData().toInt();
        siboRam->clear();
        siboRam->addItem(tr("Default"), 0);
        for (int size : {128, 256, 512, 1024, 2048})
            if (deviceProfileSupportsRam5(int(device), unsigned(size) << 10))
                siboRam->addItem(tr("%1 KiB").arg(size), size);
        siboRam->setCurrentIndex(std::max(0, siboRam->findData(saved)));
    }
    const bool strongArmSetup = newMachine && deviceTypeIsPsionStrongArm5(int(device));
    strongArmRamLabel->setVisible(strongArmSetup);
    strongArmRam->setVisible(strongArmSetup);
    netPadSettings->setVisible(newMachine && frondFirmware::isNetPad(device));
    if (strongArmSetup) {
        const int saved = strongArmRam->count() > 1 ? strongArmRam->currentData().toInt() : originalPreferences.strongArmRamMib;
        strongArmRam->clear();
        strongArmRam->addItem(tr("Default"), 0);
        for (const int mib : {16, 32, 64})
            if (deviceProfileSupportsRam5(int(device), unsigned(mib) << 20))
                strongArmRam->addItem(tr("%1 MiB").arg(mib), mib);
        strongArmRam->setCurrentIndex(std::max(0, strongArmRam->findData(saved)));
    }
    const bool series5Setup = newMachine && int(device) == deviceTypePsionSeries5;
    series5RamLabel->setVisible(series5Setup);
    series5Ram->setVisible(series5Setup);
    osarisRamLabel->setVisible(osarisSetup);
    osarisRam->setVisible(osarisSetup);
    geofoxRamLabel->setVisible(newMachine && frondFirmware::isGeofox(device));
    geofoxRam->setVisible(newMachine && frondFirmware::isGeofox(device));
    geofoxKeyboardLabel->setVisible(frondFirmware::isGeofox(device));
    geofoxKeyboard->setVisible(frondFirmware::isGeofox(device));
    deviceGroup->setVisible(newMachine && (frondFirmware::isSibo(device) || series5Setup || osarisSetup || strongArmSetup ||
                                         frondFirmware::isGeofox(device)));
    psionModelLabel->setVisible(revoPlus);
    psionModel->setVisible(revoPlus);
    const bool jogShown = !frondFirmware::isMaemo(device) && frondSessions::jogControlsShown(frontend);
    jogControlsLabel->setVisible(jogShown);
    jogControls->setVisible(jogShown);
    jogLandscapeLabel->setVisible(frondSessions::jogLandscapeShown(frontend));
    jogLandscape->setVisible(frondSessions::jogLandscapeShown(frontend));
    fillJogPlacementBox(jogControls, device);
    const bool m68k = frondFirmware::runs68k(device);
    fastAudio->setVisible(!m68k);
    const bool headphonesSupported = frondFirmware::headphonesSupported(device);
    headphonesIn->setVisible((peripheralsShown || frondFirmware::isClieHhe(device)) &&
                            (headphonesSupported || frondFirmware::folds(device)));
    headphonesIn->setEnabled(headphonesSupported);
    headphonesIn->setToolTip(headphonesSupported ? QString() : frondFirmware::hardwareReason());
    updateCliePendingRows(this, device);
    rumble->setText(frondFirmware::profile(device).board == DeviceBoard5::imx1Zodiac ? tr("Rumble") : tr("Vibrate"));
    rumble->setVisible(known && (frondFirmware::capabilities(device).vibrate ||
                                   deviceTypeHasSpringboard5(frondFirmware::profile(device).deviceType)));
    showMusic();
    showMips->setVisible(!m68k);
    contrastLabel->setVisible(frondFirmware::lcdContrast(device));
    contrast->setVisible(frondFirmware::lcdContrast(device));
    const bool originalSpeed = deviceTypeIsJornada5(int(device));
    const bool engineShown = frondFirmware::engineChoice(device);
    fillSpeedBox(speed, m68k, originalSpeed ? QStringLiteral("original") : chosenSpeed);
    speedLabel->setVisible(true);
    speed->setVisible(true);
    speed->setEnabled(!originalSpeed);
    engineLabel->setVisible(engineShown);
    engine->setVisible(engineShown);
    if (automaticEngine && device != Device::automatic) {
        const QSignalBlocker blocked(engine);
        engine->setCurrentIndex(frondFirmware::fastByDefault(device) ? 1 : 0);
    }
    if (device != Device::automatic && !engineShown) {
        const QSignalBlocker blocked(engine);
        engine->setCurrentIndex(0);
    }
    directStick->setVisible(device != Device::automatic && frondFirmware::profile(device).board == DeviceBoard5::imx1Zodiac);
    directStick->setEnabled(engine->currentData().toBool());
    directStick->setText(directStick->isEnabled() ? tr("Direct stick") : tr("Direct stick (Needs the Fast engine)"));
    hostGpu3d->setVisible(device == frondFirmware::aximX51vDevice);
    hostGpu3d->setEnabled(engine->currentData().toBool());
    hostGpu3d->setText(hostGpu3d->isEnabled() ? tr("Host GPU 3D") : tr("Host GPU 3D (Needs the Fast engine)"));
    speedGroup->setVisible(true);
    const bool soundSupported = device != Device::automatic && frondFirmware::capabilities(device).sound;
    audio->setEnabled(soundSupported);
    audio->setToolTip(soundSupported ? QString() : device == Device::automatic ? tr("Choose firmware first") :
        frondFirmware::hardwareReason());
    const bool supported = frondAudio::lowLatencyAvailable(device);
    fastAudio->setVisible(!m68k && (supported || device == Device::automatic ||
        (!frondFirmware::isPsion(device) && !frondAudio::lowLatencyRefused(device))));
    fastAudio->setEnabled(supported);
    fastAudio->setToolTip(supported ? QString() : device == Device::automatic ? tr("Choose firmware first") :
        runningRules::notOnDeviceReason());
    // The reason of a greyed row stays on screen beside it.
    QStringList greyed;
    if (device != Device::automatic) {
        if (!soundSupported) greyed << tr("Sound: %1").arg(frondFirmware::hardwareReason());
        if (fastAudio->isVisibleTo(this) && !supported) greyed << tr("Low-latency audio: %1").arg(runningRules::notOnDeviceReason());
    }
    audioNote->setText(greyed.join('\n'));
    audioNote->setVisible(!greyed.isEmpty());
    if (automaticScale && device != Device::automatic) {
        const QSignalBlocker blocked(windowScale);
        windowScale->setValue(frondSessions::sizeFloor(fittingScaleQuarters(device, showKeyboard->isChecked(),
            frondSessions::JogControls(jogControls->currentData().toInt()), screenOnly->isChecked(),
            netPadOrientation->currentIndex() == 1)));
    }
}

MachineSettingsDialog::MachineSettingsDialog(Device device, const frondSessions::Preferences& prefs, QWidget* parent)
    : QDialog(parent) {
    setWindowTitle(tr("Edit settings"));
    setObjectName("machineSettingsDialog");
    auto* layout = new QVBoxLayout(this);
    controls = new MachineSettings(prefs, false, this);
    controls->setDevice(device);
    controls->showPeripherals(true);
    layout->addWidget(scrolled(controls, this), 1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
}

SettingsDialog::SettingsDialog(QWidget* parent) : QDialog(parent) {
    setWindowTitle(tr("Settings"));
    setObjectName("settingsDialog");
    auto* layout = new QVBoxLayout(this);
    auto* autosaveRow = new QHBoxLayout;
    auto* autosaveLabel = new QLabel(tr("Autosave"), this);
    autosave = new QComboBox(this);
    autosave->setObjectName("autosaveMinutes");
    autosave->addItem(tr("Off"), 0);
    autosave->addItem(tr("Every minute"), 1);
    for (int minutes : {5, 10, 30}) autosave->addItem(tr("Every %1 minutes").arg(minutes), minutes);
    autosaveLabel->setBuddy(autosave);
    autosaveRow->addWidget(autosaveLabel);
    autosaveRow->addWidget(autosave, 1);
    layout->addLayout(autosaveRow);
    resume = new QCheckBox(tr("Resume last machine on startup"), this);
    resume->setObjectName("resume");
    layout->addWidget(resume);
    allowUnsupportedRoms = new QCheckBox(tr("Allow unsupported ROMs"), this);
    allowUnsupportedRoms->setObjectName("allowUnsupportedRoms");
    layout->addWidget(allowUnsupportedRoms);
    palmClipboard = new QCheckBox(tr("Share clipboard text with 68k Palms"), this);
    palmClipboard->setObjectName("palmClipboard");
    layout->addWidget(palmClipboard);
    txClipboard = new QCheckBox(tr("Share clipboard text with the Palm T|X"), this);
    txClipboard->setObjectName("txClipboard");
    layout->addWidget(txClipboard);
    h4350Clipboard = new QCheckBox(tr("Allow all iPAQ h4350 apps to share clipboard text while focused"), this);
    h4350Clipboard->setObjectName("h4350Clipboard");
    layout->addWidget(h4350Clipboard);
    aximX51vClipboard = new QCheckBox(tr("Allow all Dell Axim X51v apps to share clipboard text while focused"), this);
    aximX51vClipboard->setObjectName("aximX51vClipboard");
    layout->addWidget(aximX51vClipboard);
    ipaq210Clipboard = new QCheckBox(tr("Allow all iPAQ 210 apps to share clipboard text while focused"), this);
    ipaq210Clipboard->setObjectName("ipaq210Clipboard");
    layout->addWidget(ipaq210Clipboard);
    auto* saveHelper = new QPushButton(tr("Save FrondClipboard.exe…"), this);
    saveHelper->setObjectName("saveClipboardHelper");
    connect(saveHelper, &QPushButton::clicked, this, [this] {
        const auto path = QFileDialog::getSaveFileName(this, tr("Save FrondClipboard.exe"),
                                                       QDir::home().filePath("FrondClipboard.exe"), tr("Programs (*.exe)"));
        if (path.isEmpty()) return;
        QFile helper(":/clipboard/FrondClipboard.exe");
        QSaveFile out(path);
        if (!helper.open(QIODevice::ReadOnly) || !out.open(QIODevice::WriteOnly) ||
            out.write(helper.readAll()) != helper.size() || !out.commit())
            QMessageBox::critical(this, tr("Frond"), tr("Couldn't save FrondClipboard.exe."));
    });
    layout->addWidget(saveHelper);
    auto* touchRow = new QHBoxLayout;
    auto* touchLabel = new QLabel(tr("Touch controls"), this);
    touchControls = new QComboBox(this);
    touchControls->setObjectName("appTouchControls");
    for (const auto* value : {"show", "hide", "controller"})
        touchControls->addItem(frondSessions::touchControlsLabel(QString::fromLatin1(value)), QString::fromLatin1(value));
    touchLabel->setBuddy(touchControls);
    touchRow->addWidget(touchLabel);
    touchRow->addWidget(touchControls, 1);
    layout->addLayout(touchRow);
    auto* mail = new QPushButton(tr("Palm.Net mail…"), this);
    connect(mail, &QPushButton::clicked, this, [this] {
        QDialog dialog(this);
        dialog.setWindowTitle(tr("Palm.Net mail"));
        auto* mailLayout = new QVBoxLayout(&dialog);
        auto account = PalmNetMailAccountQt();
        auto* sender = new QLineEdit(QString::fromStdString(account.sender), &dialog);
        auto* senderForm = new QFormLayout;
        senderForm->addRow(tr("Email address"), sender);
        mailLayout->addLayout(senderForm);

        struct Fields {
            QLineEdit* host;
            QSpinBox* port;
            QCheckBox* startTls;
            QLineEdit* username;
            QLineEdit* password;

            frondRadio::palmNet::MailEndpoint Read() const {
                return {host->text().trimmed().toStdString(), uint16_t(port->value()), startTls->isChecked(),
                        username->text().trimmed().toStdString(), password->text().toStdString()};
            }
        };

        auto endpoint = [&](const QString& title, const frondRadio::palmNet::MailEndpoint& current) {
            auto* group = new QGroupBox(title, &dialog);
            auto* form = new QFormLayout(group);
            Fields fields{new QLineEdit(QString::fromStdString(current.hostname), group), new QSpinBox(group),
                          new QCheckBox(tr("Use STARTTLS"), group),
                          new QLineEdit(QString::fromStdString(current.username), group),
                          new QLineEdit(QString::fromStdString(current.password), group)};
            fields.port->setRange(1, 65535);
            fields.port->setValue(current.port);
            fields.startTls->setChecked(current.startTls);
            fields.password->setEchoMode(QLineEdit::Password);
            connect(fields.host, &QLineEdit::textEdited, fields.password, &QLineEdit::clear);
            connect(fields.username, &QLineEdit::textEdited, fields.password, &QLineEdit::clear);
            form->addRow(tr("Server"), fields.host);
            form->addRow(tr("Port"), fields.port);
            form->addRow(fields.startTls);
            form->addRow(tr("Username"), fields.username);
            form->addRow(tr("App password (this run)"), fields.password);
            mailLayout->addWidget(group);
            return fields;
        };

        const auto imap = endpoint(tr("IMAP"), account.imap);
        const auto smtp = endpoint(tr("SMTP"), account.smtp);
        auto* mailButtons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
        connect(mailButtons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        connect(mailButtons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        mailLayout->addWidget(mailButtons);
        if (dialog.exec() == QDialog::Accepted)
            SetPalmNetMailAccountQt({imap.Read(), smtp.Read(), sender->text().trimmed().toStdString()});
    });
    layout->addWidget(mail);
    auto* debugger = new QGroupBox(tr("Advanced"), this);
    auto* debuggerLayout = new QVBoxLayout(debugger);
    gdbServer = new QCheckBox(tr("gdb server"), debugger);
    gdbServer->setObjectName("gdbServer");
    gdbPort = new QSpinBox(debugger);
    gdbPort->setObjectName("gdbPort");
    gdbPort->setRange(1, 65535);
    gdbPort->setValue(2159);
    gdbPort->setPrefix(tr("Port "));
    gdbPort->setEnabled(false);
    gdbNetwork = new QCheckBox(tr("Allow gdb over the network"), debugger);
    gdbNetwork->setObjectName("gdbNetwork");
    gdbNetwork->setEnabled(false);
    connect(gdbServer, &QCheckBox::toggled, gdbPort, &QWidget::setEnabled);
    connect(gdbServer, &QCheckBox::toggled, gdbNetwork, &QWidget::setEnabled);
    debuggerLayout->addWidget(gdbServer);
    debuggerLayout->addWidget(gdbPort);
    debuggerLayout->addWidget(gdbNetwork);
    layout->addWidget(debugger);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    layout->addWidget(buttons);
}
