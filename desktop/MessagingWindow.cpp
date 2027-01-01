#include "MessagingWindow.h"

#include <algorithm>
#include <QBuffer>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QImageReader>
#include <QLabel>
#include <QListWidget>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QSaveFile>
#include <QTabWidget>
#include <QTextEdit>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include "radio/MessagingFax.h"

namespace {
using MessagingFax = frondRadio::MessagingCentre::Fax;

QString from(std::string_view value) { return QString::fromUtf8(value.data(), value.size()); }
QString status(frondRadio::MessagingCentre::State value) {
    using State = frondRadio::MessagingCentre::State;
    switch (value) {
        case State::Queued: return QObject::tr("Queued");
        case State::Delivered: return QObject::tr("Delivered");
        case State::Failed: return QObject::tr("Failed");
        case State::Discarded: return QObject::tr("Discarded");
        case State::Expired: return QObject::tr("Expired");
    }
    return {};
}
}

MessagingWindow::MessagingWindow(std::shared_ptr<frondRadio::MessagingCentre> store,
    std::vector<Recipient> recipients, const QString& selected,
    std::function<std::vector<FaxMachine>()> faxMachines, bool showFaxes, QWidget* parent)
    : QDialog(parent), store(std::move(store)), recipients(std::move(recipients)), faxMachines(std::move(faxMachines)) {
    setObjectName("messagingCentre");
    setWindowTitle(tr("Messaging Centre"));
    setAttribute(Qt::WA_DeleteOnClose);
    resize(560, 520);

    auto* tabs = new QTabWidget(this);
    tabs->setObjectName("messagingTabs");
    (new QVBoxLayout(this))->addWidget(tabs);
    auto* messages = new QWidget(tabs);
    tabs->addTab(messages, tr("Messages"));
    auto* layout = new QVBoxLayout(messages);
    auto* address = new QLabel(from(frondRadio::MessagingCentre::centreNumber), messages);
    address->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(address);
    auto* form = new QFormLayout;
    to = new QComboBox(messages);
    to->setObjectName("messageRecipient");
    for (const auto& item : this->recipients)
        to->addItem(tr("%1 · %2").arg(item.name, item.number), item.id);
    const auto wanted = to->findData(selected);
    if (wanted >= 0) to->setCurrentIndex(wanted);
    form->addRow(tr("To"), to);
    layout->addLayout(form);

    list = new QListWidget(messages);
    list->setObjectName("messageHistory");
    list->setWordWrap(true);
    cue = new QLabel(tr("New message"), messages);
    cue->setObjectName("messageCue");
    cue->hide();
    clearCue = new QTimer(this);
    clearCue->setSingleShot(true);
    connect(clearCue, &QTimer::timeout, cue, &QWidget::hide);
    layout->addWidget(cue);
    layout->addWidget(list, 1);
    auto* messageButtons = new QHBoxLayout;
    open = new QPushButton(tr("Open attachment"), messages);
    retry = new QPushButton(tr("Retry"), messages);
    discard = new QPushButton(tr("Discard"), messages);
    for (auto* button : {open, retry, discard}) messageButtons->addWidget(button);
    messageButtons->addStretch();
    layout->addLayout(messageButtons);

    text = new QTextEdit(messages);
    text->setObjectName("messageText");
    text->setAcceptRichText(false);
    text->setPlaceholderText(tr("Message"));
    text->setAccessibleName(tr("Message"));
    text->setMaximumHeight(96);
    layout->addWidget(text);
    auto* buttons = new QHBoxLayout;
    attach = new QPushButton(tr("Attach"), messages);
    remove = new QPushButton(tr("Remove attachment"), messages);
    sendButton = new QPushButton(tr("Send"), messages);
    sendButton->setObjectName("messageSend");
    buttons->addWidget(attach);
    buttons->addWidget(remove);
    buttons->addStretch();
    buttons->addWidget(sendButton);
    layout->addLayout(buttons);
    error = new QLabel(messages);
    error->setWordWrap(true);
    layout->addWidget(error);
    connect(to, &QComboBox::currentIndexChanged, this, [this] {
        picture.clear();
        error->clear();
        incoming = {};
        cue->hide();
        shown.clear();
        list->clear();
        refresh();
    });
    connect(text, &QTextEdit::textChanged, this, &MessagingWindow::selectionChanged);
    connect(list, &QListWidget::currentRowChanged, this, &MessagingWindow::selectionChanged);
    connect(attach, &QPushButton::clicked, this, &MessagingWindow::pick);
    connect(remove, &QPushButton::clicked, this, [this] { picture.clear(); selectionChanged(); });
    connect(sendButton, &QPushButton::clicked, this, &MessagingWindow::send);
    connect(open, &QPushButton::clicked, this, &MessagingWindow::openAttachment);
    connect(retry, &QPushButton::clicked, this, [this] { editMessage(false); });
    connect(discard, &QPushButton::clicked, this, [this] { editMessage(true); });
    auto* faxes = new QWidget(tabs);
    tabs->addTab(faxes, tr("Faxes"));
    auto* faxLayout = new QVBoxLayout(faxes);
    faxEmpty = new QLabel(tr("No fax pages yet."), faxes);
    faxLayout->addWidget(faxEmpty);
    faxList = new QListWidget(faxes);
    faxList->setObjectName("faxHistory");
    faxLayout->addWidget(faxList, 1);

    auto* faxButtons = new QHBoxLayout;
    faxOpen = new QPushButton(tr("Open page"), faxes);
    faxOpen->setObjectName("faxOpen");
    faxSave = new QPushButton(tr("Save page…"), faxes);
    faxSave->setObjectName("faxSave");
    faxOpen->setEnabled(false);
    faxSave->setEnabled(false);
    faxButtons->addWidget(faxOpen);
    faxButtons->addWidget(faxSave);
    faxButtons->addStretch();
    faxLayout->addLayout(faxButtons);
    faxError = new QLabel(faxes);
    faxError->setWordWrap(true);
    faxLayout->addWidget(faxError);

    connect(faxList, &QListWidget::currentItemChanged, this, [this](QListWidgetItem* item) {
        faxOpen->setEnabled(item != nullptr);
        faxSave->setEnabled(item != nullptr);
        faxError->clear();
    });
    connect(faxOpen, &QPushButton::clicked, this, &MessagingWindow::openFax);
    connect(faxSave, &QPushButton::clicked, this, &MessagingWindow::saveFax);
    connect(faxList, &QListWidget::itemActivated, this, &MessagingWindow::openFax);
    connect(tabs, &QTabWidget::currentChanged, this, [this, tabs, faxes] {
        incoming = {};
        cue->hide();
        if (tabs->currentWidget() == faxes) refreshFaxes();
        else refresh();
    });

    auto* poll = new QTimer(this);
    connect(poll, &QTimer::timeout, this, [this, tabs, faxes] {
        refresh();
        if (tabs->currentWidget() == faxes) refreshFaxes();
    });
    poll->start(1000);
    refresh();
    refreshFaxes();
    if (showFaxes || (this->recipients.empty() && faxList->count() > 0)) tabs->setCurrentWidget(faxes);
}

void MessagingWindow::refreshFaxes() {
    struct Page {
        QString label, path;
        QDateTime modified;
    };
    std::vector<Page> pages;
    for (const auto& machine : faxMachines()) {
        const QDir folder(QDir(machine.folder).filePath("cards"));
        for (const auto& name : MessagingFax::Pages(folder.path().toStdString())) {
            const QFileInfo page(folder, from(name));
            const auto modified = page.lastModified();
            pages.push_back({tr("%1 · %2\n%3").arg(machine.name, page.fileName(),
                QLocale().toString(modified, QLocale::ShortFormat)), page.absoluteFilePath(), modified});
        }
    }
    std::sort(pages.begin(), pages.end(), [](const Page& a, const Page& b) {
        return a.modified != b.modified ? a.modified > b.modified : a.path < b.path;
    });
    faxEmpty->setVisible(pages.empty());
    bool same = size_t(faxList->count()) == pages.size();
    for (int i = 0; same && i < faxList->count(); ++i) {
        const auto* item = faxList->item(i);
        same = item->data(Qt::UserRole).toString() == pages[i].path && item->text() == pages[i].label;
    }
    if (same) return;

    const auto* current = faxList->currentItem();
    const auto selected = current ? current->data(Qt::UserRole).toString() : QString();
    faxList->clear();
    for (const auto& page : pages) {
        auto* item = new QListWidgetItem(page.label, faxList);
        item->setData(Qt::UserRole, page.path);
        if (page.path == selected) faxList->setCurrentItem(item);
    }
}

QString MessagingWindow::selectedFax() {
    const auto* item = faxList->currentItem();
    if (!item) return {};
    const QFileInfo file(item->data(Qt::UserRole).toString());
    if (MessagingFax::IsPage(file.absolutePath().toStdString(), file.fileName().toStdString())) return file.absoluteFilePath();
    refreshFaxes();
    faxError->setText(tr("This fax page is no longer available."));
    return {};
}

void MessagingWindow::openFax() {
    const auto source = selectedFax();
    if (source.isEmpty()) return;
    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(source)))
        faxError->setText(tr("Couldn't open the fax page."));
}

void MessagingWindow::saveFax() {
    const auto source = selectedFax();
    if (source.isEmpty()) return;
    const auto destination = QFileDialog::getSaveFileName(this, tr("Save fax page"), QFileInfo(source).fileName(),
                                                          tr("TIFF images (*.tif)"));
    if (destination.isEmpty() || QFileInfo(source).canonicalFilePath() == QFileInfo(destination).canonicalFilePath())
        return;
    if (selectedFax() != source) return;
    const QFileInfo page(source);
    const auto data = MessagingFax::Read(page.absolutePath().toStdString(), page.fileName().toStdString());
    const auto bytes = QByteArray::fromRawData(reinterpret_cast<const char*>(data.data()), data.size());
    QSaveFile output(destination);
    if (bytes.isEmpty() ||
        !output.open(QIODevice::WriteOnly) || output.write(bytes) != bytes.size() || !output.commit()) {
        faxError->setText(tr("Couldn't save the fax page."));
        return;
    }
    faxError->clear();
}

QString MessagingWindow::nameFor(std::string_view value) const {
    if (value == frondRadio::MessagingCentre::centreNumber) return tr("Messaging Centre");
    const auto number = from(value);
    for (const auto& recipient : recipients) if (recipient.number == number) return recipient.name;
    return number;
}

void MessagingWindow::refresh() {
    const auto index = to->currentIndex();
    if (index < 0) { selectionChanged(); return; }
    auto messages = store->Messages(recipients[index].number.toStdString());
    const auto number = recipients[index].number.toStdString();
    int64_t newest = 0;
    for (const auto& row : messages)
        if (row.recipient == number && row.sender != number &&
            row.sender != frondRadio::MessagingCentre::centreNumber && row.id > uint64_t(newest))
            newest = row.id;
    if (incoming.update(newest) && list->isVisible()) {
        cue->show();
        clearCue->start(2500);
    }
    bool same = shown.size() == messages.size();
    for (size_t i = 0; same && i < shown.size(); ++i)
        same = shown[i].id == messages[i].id && shown[i].state == messages[i].state &&
               shown[i].attachment == messages[i].attachment &&
               shown[i].attachmentExpired == messages[i].attachmentExpired;
    if (!same) {
        const auto old = list->currentRow();
        const auto id = old >= 0 ? shown[old].id : 0;
        list->clear();
        shown = std::move(messages);
        int keep = -1;
        for (size_t i = 0; i < shown.size(); ++i) {
            const auto& row = shown[i];
            const auto body = from(row.text);
            QString label = tr("%1 → %2").arg(nameFor(row.sender), nameFor(row.recipient));
            if (!body.isEmpty()) label += '\n' + body;
            if (row.attachmentExpired) label += '\n' + tr("Attachment expired");
            if (row.attachment) label += '\n' + tr("Attachment");
            label += '\n' + status(row.state);
            list->addItem(label);
            if (row.id == id) keep = int(i);
        }
        if (keep >= 0) list->setCurrentRow(keep);
        else list->scrollToBottom();
    }
    selectionChanged();
}

void MessagingWindow::selectionChanged() {
    const int index = to->currentIndex();
    const auto caps = index < 0 ? frondRadio::MessagingCapabilities{} : recipients[index].capabilities;
    text->setVisible(caps.sms || caps.mms);
    attach->setVisible(caps.mms);
    remove->setVisible(caps.mms && !picture.isEmpty());
    sendButton->setEnabled((caps.sms && !text->toPlainText().trimmed().isEmpty()) ||
                           (caps.mms && !picture.isEmpty()));
    const int row = list->currentRow();
    const auto* message = row < 0 || size_t(row) >= shown.size() ? nullptr : &shown[row];
    using State = frondRadio::MessagingCentre::State;
    open->setEnabled(message && message->attachment);
    retry->setEnabled(message && message->state == State::Failed);
    discard->setEnabled(message && message->state != State::Discarded && message->state != State::Expired);
}

void MessagingWindow::pick() {
    const auto path = QFileDialog::getOpenFileName(this, tr("Attach"), {}, tr("JPEG images (*.jpg *.jpeg)"));
    if (path.isEmpty()) return;
    QFile file(path);
    const auto bytes = file.open(QIODevice::ReadOnly) ? file.read(306901) : QByteArray{};
    if (file.error() != QFile::NoError || bytes.size() < 4 || bytes.size() > 306900 ||
        uint8_t(bytes[0]) != 0xff || uint8_t(bytes[1]) != 0xd8) {
        error->setText(tr("Choose a JPEG under 300 KB."));
        return;
    }
    error->clear();
    picture = bytes;
    selectionChanged();
}

void MessagingWindow::send() {
    const auto index = to->currentIndex();
    if (index < 0) return;
    const auto number = recipients[index].number.toStdString();
    const auto body = text->toPlainText().toStdString();
    bool sent;
    if (picture.isEmpty()) {
        sent = store->SendText(number, body);
    } else {
        sent = store->SendJpeg(number, body,
                          std::vector<uint8_t>(picture.begin(), picture.end()));
    }
    if (sent) {
        text->clear();
        picture.clear();
        error->clear();
        refresh();
    } else {
        error->setText(tr("Couldn't queue the message. Check the length and try again."));
    }
}

void MessagingWindow::openAttachment() {
    const int row = list->currentRow();
    if (row < 0 || size_t(row) >= shown.size()) return;
    const auto bytes = store->AttachmentBytes(shown[row].id);
    QBuffer buffer;
    buffer.setData(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer, "jpg");
    const auto size = reader.size();
    if (!size.isEmpty()) reader.setScaledSize(size.scaled(QSize(480, 360), Qt::KeepAspectRatio));
    const auto image = size.isEmpty() ? QImage{} : reader.read();
    if (image.isNull()) { error->setText(tr("Couldn't open the attachment.")); return; }
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Attachment"));
    auto* layout = new QVBoxLayout(&dialog);
    auto* view = new QLabel(&dialog);
    view->setPixmap(QPixmap::fromImage(image));
    layout->addWidget(view);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog.exec();
}

void MessagingWindow::editMessage(bool drop) {
    const int row = list->currentRow();
    if (row < 0 || size_t(row) >= shown.size()) return;
    const auto id = shown[row].id;
    if (drop && QMessageBox::question(this, tr("Messaging Centre"), tr("Discard this message?")) != QMessageBox::Yes)
        return;
    if (!(drop ? store->Discard(id) : store->Retry(id)))
        error->setText(drop ? tr("Couldn't discard the message.") : tr("Can't retry this message yet."));
    else error->clear();
    refresh();
}
