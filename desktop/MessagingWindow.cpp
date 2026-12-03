#include "MessagingWindow.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QImageReader>
#include <QBuffer>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QTextEdit>
#include <QTimer>
#include <QVBoxLayout>

#include "radio/MmsService.h"

namespace {
QString from(std::string_view value) { return QString::fromUtf8(value.data(), value.size()); }
QString status(frondRadio::MessagingStore::State value) {
    using State = frondRadio::MessagingStore::State;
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

MessagingWindow::MessagingWindow(std::shared_ptr<frondRadio::MessagingStore> store,
    std::vector<Recipient> recipients, const QString& selected, QWidget* parent)
    : QDialog(parent), store(std::move(store)), recipients(std::move(recipients)) {
    setObjectName("messagingCentre");
    setWindowTitle(tr("Messaging Centre"));
    setAttribute(Qt::WA_DeleteOnClose);
    resize(560, 520);

    auto* layout = new QVBoxLayout(this);
    auto* address = new QLabel(from(frondRadio::MessagingStore::centreNumber), this);
    address->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(address);
    auto* form = new QFormLayout;
    to = new QComboBox(this);
    to->setObjectName("messageRecipient");
    for (const auto& item : this->recipients)
        to->addItem(tr("%1 · %2").arg(item.name, item.number), item.id);
    const auto wanted = to->findData(selected);
    if (wanted >= 0) to->setCurrentIndex(wanted);
    form->addRow(tr("To"), to);
    layout->addLayout(form);

    list = new QListWidget(this);
    list->setObjectName("messageHistory");
    list->setWordWrap(true);
    layout->addWidget(list, 1);
    auto* messageButtons = new QHBoxLayout;
    open = new QPushButton(tr("Open attachment"), this);
    retry = new QPushButton(tr("Retry"), this);
    discard = new QPushButton(tr("Discard"), this);
    for (auto* button : {open, retry, discard}) messageButtons->addWidget(button);
    messageButtons->addStretch();
    layout->addLayout(messageButtons);

    text = new QTextEdit(this);
    text->setObjectName("messageText");
    text->setAcceptRichText(false);
    text->setPlaceholderText(tr("Message"));
    text->setAccessibleName(tr("Message"));
    text->setMaximumHeight(96);
    layout->addWidget(text);
    auto* buttons = new QHBoxLayout;
    attach = new QPushButton(tr("Attach"), this);
    remove = new QPushButton(tr("Remove attachment"), this);
    sendButton = new QPushButton(tr("Send"), this);
    sendButton->setObjectName("messageSend");
    buttons->addWidget(attach);
    buttons->addWidget(remove);
    buttons->addStretch();
    buttons->addWidget(sendButton);
    layout->addLayout(buttons);
    error = new QLabel(this);
    error->setWordWrap(true);
    layout->addWidget(error);
    connect(to, &QComboBox::currentIndexChanged, this, [this] {
        picture.clear();
        error->clear();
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
    auto* poll = new QTimer(this);
    connect(poll, &QTimer::timeout, this, &MessagingWindow::refresh);
    poll->start(1000);
    refresh();
}

QString MessagingWindow::nameFor(std::string_view value) const {
    if (value == frondRadio::MessagingStore::centreNumber) return tr("Messaging Centre");
    const auto number = from(value);
    for (const auto& recipient : recipients) if (recipient.number == number) return recipient.name;
    return number;
}

void MessagingWindow::refresh() {
    const auto index = to->currentIndex();
    if (index < 0) { selectionChanged(); return; }
    auto messages = store->Messages(recipients[index].number.toStdString());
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
    using State = frondRadio::MessagingStore::State;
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
        frondRadio::MmsService mms(store);
        sent = mms.SendJpeg(frondRadio::MessagingStore::centreNumber, number, body,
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
    const auto bytes = store->Attachment(shown[row].id);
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
