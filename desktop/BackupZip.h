#pragma once

#include <QBuffer>
#include <QDataStream>
#include <QFile>
#include <functional>
#include <zlib.h>

namespace frondBackup {
// The bundled miniz can read ZIP64 but its writer stops at 4 GiB. Write to a
// seekable file so even streaming readers see the sizes before the payload.
class Writer {
    QIODevice& out;
    QByteArray directory;
    quint32 count = 0;
    bool large = false;

    static void extra(QDataStream& s, bool sizes, quint64 raw, quint64 packed, bool offset, quint64 start) {
        if (!sizes && !offset) return;
        s << quint16(1) << quint16((sizes ? 16 : 0) + (offset ? 8 : 0));
        if (sizes) s << raw << packed;
        if (offset) s << start;
    }

public:
    explicit Writer(QIODevice& file) : out(file) {}

    bool add(const QByteArray& name, QIODevice& input, bool compress,
             const std::function<bool(qint64, qint64)>& progress = {}) {
        const auto start = out.pos(), length = input.size();
        if (start < 0 || length < 0 || name.isEmpty() || name.size() > 65535) return false;
        // Leave room for deflate's worst-case expansion.
        const bool sizes = length >= (compress ? 4000000000LL : 0xffffffffLL);
        const bool offset = start >= 0xffffffffLL;
        large |= sizes || offset;
        quint32 crc = 0;
        quint64 packed = 0;
        auto fields = [&](QDataStream& s, bool central) {
            s << quint16(sizes || offset ? 45 : 20) << quint16(0x800) << quint16(compress ? 8 : 0)
              << quint16(0) << quint16(33) << crc << quint32(sizes ? 0xffffffff : packed)
              << quint32(sizes ? 0xffffffff : length) << quint16(name.size())
              << quint16((sizes || (central && offset) ? 4 : 0) + (sizes ? 16 : 0) + (central && offset ? 8 : 0));
        };
        auto header = [&] {
            QDataStream s(&out);
            s.setByteOrder(QDataStream::LittleEndian);
            s << quint32(0x04034b50);
            fields(s, false);
            s.writeRawData(name.constData(), name.size());
            extra(s, sizes, length, packed, false, 0);
            return s.status() == QDataStream::Ok;
        };
        if (!header()) return false;
        const auto payload = out.pos();
        z_stream z{};
        if (compress && deflateInit2(&z, 1, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK) return false;
        struct Deflater { z_stream& z; ~Deflater() { if (z.state) deflateEnd(&z); } } cleanup{z};
        QByteArray buffer(256*1024, Qt::Uninitialized), encoded(buffer.size(), Qt::Uninitialized);
        qint64 done = 0;
        do {
            const auto n = input.read(buffer.data(), qMin<qint64>(length - done, buffer.size()));
            if (n < 0 || (!n && done < length)) return false;
            done += n;
            if (progress && !progress(done, length)) return false;
            z.next_in = reinterpret_cast<Bytef*>(buffer.data());
            z.avail_in = uInt(n);
            crc = crc32(crc, z.next_in, z.avail_in);
            if (!compress) {
                if (out.write(buffer.constData(), n) != n) return false;
                continue;
            }
            for (;;) {
                z.next_out = reinterpret_cast<Bytef*>(encoded.data());
                z.avail_out = uInt(encoded.size());
                const int rc = deflate(&z, done == length ? Z_FINISH : Z_NO_FLUSH);
                if (rc != Z_OK && rc != Z_STREAM_END) return false;
                const auto bytes = encoded.size() - z.avail_out;
                if (out.write(encoded.constData(), bytes) != bytes) return false;
                if (rc == Z_STREAM_END || (done < length && !z.avail_in)) break;
            }
        } while (done < length);
        const auto end = out.pos();
        packed = end - payload;
        if ((!sizes && packed >= 0xffffffff) || !out.seek(start) || !header() || !out.seek(end)) return false;
        QDataStream s(&directory, QIODevice::Append);
        s.setByteOrder(QDataStream::LittleEndian);
        s << quint32(0x02014b50) << quint16(45);
        fields(s, true);
        s << quint16(0) << quint16(0) << quint16(0) << quint32(0) << quint32(offset ? 0xffffffff : start);
        s.writeRawData(name.constData(), name.size());
        extra(s, sizes, length, packed, offset, start);
        ++count;
        return s.status() == QDataStream::Ok;
    }

    bool text(const QByteArray& name, const QByteArray& bytes) {
        QBuffer input;
        input.setData(bytes);
        return input.open(QIODevice::ReadOnly) && add(name, input, false);
    }

    bool finish() {
        const auto start = out.pos();
        if (!count || count >= 65535 || out.write(directory) != directory.size()) return false;
        QDataStream s(&out);
        s.setByteOrder(QDataStream::LittleEndian);
        if (large || start >= 0xffffffffLL) {
            const auto end = out.pos();
            s << quint32(0x06064b50) << quint64(44) << quint16(45) << quint16(45)
              << quint32(0) << quint32(0) << quint64(count) << quint64(count)
              << quint64(directory.size()) << quint64(start)
              << quint32(0x07064b50) << quint32(0) << quint64(end) << quint32(1);
        }
        s << quint32(0x06054b50) << quint16(0) << quint16(0) << quint16(count) << quint16(count)
          << quint32(directory.size()) << quint32(qMin<qint64>(start, 0xffffffffLL)) << quint16(0);
        return s.status() == QDataStream::Ok;
    }
};
} // namespace frondBackup
