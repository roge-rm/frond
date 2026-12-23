// Compile the SynCE RAPI 2 file calls and buffer with a Frond byte stream.
#include "SynceRapi.h"

#define HAVE_CONFIG_H 1
#include "vendor/synce/rapi_buffer.c"
#include "vendor/synce/file_calls.c"

struct _SynceSocket {
    FrondRapiStream stream;
    bool closed;
    int readTimeoutMs;
};

struct FrondRapi {
    RapiContext rapi;
    SynceSocket socket;
};

bool synce_socket_read(SynceSocket* socket, void* data, size_t size) {
    if (socket->closed) return false;
    if (socket->stream.read(socket->stream.context, data, size, socket->readTimeoutMs)) return true;
    synce_socket_close(socket);
    return false;
}

bool synce_socket_write(SynceSocket* socket, const void* data, size_t size) {
    if (socket->closed) return false;
    if (socket->stream.write(socket->stream.context, data, size)) return true;
    synce_socket_close(socket);
    return false;
}

bool synce_socket_wait(SynceSocket* socket, int seconds, short* events) {
    (void)seconds;  // Read waits with a deadline.
    *events = socket->closed ? 0 : EVENT_READ;
    return !socket->closed;
}

bool synce_socket_close(SynceSocket* socket) {
    if (!socket->closed) {
        socket->closed = true;
        socket->stream.close(socket->stream.context);
    }
    return true;
}

size_t wstrlen(LPCWSTR s) {
    size_t size = 0;
    while (s[size]) ++size;
    return size;
}

void _synce_log(int level, const char* file, int line, const char* format, ...) {
    (void)level;
    (void)file;
    (void)line;
    (void)format;
}

bool rapi_context_begin_command(RapiContext* context, uint32_t command) {
    context->last_error = 0;
    rapi_buffer_free_data(context->send_buffer);
    return rapi_buffer_write_uint32(context->send_buffer, command);
}

bool rapi2_context_call(RapiContext* context) {
    if (rapi_buffer_send(context->send_buffer, context->socket) &&
        rapi_buffer_recv(context->recv_buffer, context->socket)) return true;
    synce_socket_close(context->socket);
    return false;
}

FrondRapi* FrondRapiOpen(FrondRapiStream stream) {
    FrondRapi* client = calloc(1, sizeof(*client));
    if (!client) return NULL;
    client->socket.stream = stream;
    client->socket.readTimeoutMs = 15000;
    client->rapi.socket = &client->socket;
    client->rapi.send_buffer = rapi_buffer_new();
    client->rapi.recv_buffer = rapi_buffer_new();
    if (client->rapi.send_buffer && client->rapi.recv_buffer) return client;
    FrondRapiClose(client);
    return NULL;
}

void FrondRapiClose(FrondRapi* client) {
    if (!client) return;
    rapi_buffer_free(client->rapi.send_buffer);
    rapi_buffer_free(client->rapi.recv_buffer);
    synce_socket_close(&client->socket);
    free(client);
}

bool FrondRapiReady(FrondRapi* client) {
    RapiContext* rapi = &client->rapi;
    // CeGetVersionEx; the trailing version structure is device-sized.
    if (!rapi_context_begin_command(rapi, 0x43) || !rapi2_context_call(rapi)) return false;
    uint32_t result = 0;
    return rapi_buffer_read_uint32(rapi->recv_buffer, &rapi->last_error) &&
           rapi_buffer_read_uint32(rapi->recv_buffer, &result) && result;
}

bool FrondRapiConnected(const FrondRapi* client) { return !client->socket.closed; }

uint32_t FrondRapiError(FrondRapi* client) { return client->rapi.last_error; }

bool FrondRapiProvision(FrondRapi* client, const uint16_t* config, uint16_t* reply, size_t capacity) {
    RapiContext* rapi = &client->rapi;
    // CeProcessConfig with CONFIG_PROCESS.
    if (!rapi_context_begin_command(rapi, 0x0e) ||
        !rapi2_buffer_write_string(rapi->send_buffer, config) ||
        !rapi_buffer_write_uint32(rapi->send_buffer, 1)) return false;
    // WM5 can take longer to apply provisioning than to read a file.
    const int previousTimeout = client->socket.readTimeoutMs;
    client->socket.readTimeoutMs = 60000;
    const bool called = rapi2_context_call(rapi);
    client->socket.readTimeoutMs = previousTimeout;
    if (!called) return false;
    uint32_t status, bytes;
    if (!rapi_buffer_read_uint32(rapi->recv_buffer, &rapi->last_error) ||
        !rapi_buffer_read_uint32(rapi->recv_buffer, &status)) return false;
    if (status & 0x80000000u) {
        rapi->last_error = status;
        return false;
    }
    if (!rapi_buffer_read_uint32(rapi->recv_buffer, &bytes) ||
        bytes % sizeof(*reply) || bytes / sizeof(*reply) >= capacity ||
        !rapi_buffer_read_data(rapi->recv_buffer, reply, bytes)) return false;
    reply[bytes / sizeof(*reply)] = 0;
    return true;
}


bool FrondRapiSyncStart(FrondRapi* client, const uint16_t* params, uint32_t* result) {
    RapiContext* rapi = &client->rapi;
    // CeSyncStart: the device hands params to its ActiveSync application.
    return rapi_context_begin_command(rapi, 0x59) && rapi2_buffer_write_string(rapi->send_buffer, params) &&
           rapi2_context_call(rapi) && rapi_buffer_read_uint32(rapi->recv_buffer, &rapi->last_error) &&
           rapi_buffer_read_uint32(rapi->recv_buffer, result);
}

bool FrondRapiStartReplication(FrondRapi* client, uint32_t* result) {
    RapiContext* rapi = &client->rapi;
    // CeStartReplication: posts start replication to the device's ActiveSync window.
    return rapi_context_begin_command(rapi, 0x02) && rapi2_context_call(rapi) &&
           rapi_buffer_read_uint32(rapi->recv_buffer, &rapi->last_error) &&
           rapi_buffer_read_uint32(rapi->recv_buffer, result);
}

bool FrondRapiSyncResume(FrondRapi* client, uint32_t* result) {
    RapiContext* rapi = &client->rapi;
    // CeSyncResume: lets the device start desktop syncs again.
    return rapi_context_begin_command(rapi, 0x10) && rapi2_context_call(rapi) &&
           rapi_buffer_read_uint32(rapi->recv_buffer, &rapi->last_error) &&
           rapi_buffer_read_uint32(rapi->recv_buffer, result);
}

bool FrondRapiSyncPause(FrondRapi* client, uint32_t* result) {
    RapiContext* rapi = &client->rapi;
    // CeSyncPause: holds the device's desktop syncs until CeSyncResume.
    return rapi_context_begin_command(rapi, 0x0f) && rapi2_context_call(rapi) &&
           rapi_buffer_read_uint32(rapi->recv_buffer, &rapi->last_error) &&
           rapi_buffer_read_uint32(rapi->recv_buffer, result);
}

uint32_t FrondRapiRegOpenKey(FrondRapi* client, uint32_t key, const uint16_t* subKey, uint32_t* result) {
    RapiContext* rapi = &client->rapi;
    // CeRegOpenKeyEx: the device answers its error, then the key on success.
    int32_t status = 31;  // ERROR_GEN_FAILURE
    if (!rapi_context_begin_command(rapi, 0x2f) || !rapi_buffer_write_uint32(rapi->send_buffer, key) ||
        !rapi2_buffer_write_string(rapi->send_buffer, subKey) || !rapi2_context_call(rapi) ||
        !rapi_buffer_read_uint32(rapi->recv_buffer, &rapi->last_error) ||
        !rapi_buffer_read_int32(rapi->recv_buffer, &status)) return 31;
    if (status == 0 && !rapi_buffer_read_uint32(rapi->recv_buffer, result)) return 31;
    return (uint32_t)status;
}

uint32_t FrondRapiRegQueryValue(FrondRapi* client, uint32_t key, const uint16_t* name, uint32_t* type, void* data,
                                uint32_t* size) {
    RapiContext* rapi = &client->rapi;
    // CeRegQueryValueEx: sends the buffer size; the device answers type, full size and up to that many bytes.
    int32_t status = 31;
    if (!rapi_context_begin_command(rapi, 0x37) || !rapi_buffer_write_uint32(rapi->send_buffer, key) ||
        !rapi2_buffer_write_string(rapi->send_buffer, name) || !rapi_buffer_write_uint32(rapi->send_buffer, *size) ||
        !rapi2_context_call(rapi) || !rapi_buffer_read_uint32(rapi->recv_buffer, &rapi->last_error) ||
        !rapi_buffer_read_int32(rapi->recv_buffer, &status)) return 31;
    if (status != 0) return (uint32_t)status;
    uint32_t full = 0;
    if (!rapi_buffer_read_uint32(rapi->recv_buffer, type) || !rapi_buffer_read_uint32(rapi->recv_buffer, &full))
        return 31;
    const uint32_t count = full < *size ? full : *size;
    if (count && !rapi_buffer_read_data(rapi->recv_buffer, data, count)) return 31;
    *size = full;
    return 0;
}

uint32_t FrondRapiRegCloseKey(FrondRapi* client, uint32_t key) {
    RapiContext* rapi = &client->rapi;
    int32_t status = 31;
    if (!rapi_context_begin_command(rapi, 0x32) || !rapi_buffer_write_uint32(rapi->send_buffer, key) ||
        !rapi2_context_call(rapi) || !rapi_buffer_read_uint32(rapi->recv_buffer, &rapi->last_error) ||
        !rapi_buffer_read_int32(rapi->recv_buffer, &status)) return 31;
    return (uint32_t)status;
}

uint32_t FrondRapiOpenFile(FrondRapi* client, const uint16_t* path) {
    return _CeCreateFile2(&client->rapi, path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                          FILE_ATTRIBUTE_NORMAL, 0);
}

bool FrondRapiRead(FrondRapi* client, uint32_t handle, void* data, uint32_t capacity, uint32_t* count) {
    RapiContext* rapi = &client->rapi;
    uint32_t ok;
    return rapi_context_begin_command(rapi, 0x17) &&
           rapi_buffer_write_uint32(rapi->send_buffer, handle) &&
           rapi_buffer_write_uint32(rapi->send_buffer, capacity) && rapi2_context_call(rapi) &&
           rapi_buffer_read_uint32(rapi->recv_buffer, &rapi->last_error) &&
           rapi_buffer_read_uint32(rapi->recv_buffer, &ok) && ok &&
           rapi_buffer_read_uint32(rapi->recv_buffer, count) && *count <= capacity &&
           rapi_buffer_read_data(rapi->recv_buffer, data, *count);
}

static bool FileCommand(FrondRapi* client, uint32_t opcode, const uint16_t* source, const uint16_t* destination) {
    RapiContext* rapi = &client->rapi;
    uint32_t ok;
    return rapi_context_begin_command(rapi, opcode) && rapi2_buffer_write_string(rapi->send_buffer, source) &&
           (!destination || rapi2_buffer_write_string(rapi->send_buffer, destination)) && rapi2_context_call(rapi) &&
           rapi_buffer_read_uint32(rapi->recv_buffer, &rapi->last_error) &&
           rapi_buffer_read_uint32(rapi->recv_buffer, &ok) && ok;
}

bool FrondRapiMakeDirectory(FrondRapi* client, const uint16_t* path) {
    return FileCommand(client, 0x28, path, NULL) || client->rapi.last_error == ERROR_ALREADY_EXISTS;
}

bool FrondRapiMove(FrondRapi* client, const uint16_t* source, const uint16_t* destination) {
    return FileCommand(client, 0x2b, source, destination);
}

bool FrondRapiSpecialFolder(FrondRapi* client, uint32_t folder, uint16_t* path, size_t capacity) {
    RapiContext* rapi = &client->rapi;
    // CeGetSpecialFolderPath: sends the folder and the buffer size in characters; the device answers
    // its error, the length without the ending zero and the path.
    uint32_t length;
    if (!capacity || !rapi_context_begin_command(rapi, 0x4b) ||
        !rapi_buffer_write_uint32(rapi->send_buffer, folder) ||
        !rapi_buffer_write_uint32(rapi->send_buffer, (uint32_t)capacity) || !rapi2_context_call(rapi) ||
        !rapi_buffer_read_uint32(rapi->recv_buffer, &rapi->last_error) ||
        !rapi_buffer_read_uint32(rapi->recv_buffer, &length) || !length || length >= capacity)
        return false;
    for (uint32_t i = 0; i < length; ++i) {
        uint8_t word[2];
        if (!rapi_buffer_read_data(rapi->recv_buffer, word, sizeof(word))) return false;
        path[i] = (uint16_t)(word[0] | word[1] << 8);
    }
    path[length] = 0;
    return path[0] != 0;
}

bool FrondRapiList(FrondRapi* client, const uint16_t* pattern, FrondRapiEntry entry, void* context) {
    RapiContext* rapi = &client->rapi;
    // CeFindAllFiles requests the name, attributes and full size.
    const uint32_t flags = 0xb1;
    uint32_t status, count;
    if (!rapi_context_begin_command(rapi, 0x1a) ||
        !rapi2_buffer_write_string(rapi->send_buffer, pattern) ||
        !rapi_buffer_write_uint32(rapi->send_buffer, flags) || !rapi2_context_call(rapi) ||
        !rapi_buffer_read_uint32(rapi->recv_buffer, &rapi->last_error) ||
        !rapi_buffer_read_uint32(rapi->recv_buffer, &status) ||
        !rapi_buffer_read_uint32(rapi->recv_buffer, &count) || count > 1024)
        return false;
    if (rapi->last_error) return rapi->last_error == ERROR_FILE_NOT_FOUND && !count;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t length, attributes, high, low;
        uint16_t name[260];
        if (!rapi_buffer_read_uint32(rapi->recv_buffer, &length) || length < 2 ||
            length > sizeof(name) || length % 2 ||
            !rapi_buffer_read_uint32(rapi->recv_buffer, &attributes) ||
            !rapi_buffer_read_uint32(rapi->recv_buffer, &high) ||
            !rapi_buffer_read_uint32(rapi->recv_buffer, &low))
            return false;
        for (size_t j = 0; j < length / 2; ++j) {
            uint8_t word[2];
            if (!rapi_buffer_read_data(rapi->recv_buffer, word, sizeof(word))) return false;
            name[j] = (uint16_t)word[0] | ((uint16_t)word[1] << 8);
        }
        if (name[length / 2 - 1] != 0 || !entry(context, name, length / 2 - 1, attributes,
                                               ((uint64_t)high << 32) | low))
            return false;
    }
    return true;
}

uint32_t FrondRapiReplace(FrondRapi* client, const uint16_t* path) {
    return _CeCreateFile2(&client->rapi, path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0);
}

uint32_t FrondRapiCreate(FrondRapi* client, const uint16_t* path) {
    return _CeCreateFile2(&client->rapi, path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, 0);
}

uint32_t FrondRapiCreateHidden(FrondRapi* client, const uint16_t* path) {
    return _CeCreateFile2(&client->rapi, path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_HIDDEN, 0);
}

bool FrondRapiWrite(FrondRapi* client, uint32_t handle, const void* data, uint32_t size) {
    uint32_t written = 0;
    return _CeWriteFile2(&client->rapi, handle, data, size, &written, NULL) && written == size;
}

bool FrondRapiCloseFile(FrondRapi* client, uint32_t handle) {
    return _CeCloseHandle2(&client->rapi, handle);
}

bool FrondRapiRemove(FrondRapi* client, const uint16_t* path) {
    return _CeDeleteFile2(&client->rapi, path);
}

bool FrondRapiRun(FrondRapi* client, const uint16_t* path, const uint16_t* args) {
    PROCESS_INFORMATION info = {0};
    if (!_CeCreateProcess2(&client->rapi, path, args, NULL, NULL, false, 0, NULL, NULL, NULL, &info))
        return false;
    if (info.hThread) _CeCloseHandle2(&client->rapi, info.hThread);
    if (info.hProcess) _CeCloseHandle2(&client->rapi, info.hProcess);
    return true;
}
