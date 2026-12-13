#ifndef FROND_QT_MAIL_CONNECTION_H
#define FROND_QT_MAIL_CONNECTION_H

#include <QByteArray>
#include <QSslConfiguration>
#include <QSslSocket>

#include "radio/PalmNetMailHost.h"

class QtMailConnection final : public frondRadio::palmNet::MailConnection {
   public:
    explicit QtMailConnection(QSslConfiguration configuration = QSslConfiguration::defaultConfiguration());

    bool Connect(std::string_view hostname, uint16_t port) override;
    bool StartTls(std::string_view hostname) override;
    bool Write(std::string_view bytes) override;
    size_t Read(char* bytes, size_t limit) override;

   private:
    QSslSocket socket;
};

frondRadio::palmNet::MailAccount PalmNetMailAccountQt();
void SetPalmNetMailAccountQt(const frondRadio::palmNet::MailAccount& account);
QByteArray ProcessPalmNetMailQt(const QByteArray& packet, const frondRadio::palmNet::MailAccount& account);

#endif
