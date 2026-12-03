#pragma once

#include <QDialog>
#include <QString>
#include <vector>

#include "radio/MessagingStore.h"

class QComboBox;
class QLabel;
class QListWidget;
class QPushButton;
class QTextEdit;

class MessagingWindow final : public QDialog {
public:
    struct Recipient {
        QString id, name, number;
        frondRadio::MessagingCapabilities capabilities;
    };
    MessagingWindow(std::shared_ptr<frondRadio::MessagingStore> store, std::vector<Recipient> recipients,
                    const QString& selected, QWidget* parent);

private:
    void pick();
    void send();
    void refresh();
    void selectionChanged();
    void openAttachment();
    void editMessage(bool discard);
    QString nameFor(std::string_view number) const;

    std::shared_ptr<frondRadio::MessagingStore> store;
    std::vector<Recipient> recipients;
    std::vector<frondRadio::MessagingStore::Message> shown;
    QByteArray picture;
    QComboBox* to = nullptr;
    QLabel* error = nullptr;
    QListWidget* list = nullptr;
    QTextEdit* text = nullptr;
    QPushButton *attach = nullptr, *remove = nullptr, *sendButton = nullptr,
                *open = nullptr, *retry = nullptr, *discard = nullptr;
};
