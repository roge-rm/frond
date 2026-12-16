#ifndef FROND_MAEMO_GPU_MAILBOX_H
#define FROND_MAEMO_GPU_MAILBOX_H

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>
#include <zlib.h>

#include "../maemo-gpu/wire.h"

namespace maemo_gpu {

class Renderer {
public:
    virtual ~Renderer() = default;
    virtual bool restoreNextId(uint32_t id) { return id == 1; }

    // The spans are disjoint, owned by the mailbox and live through this call.
    virtual FrondGpuStatus dispatch(const FrondGpuCommand& header, const uint8_t* input,
                                   uint8_t* output) = 0;
    virtual FrondGpuStatus replay(const FrondGpuCommand& header, const uint8_t* input,
                                 uint8_t* output, const uint8_t*) {
        return dispatch(header, input, output);
    }
};

class Mailbox {
public:
    explicit Mailbox(std::unique_ptr<Renderer> renderer, bool saveGraphics = false)
        : renderer(std::move(renderer)), input(new uint8_t[capacity]), output(new uint8_t[capacity]),
          saveGraphics(saveGraphics) {}

    bool accessBuffer(uint32_t offset, size_t size, bool write, void* bytes) {
        if (offset >= capacity || size > capacity - offset) return false;
        if (write) std::memcpy(buffer.get() + offset, bytes, size);
        else std::memcpy(bytes, buffer.get() + offset, size);
        return true;
    }

    bool accessControl(uint32_t offset, size_t size, bool write, void* bytes) {
        if (size != sizeof(uint32_t)) return false;
        uint32_t value;
        switch (offset) {
            case FROND_GPU_ID: value = FROND_GPU_SIGNATURE; break;
            case FROND_GPU_ABI: value = FROND_GPU_VERSION; break;
            case FROND_GPU_RESULT: value = status; break;
            case FROND_GPU_SUBMIT:
                if (!write) return false;
                std::memcpy(&value, bytes, sizeof(value));
                status = submit(value);
                return true;
            default: return false;
        }
        if (write) return false;
        std::memcpy(bytes, &value, sizeof(value));
        return true;
    }

    bool canSave() const { return saveGraphics && !logFull; }

    template <class A>
    void state(A& archive) {
        archive.DoEnum(status, FROND_GPU_LIMIT + 1).Do32(firstId).DoBuffer(buffer.get(), capacity).DoVector(log, logLimit);
        archive.Require(firstId != 0, "Maemo graphics client ID");
        if constexpr (A::loading) {
            if (archive.ok()) archive.Require(replay(), "Maemo graphics state");
        }
    }

private:
    static constexpr size_t capacity = FROND_GPU_BUFFER_BYTES;

    static constexpr size_t logLimit = 64u << 20;
    static constexpr size_t expandedLimit = 512u << 20;

    static bool createsHandle(uint32_t op) {
        return op == FROND_GPU_OPEN || op == FROND_GPU_CREATE_CONTEXT || op == FROND_GPU_CREATE_SURFACE;
    }

    void observe(const FrondGpuCommand& command) {
        if (createsHandle(command.opcode) && command.outputBytes == 4) {
            uint32_t assigned;
            std::memcpy(&assigned, output.get(), sizeof(assigned));
            nextId = assigned + 1;
        }
        switch (command.opcode) {
            case FROND_GPU_OPEN: ++clients; break;
            case FROND_GPU_CLOSE: if (clients) --clients; break;
            case FROND_GPU_RESET: clients = 0; break;
        }
    }

    static bool checkReply(uint32_t op) {
        switch (op) {
            case FROND_GPU_OPEN: case FROND_GPU_CREATE_CONTEXT: case FROND_GPU_CREATE_SURFACE:
            case FROND_GPU_glCreateProgram: case FROND_GPU_glCreateShader:
            case FROND_GPU_GL_GET_UNIFORM_LOCATION: case FROND_GPU_GL_GEN_OBJECTS: return true;
            default: return false;
        }
    }

    void record(const FrondGpuCommand& command) {
        switch (command.opcode) {
            case FROND_GPU_PRESENT: case FROND_GPU_GL_READ_PIXELS: case FROND_GPU_GL_GET_STRING:
            case FROND_GPU_GL_GET_INT: case FROND_GPU_GL_GET_FLOAT:
            case FROND_GPU_GL_GET_PROGRAM: case FROND_GPU_GL_GET_SHADER: case FROND_GPU_GL_GET_TEX_PARAM:
            case FROND_GPU_GL_LOG_PROGRAM: case FROND_GPU_GL_LOG_SHADER:
            case FROND_GPU_glCheckFramebufferStatus: case FROND_GPU_glIsEnabled: case FROND_GPU_glIsTexture:
            case FROND_GPU_glFlush: case FROND_GPU_glFinish: return;
            default: break;
        }
        observe(command);
        if (!clients) {
            log.clear();
            firstId = nextId;
            expanded = 0;
            logFull = false;
            return;
        }
        if (logFull) return;

        const size_t reply = checkReply(command.opcode) ? command.outputBytes : 0;
        const size_t unpacked = sizeof(command) + sizeof(uint32_t) + command.inputBytes + reply;
        if (unpacked > expandedLimit - expanded) {
            logFull = true;
            return;
        }
        const uint8_t* payload = input.get();
        uint32_t stored = command.inputBytes;
        if (command.inputBytes >= 4096) {
            uLongf bytes = compressBound(command.inputBytes);
            deflated.resize(bytes);
            if (compress2(deflated.data(), &bytes, input.get(), command.inputBytes, 1) == Z_OK && bytes < stored) {
                stored = bytes;
                payload = deflated.data();
            }
        }
        const size_t bytes = sizeof(command) + sizeof(stored) + stored + reply;
        if (bytes > logLimit - log.size()) {
            logFull = true;
            return;
        }
        const auto append = [&](const void* data, size_t count) {
            const auto* begin = static_cast<const uint8_t*>(data);
            log.insert(log.end(), begin, begin + count);
        };
        append(&command, sizeof(command));
        append(&stored, sizeof(stored));
        append(payload, stored);
        append(output.get(), reply);
        expanded += unpacked;
    }

    bool replay() {
        if (!renderer->restoreNextId(firstId)) return false;
        nextId = firstId;
        for (size_t cursor = 0; cursor < log.size();) {
            FrondGpuCommand command;
            uint32_t stored;
            if (log.size() - cursor < sizeof(command) + sizeof(stored)) return false;
            std::memcpy(&command, log.data() + cursor, sizeof(command));
            cursor += sizeof(command);
            std::memcpy(&stored, log.data() + cursor, sizeof(stored));
            cursor += sizeof(stored);
            if (command.inputBytes > capacity - sizeof(command) || command.outputBytes > capacity ||
                stored > command.inputBytes) return false;
            const size_t reply = checkReply(command.opcode) ? command.outputBytes : 0;
            if (size_t(stored) + reply > log.size() - cursor) return false;
            const size_t unpacked = sizeof(command) + sizeof(stored) + command.inputBytes + reply;
            if (unpacked > expandedLimit - expanded) return false;
            const uint8_t* payload = log.data() + cursor;
            if (stored != command.inputBytes) {
                uLongf size = command.inputBytes;
                if (uncompress(input.get(), &size, payload, stored) != Z_OK || size != command.inputBytes) return false;
                payload = input.get();
            }
            std::memset(output.get(), 0, command.outputBytes);
            const auto result = renderer->replay(command, payload, output.get(), reply ? log.data() + cursor + stored : nullptr);
            if (result != FROND_GPU_OK) {
                std::fprintf(stderr, "Maemo graphics restore: operation %u returned status %u\n",
                             command.opcode, unsigned(result));
                return false;
            }
            cursor += stored;
            if (reply && std::memcmp(log.data() + cursor, output.get(), reply)) {
                std::fprintf(stderr, "Maemo graphics restore: operation %u returned different handles\n", command.opcode);
                return false;
            }
            cursor += reply;
            observe(command);
            if (!clients) return false;
            expanded += unpacked;
        }
        return true;
    }

    FrondGpuStatus submit(uint32_t bytes) {
        FrondGpuCommand header;
        if (bytes < sizeof(header) || bytes > capacity) return FROND_GPU_BAD_SIZE;
        std::memcpy(&header, buffer.get(), sizeof(header));
        if (header.inputBytes != bytes - sizeof(header) || header.outputBytes > capacity)
            return FROND_GPU_BAD_SIZE;
        std::memcpy(input.get(), buffer.get() + sizeof(header), header.inputBytes);
        std::memset(output.get(), 0, header.outputBytes);
        const auto result = renderer->dispatch(header, input.get(), output.get());
        if (result == FROND_GPU_OK) {
            if (saveGraphics) record(header);
            std::memcpy(buffer.get(), output.get(), header.outputBytes);
        }
        return result;
    }

    std::unique_ptr<Renderer> renderer;
    std::unique_ptr<uint8_t[]> buffer{new uint8_t[capacity]()};
    std::unique_ptr<uint8_t[]> input, output;
    FrondGpuStatus status = FROND_GPU_UNAVAILABLE;
    std::vector<uint8_t> log, deflated;
    size_t expanded = 0;
    uint32_t firstId = 1, nextId = 1, clients = 0;
    bool logFull = false;
    const bool saveGraphics;
};

}  // namespace maemo_gpu

#endif
