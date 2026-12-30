#pragma once

#include <QDir>
#include <QFile>
#include <QLockFile>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <memory>

struct ApplicationFile {
    static QString root() {
        return QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/palm-install";
    }

    static void clean() {
        QDir folder(root());
        for (const auto& info : folder.entryInfoList({"stage-??????"}, QDir::Dirs | QDir::NoSymLinks)) {
            QDir dir(info.filePath());
            QLockFile hold(dir.filePath("active"));
            hold.setStaleLockTime(0);
            if (!hold.tryLock()) continue;
            dir.remove("package.pdb");
            hold.unlock();
            folder.rmdir(info.fileName());
        }
    }

    QTemporaryDir dir{root() + "/stage-XXXXXX"};
    QLockFile hold{dir.filePath("active")};
    QString name;
    QString path() const { return dir.filePath("package.pdb"); }

    static std::shared_ptr<ApplicationFile> copy(const QString& source) {
        QFile input(source);
        constexpr int limit = 64 << 20;
        if (!QFileInfo(source).isFile() || !input.open(QIODevice::ReadOnly) ||
            input.size() < 78 || input.size() > limit || !QDir().mkpath(root())) return {};
        auto stage = std::make_shared<ApplicationFile>();
        if (!stage->dir.isValid() || !stage->hold.tryLock()) return {};
        QFile file(stage->path());
        if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly) ||
            !file.setPermissions(QFile::ReadOwner | QFile::WriteOwner)) return {};
        stage->name = QString::fromLatin1(input.peek(32).split('\0').first());
        while (!input.atEnd()) {
            const auto data = input.read(65536);
            if (data.isEmpty() || file.pos() + data.size() > limit || file.write(data) != data.size()) return {};
        }
        if (!file.flush() || file.pos() != input.size()) return {};
        return stage;
    }
};
