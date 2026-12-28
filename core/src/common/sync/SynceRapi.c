// The SynCE RAPI 2 file calls and buffer on a Frond byte stream, and the same calls for RAPI 1 handhelds.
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
    bool legacy;
    bool readOnly;
};

// A folder with more entries than this isn't believed.
static const uint32_t entryLimit = 50000;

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

static uint32_t RequestWord(const uint8_t* at) {
    return (uint32_t)at[0] | (uint32_t)at[1] << 8 | (uint32_t)at[2] << 16 | (uint32_t)at[3] << 24;
}

// CreateFile's access, share mode and disposition: only opening a file that's there, to read it.
static bool OnlyOpens(const uint8_t* words) {
    return RequestWord(words) == GENERIC_READ && RequestWord(words + 8) == OPEN_EXISTING;
}

bool FrondRapiOnlyReads(bool legacy, const uint8_t* request, size_t size) {
    if (size < 4) return false;
    const uint32_t command = RequestWord(request);
    if (legacy) {
        switch (command) {
            case 0x03:  // attributes
            case 0x06:  // read
            case 0x08:  // close a handle
            case 0x09:  // list
            case 0x1e:  // open a registry key
            case 0x21:  // close it
            case 0x26:  // read a registry value
            case 0x29:  // storage size
            case 0x39:  // file times
            case 0x3b:  // version
            case 0x44:  // special folder
                return true;
            case 0x05: return size >= 16 && OnlyOpens(request + 4);
            default: return false;
        }
    }
    switch (command) {
        case 0x14: case 0x17: case 0x19: case 0x1a: case 0x2f: case 0x32: case 0x37: case 0x39: case 0x41: case 0x43:
        case 0x4b:
        case 0x5c:  // free space
            return true;
        case 0x16: {
            // The path comes first, with its length in bytes.
            if (size < 8) return false;
            const size_t path = RequestWord(request + 4);
            return path <= size - 8 && size - 8 - path >= 12 && OnlyOpens(request + 8 + path);
        }
        default: return false;
    }
}

// Every request leaves through here.
bool rapi2_context_call(RapiContext* context) {
    const FrondRapi* client = (const FrondRapi*)context;  // its first member
    if (client->readOnly && !FrondRapiOnlyReads(client->legacy, rapi_buffer_get_raw(context->send_buffer),
                                                rapi_buffer_get_size(context->send_buffer))) {
        context->last_error = ERROR_ACCESS_DENIED;
        return false;
    }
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

FrondRapi* FrondRapiOpenLegacy(FrondRapiStream stream) {
    FrondRapi* client = FrondRapiOpen(stream);
    if (client) client->legacy = true;
    return client;
}

void FrondRapiSetReadOnly(FrondRapi* client) { client->readOnly = true; }

void FrondRapiClose(FrondRapi* client) {
    if (!client) return;
    rapi_buffer_free(client->rapi.send_buffer);
    rapi_buffer_free(client->rapi.recv_buffer);
    synce_socket_close(&client->socket);
    free(client);
}

// RAPI 1. The commands and their layout follow lib/rapi/backend_ops_1 in SynCE Core 0.17. A string
// parameter is written with its length in characters, an optional one with its length in bytes.

static size_t Remaining(const RapiBuffer* buffer) { return buffer->bytes_used - buffer->read_index; }

// Sends the request and reads the reply up to its result. A reply starts with 0, or with 1 and
// an HRESULT, where a failed one means the command didn't run.
static bool LegacyCall(FrondRapi* client) {
    RapiContext* rapi = &client->rapi;
    uint32_t failed, result;
    if (!rapi2_context_call(rapi) || !rapi_buffer_read_uint32(rapi->recv_buffer, &failed)) return false;
    if (!failed) return true;
    if (failed != 1 || !rapi_buffer_read_uint32(rapi->recv_buffer, &result)) return false;
    rapi->last_error = result;
    return !result;
}

// Reads the last error and the call's return value. The handheld leaves old errors behind, so
// the error is kept only when the return value is the failed one.
static bool LegacyResult(FrondRapi* client, uint32_t* value, uint32_t failure) {
    RapiContext* rapi = &client->rapi;
    uint32_t error, result;
    if (!rapi_buffer_read_uint32(rapi->recv_buffer, &error) || !rapi_buffer_read_uint32(rapi->recv_buffer, &result))
        return false;
    if (result == failure) rapi->last_error = error;
    *value = result;
    return result != failure;
}

static bool LegacyCallResult(FrondRapi* client, uint32_t* value, uint32_t failure) {
    return LegacyCall(client) && LegacyResult(client, value, failure);
}

// Registry calls return their error as the result.
static uint32_t LegacyRegistryCall(FrondRapi* client) {
    RapiContext* rapi = &client->rapi;
    uint32_t old, status;
    if (!LegacyCall(client) || !rapi_buffer_read_uint32(rapi->recv_buffer, &old) ||
        !rapi_buffer_read_uint32(rapi->recv_buffer, &status)) return ERROR_GEN_FAILURE;
    rapi->last_error = status;
    return status;
}

// Points data at an optional parameter in the reply, or at NULL when the handheld left it out.
static bool LegacyOptional(RapiBuffer* buffer, const uint8_t** data, uint32_t* size) {
    uint32_t present, sent;
    *data = NULL;
    *size = 0;
    if (!rapi_buffer_read_uint32(buffer, &present) || present > 1) return false;
    if (!present) return true;
    if (!rapi_buffer_read_uint32(buffer, size) || !rapi_buffer_read_uint32(buffer, &sent) || sent > 1) return false;
    if (!sent) return true;
    if (*size > Remaining(buffer)) return false;
    *data = buffer->data + buffer->read_index;
    buffer->read_index += *size;
    return true;
}

static bool LegacyOptionalUint32(RapiBuffer* buffer, uint32_t* value) {
    const uint8_t* data;
    uint32_t size;
    if (!LegacyOptional(buffer, &data, &size) || !data || size != sizeof(*value)) return false;
    memcpy(value, data, sizeof(*value));
    *value = letoh32(*value);
    return true;
}

// Asks for size bytes back without sending any.
static bool LegacyWriteOutput(RapiBuffer* buffer, uint32_t size) {
    return rapi_buffer_write_uint32(buffer, 1) && rapi_buffer_write_uint32(buffer, size) &&
           rapi_buffer_write_uint32(buffer, 0);
}

// For calls RAPI 1 doesn't have.
static bool LegacyUnsupported(FrondRapi* client) {
    client->rapi.last_error = 0;
    return false;
}

static bool LegacyReady(FrondRapi* client) {
    RapiContext* rapi = &client->rapi;
    // CeGetVersionEx. The size counts the version structure's bytes, five numbers and a short text.
    uint32_t result, size;
    return rapi_context_begin_command(rapi, 0x3b) && LegacyCallResult(client, &result, 0) &&
           rapi_buffer_read_uint32(rapi->recv_buffer, &size) && size >= 20 && size <= Remaining(rapi->recv_buffer);
}

// Reads the last error and the call's BOOL, keeping the error only when it failed.
static bool ModernResult(FrondRapi* client) {
    RapiContext* rapi = &client->rapi;
    uint32_t error, ok;
    if (!rapi_buffer_read_uint32(rapi->recv_buffer, &error) || !rapi_buffer_read_uint32(rapi->recv_buffer, &ok))
        return false;
    if (!ok) rapi->last_error = error;
    return ok != 0;
}

static bool ModernCall(FrondRapi* client) { return rapi2_context_call(&client->rapi) && ModernResult(client); }

// Reads a 64 bit number sent as its low half, then its high one.
static bool ReadUint64(RapiBuffer* buffer, uint64_t* value) {
    uint32_t low, high;
    if (!rapi_buffer_read_uint32(buffer, &low) || !rapi_buffer_read_uint32(buffer, &high)) return false;
    *value = (uint64_t)high << 32 | low;
    return true;
}

static bool WriteUint64(RapiBuffer* buffer, uint64_t value) {
    return rapi_buffer_write_uint32(buffer, (uint32_t)value) && rapi_buffer_write_uint32(buffer, (uint32_t)(value >> 32));
}

bool FrondRapiGetVersion(FrondRapi* client, FrondRapiVersion* version) {
    RapiContext* rapi = &client->rapi;
    uint32_t result, size, words[5];
    if (!rapi_context_begin_command(rapi, client->legacy ? 0x3b : 0x43) ||
        !(client->legacy ? LegacyCallResult(client, &result, 0) : ModernCall(client)) ||
        !rapi_buffer_read_uint32(rapi->recv_buffer, &size) || size < sizeof(words) ||
        size > Remaining(rapi->recv_buffer)) return false;
    for (size_t i = 0; i < 5; ++i)
        if (!rapi_buffer_read_uint32(rapi->recv_buffer, &words[i])) return false;
    version->major = words[1];
    version->minor = words[2];
    version->build = words[3];
    return true;
}

bool FrondRapiGetFileTimes(FrondRapi* client, uint32_t handle, FrondRapiTimes* times) {
    RapiContext* rapi = &client->rapi;
    uint64_t* const all[] = {&times->created, &times->accessed, &times->written};
    if (!client->legacy) {
        if (!rapi_context_begin_command(rapi, 0x41) || !rapi_buffer_write_uint32(rapi->send_buffer, handle) ||
            !ModernCall(client)) return false;
        for (size_t i = 0; i < 3; ++i)
            if (!ReadUint64(rapi->recv_buffer, all[i])) return false;
        return true;
    }
    uint32_t ok;
    if (!rapi_context_begin_command(rapi, 0x39) || !rapi_buffer_write_uint32(rapi->send_buffer, handle)) return false;
    for (size_t i = 0; i < 3; ++i)
        if (!LegacyWriteOutput(rapi->send_buffer, 8)) return false;
    if (!LegacyCallResult(client, &ok, 0)) return false;
    for (size_t i = 0; i < 3; ++i) {
        const uint8_t* data;
        uint32_t size;
        if (!LegacyOptional(rapi->recv_buffer, &data, &size) || !data || size != 8) return false;
        *all[i] = (uint64_t)RequestWord(data + 4) << 32 | RequestWord(data);
    }
    return true;
}

bool FrondRapiSetWriteTime(FrondRapi* client, uint32_t handle, uint64_t written) {
    RapiContext* rapi = &client->rapi;
    RapiBuffer* send = rapi->send_buffer;
    uint32_t ok;
    if (!rapi_context_begin_command(rapi, client->legacy ? 0x3a : 0x42) || !rapi_buffer_write_uint32(send, handle))
        return false;
    // The two zeros leave the other times as they are.
    if (!client->legacy)
        return rapi_buffer_write_uint32(send, 0) && rapi_buffer_write_uint32(send, 0) &&
               rapi_buffer_write_uint32(send, 8) && WriteUint64(send, written) && ModernCall(client);
    return rapi_buffer_write_uint32(send, 0) && rapi_buffer_write_uint32(send, 0) && rapi_buffer_write_uint32(send, 1) &&
           rapi_buffer_write_uint32(send, 8) && rapi_buffer_write_uint32(send, 1) && WriteUint64(send, written) &&
           LegacyCallResult(client, &ok, 0);
}

bool FrondRapiGetStore(FrondRapi* client, uint32_t* total, uint32_t* available) {
    RapiContext* rapi = &client->rapi;
    if (!client->legacy)
        return rapi_context_begin_command(rapi, 0x39) && ModernCall(client) &&
               rapi_buffer_read_uint32(rapi->recv_buffer, total) && rapi_buffer_read_uint32(rapi->recv_buffer, available);
    uint32_t ok, size;
    const uint8_t* data;
    if (!rapi_context_begin_command(rapi, 0x29) || !LegacyWriteOutput(rapi->send_buffer, 8) ||
        !LegacyCallResult(client, &ok, 0) || !LegacyOptional(rapi->recv_buffer, &data, &size) || !data || size != 8)
        return false;
    *total = RequestWord(data);
    *available = RequestWord(data + 4);
    return true;
}

bool FrondRapiGetDiskSpace(FrondRapi* client, const uint16_t* folder, uint64_t* total, uint64_t* available) {
    RapiContext* rapi = &client->rapi;
    if (client->legacy) {
        rapi->last_error = 50;  // ERROR_NOT_SUPPORTED
        return false;
    }
    uint64_t all;
    return rapi_context_begin_command(rapi, 0x5c) && rapi2_buffer_write_string(rapi->send_buffer, folder) &&
           ModernCall(client) && ReadUint64(rapi->recv_buffer, available) && ReadUint64(rapi->recv_buffer, total) &&
           ReadUint64(rapi->recv_buffer, &all);
}

bool FrondRapiGetAttributes(FrondRapi* client, const uint16_t* path, uint32_t* attributes) {
    RapiContext* rapi = &client->rapi;
    if (client->legacy)
        return rapi_context_begin_command(rapi, 0x03) && rapi_buffer_write_string(rapi->send_buffer, path) &&
               LegacyCallResult(client, attributes, UINT32_MAX);
    uint32_t error;
    if (!rapi_context_begin_command(rapi, 0x14) || !rapi2_buffer_write_string(rapi->send_buffer, path) ||
        !rapi2_context_call(rapi) || !rapi_buffer_read_uint32(rapi->recv_buffer, &error) ||
        !rapi_buffer_read_uint32(rapi->recv_buffer, attributes)) return false;
    if (*attributes == UINT32_MAX) rapi->last_error = error;
    return *attributes != UINT32_MAX;
}

bool FrondRapiSetAttributes(FrondRapi* client, const uint16_t* path, uint32_t attributes) {
    RapiContext* rapi = &client->rapi;
    RapiBuffer* send = rapi->send_buffer;
    uint32_t ok;
    if (client->legacy)
        return rapi_context_begin_command(rapi, 0x04) && rapi_buffer_write_uint32(send, attributes) &&
               rapi_buffer_write_string(send, path) && LegacyCallResult(client, &ok, 0);
    return rapi_context_begin_command(rapi, 0x15) && rapi2_buffer_write_string(send, path) &&
           rapi_buffer_write_uint32(send, attributes) && ModernCall(client);
}

bool FrondRapiRemoveDirectory(FrondRapi* client, const uint16_t* path) {
    RapiContext* rapi = &client->rapi;
    uint32_t ok;
    if (client->legacy)
        return rapi_context_begin_command(rapi, 0x18) && rapi_buffer_write_optional_string(rapi->send_buffer, path) &&
               LegacyCallResult(client, &ok, 0);
    return rapi_context_begin_command(rapi, 0x29) && rapi2_buffer_write_string(rapi->send_buffer, path) &&
           ModernCall(client);
}

static bool LegacyStartReplication(FrondRapi* client, uint32_t* result) {
    RapiContext* rapi = &client->rapi;
    // CeStartReplication answers its BOOL with no last error.
    return rapi_context_begin_command(rapi, 0x38) && LegacyCall(client) &&
           rapi_buffer_read_uint32(rapi->recv_buffer, result);
}

static uint32_t LegacyRegOpenKey(FrondRapi* client, uint32_t key, const uint16_t* subKey, uint32_t* result) {
    RapiContext* rapi = &client->rapi;
    if (!rapi_context_begin_command(rapi, 0x1e) || !rapi_buffer_write_uint32(rapi->send_buffer, key) ||
        !rapi_buffer_write_string(rapi->send_buffer, subKey)) return ERROR_GEN_FAILURE;
    const uint32_t status = LegacyRegistryCall(client);
    if (!status && !rapi_buffer_read_uint32(rapi->recv_buffer, result)) return ERROR_GEN_FAILURE;
    return status;
}

static uint32_t LegacyRegQueryValue(FrondRapi* client, uint32_t key, const uint16_t* name, uint32_t* type,
                                    void* data, uint32_t* size) {
    RapiContext* rapi = &client->rapi;
    RapiBuffer* send = rapi->send_buffer;
    // The type, the value and its size are optional parameters, asked for here and sent back in the reply.
    if (!rapi_context_begin_command(rapi, 0x26) || !rapi_buffer_write_uint32(send, key) ||
        !rapi_buffer_write_optional_string(send, name) || !rapi_buffer_write_uint32(send, 0) ||
        !LegacyWriteOutput(send, sizeof(*type)) ||
        !(data ? LegacyWriteOutput(send, *size) : rapi_buffer_write_uint32(send, 0)) ||
        !rapi_buffer_write_uint32(send, 1) || !rapi_buffer_write_uint32(send, sizeof(*size)) ||
        !rapi_buffer_write_uint32(send, 1) || !rapi_buffer_write_uint32(send, *size)) return ERROR_GEN_FAILURE;
    // The handheld fills the reply with leftover memory when the call fails. With too small a buffer the full
    // size is real, and the value only as far as the size asked for.
    const uint32_t status = LegacyRegistryCall(client);
    if (status && status != ERROR_MORE_DATA) return status;
    const uint32_t broken = status ? status : ERROR_GEN_FAILURE;
    const uint8_t* value;
    uint32_t kind, sent, full;
    if (!LegacyOptionalUint32(rapi->recv_buffer, &kind) || !LegacyOptional(rapi->recv_buffer, &value, &sent) ||
        !LegacyOptionalUint32(rapi->recv_buffer, &full) || (status && full <= *size)) return broken;
    if (data) {
        const uint32_t count = full < *size ? full : *size;
        if (count && (!value || sent < count)) return broken;
        if (count) memcpy(data, value, count);
    }
    *type = kind;
    *size = full;
    return status;
}

static uint32_t LegacyRegCloseKey(FrondRapi* client, uint32_t key) {
    RapiContext* rapi = &client->rapi;
    if (!rapi_context_begin_command(rapi, 0x21) || !rapi_buffer_write_uint32(rapi->send_buffer, key))
        return ERROR_GEN_FAILURE;
    return LegacyRegistryCall(client);
}

static uint32_t LegacyRegCreateKey(FrondRapi* client, uint32_t key, const uint16_t* subKey, uint32_t* result) {
    RapiContext* rapi = &client->rapi;
    if (!rapi_context_begin_command(rapi, 0x20) || !rapi_buffer_write_uint32(rapi->send_buffer, key) ||
        !rapi_buffer_write_string(rapi->send_buffer, subKey) ||
        !rapi_buffer_write_uint32(rapi->send_buffer, 0)) return ERROR_GEN_FAILURE;
    // Sent without a class. The answer is the key, then whether it's new.
    const uint32_t status = LegacyRegistryCall(client);
    if (!status && !rapi_buffer_read_uint32(rapi->recv_buffer, result)) return ERROR_GEN_FAILURE;
    return status;
}

static uint32_t LegacyRegSetValue(FrondRapi* client, uint32_t key, const uint16_t* name, uint32_t type,
                                  const void* data, uint32_t size) {
    RapiContext* rapi = &client->rapi;
    RapiBuffer* send = rapi->send_buffer;
    if (!rapi_context_begin_command(rapi, 0x27) || !rapi_buffer_write_uint32(send, key) ||
        !rapi_buffer_write_optional_string(send, name) || !rapi_buffer_write_uint32(send, type) ||
        !rapi_buffer_write_optional(send, data, size, true) || !rapi_buffer_write_uint32(send, size))
        return ERROR_GEN_FAILURE;
    return LegacyRegistryCall(client);
}

static uint32_t LegacyCreateFile(FrondRapi* client, const uint16_t* path, uint32_t access, uint32_t share,
                                 uint32_t disposition, uint32_t attributes) {
    RapiContext* rapi = &client->rapi;
    RapiBuffer* send = rapi->send_buffer;
    uint32_t handle;
    if (!rapi_context_begin_command(rapi, 0x05) || !rapi_buffer_write_uint32(send, access) ||
        !rapi_buffer_write_uint32(send, share) || !rapi_buffer_write_uint32(send, disposition) ||
        !rapi_buffer_write_uint32(send, attributes) || !rapi_buffer_write_uint32(send, 0) ||
        !rapi_buffer_write_string(send, path) || !LegacyCallResult(client, &handle, INVALID_HANDLE_VALUE))
        return INVALID_HANDLE_VALUE;
    return handle;
}

static bool LegacyRead(FrondRapi* client, uint32_t handle, void* data, uint32_t capacity, uint32_t* count) {
    RapiContext* rapi = &client->rapi;
    uint32_t ok, size;
    if (!rapi_context_begin_command(rapi, 0x06) || !rapi_buffer_write_uint32(rapi->send_buffer, handle) ||
        !LegacyWriteOutput(rapi->send_buffer, capacity) || !rapi_buffer_write_uint32(rapi->send_buffer, 0) ||
        !LegacyCallResult(client, &ok, 0) || !rapi_buffer_read_uint32(rapi->recv_buffer, &size) ||
        size > capacity || !rapi_buffer_read_data(rapi->recv_buffer, data, size)) return false;
    *count = size;
    return true;
}

static bool LegacyWrite(FrondRapi* client, uint32_t handle, const void* data, uint32_t size, uint32_t* written) {
    RapiContext* rapi = &client->rapi;
    uint32_t ok;
    return rapi_context_begin_command(rapi, 0x07) && rapi_buffer_write_uint32(rapi->send_buffer, handle) &&
           rapi_buffer_write_optional_in(rapi->send_buffer, data, size) &&
           rapi_buffer_write_uint32(rapi->send_buffer, 0) && LegacyCallResult(client, &ok, 0) &&
           rapi_buffer_read_uint32(rapi->recv_buffer, written) && *written <= size;
}

static bool LegacyCloseHandle(FrondRapi* client, uint32_t handle) {
    RapiContext* rapi = &client->rapi;
    uint32_t ok;
    return rapi_context_begin_command(rapi, 0x08) && rapi_buffer_write_uint32(rapi->send_buffer, handle) &&
           LegacyCallResult(client, &ok, 0);
}

static bool LegacyMakeDirectory(FrondRapi* client, const uint16_t* path) {
    RapiContext* rapi = &client->rapi;
    uint32_t ok;
    // The last zero leaves out the security attributes.
    return (rapi_context_begin_command(rapi, 0x17) && rapi_buffer_write_optional_string(rapi->send_buffer, path) &&
            rapi_buffer_write_uint32(rapi->send_buffer, 0) && LegacyCallResult(client, &ok, 0)) ||
           rapi->last_error == ERROR_ALREADY_EXISTS;
}

static bool LegacyMove(FrondRapi* client, const uint16_t* source, const uint16_t* destination) {
    RapiContext* rapi = &client->rapi;
    uint32_t ok;
    return rapi_context_begin_command(rapi, 0x1a) && rapi_buffer_write_optional_string(rapi->send_buffer, source) &&
           rapi_buffer_write_optional_string(rapi->send_buffer, destination) && LegacyCallResult(client, &ok, 0);
}

static bool LegacyRemove(FrondRapi* client, const uint16_t* path) {
    RapiContext* rapi = &client->rapi;
    uint32_t ok;
    return rapi_context_begin_command(rapi, 0x1c) && rapi_buffer_write_optional_string(rapi->send_buffer, path) &&
           LegacyCallResult(client, &ok, 0);
}

static bool LegacySpecialFolder(FrondRapi* client, uint32_t folder, uint16_t* path, size_t capacity) {
    RapiContext* rapi = &client->rapi;
    uint32_t length;
    if (!capacity || !rapi_context_begin_command(rapi, 0x44) ||
        !rapi_buffer_write_uint32(rapi->send_buffer, folder) ||
        !rapi_buffer_write_uint32(rapi->send_buffer, (uint32_t)capacity) || !LegacyCallResult(client, &length, 0) ||
        length >= capacity || length > Remaining(rapi->recv_buffer) / 2)
        return false;
    for (uint32_t i = 0; i < length; ++i)
        if (!rapi_buffer_read_uint16(rapi->recv_buffer, &path[i])) return false;
    path[length] = 0;
    return path[0] != 0;
}

// True when the pattern's folder is there. RAPI 1 lists a missing folder as an empty one.
static bool LegacyFolderExists(FrondRapi* client, const uint16_t* pattern) {
    RapiContext* rapi = &client->rapi;
    RapiBuffer* send = rapi->send_buffer;
    const uint16_t zero = 0;
    uint32_t length = 0, attributes;
    for (uint32_t i = 0; pattern[i]; ++i)
        if (pattern[i] == '\\') length = i;
    if (!length) return true;
    // CeGetFileAttributes
    return rapi_context_begin_command(rapi, 0x03) && rapi_buffer_write_uint32(send, 1) &&
           rapi_buffer_write_uint32(send, length + 1) && rapi_buffer_write_data(send, pattern, length * sizeof(*pattern)) &&
           rapi_buffer_write_data(send, &zero, sizeof(zero)) && LegacyCallResult(client, &attributes, UINT32_MAX) &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY);
}

static bool LegacyList(FrondRapi* client, const uint16_t* pattern, FrondRapiTimedEntry entry, void* context) {
    RapiContext* rapi = &client->rapi;
    RapiBuffer* reply = rapi->recv_buffer;
    // CeFindAllFiles requests the name, attributes, last write time and full size, and answers no last error.
    const uint32_t flags = 0xb9;
    const size_t entryWords = 6;
    uint32_t count;
    if (!rapi_context_begin_command(rapi, 0x09) || !rapi_buffer_write_string(rapi->send_buffer, pattern) ||
        !rapi_buffer_write_uint32(rapi->send_buffer, flags) || !LegacyCall(client) ||
        !rapi_buffer_read_uint32(reply, &count) || count > entryLimit ||
        count > Remaining(reply) / (entryWords * sizeof(uint32_t))) return false;
    if (!count) return LegacyFolderExists(client, pattern);
    for (uint32_t i = 0; i < count; ++i) {
        // The name's length in characters with its ending zero, attributes, time (low, high), size (high, low).
        uint32_t words[6];
        uint16_t name[260];
        for (size_t j = 0; j < entryWords; ++j)
            if (!rapi_buffer_read_uint32(reply, &words[j])) return false;
        const uint32_t length = words[0];
        if (!length || length > sizeof(name) / sizeof(*name)) return false;
        for (uint32_t j = 0; j < length; ++j)
            if (!rapi_buffer_read_uint16(reply, &name[j])) return false;
        if (name[length - 1] != 0 ||
            !entry(context, name, length - 1, words[1], (uint64_t)words[4] << 32 | words[5],
                   (uint64_t)words[3] << 32 | words[2])) return false;
    }
    return true;
}

static bool LegacyRun(FrondRapi* client, const uint16_t* path, const uint16_t* args) {
    RapiContext* rapi = &client->rapi;
    uint32_t ok, size;
    const uint8_t* info;
    // CeCreateProcess. The seven zeros are the parameters Windows CE has no use for, and the
    // handheld sends back the process and thread handles.
    if (!rapi_context_begin_command(rapi, 0x19) || !rapi_buffer_write_optional_string(rapi->send_buffer, path) ||
        !rapi_buffer_write_optional_string(rapi->send_buffer, args)) return false;
    for (int i = 0; i < 7; ++i)
        if (!rapi_buffer_write_uint32(rapi->send_buffer, 0)) return false;
    if (!LegacyWriteOutput(rapi->send_buffer, sizeof(PROCESS_INFORMATION)) || !LegacyCallResult(client, &ok, 0) ||
        !LegacyOptional(rapi->recv_buffer, &info, &size)) return false;
    if (!info) return true;
    uint32_t handles[2];
    if (size < sizeof(PROCESS_INFORMATION)) return false;
    memcpy(handles, info, sizeof(handles));
    for (int i = 1; i >= 0; --i)
        if (handles[i]) LegacyCloseHandle(client, letoh32(handles[i]));
    rapi->last_error = 0;
    return true;
}

bool FrondRapiReady(FrondRapi* client) {
    if (client->legacy) return LegacyReady(client);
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
    if (client->legacy) return LegacyUnsupported(client);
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
    if (client->legacy) return LegacyUnsupported(client);
    RapiContext* rapi = &client->rapi;
    // CeSyncStart: the device hands params to its ActiveSync application.
    return rapi_context_begin_command(rapi, 0x59) && rapi2_buffer_write_string(rapi->send_buffer, params) &&
           rapi2_context_call(rapi) && rapi_buffer_read_uint32(rapi->recv_buffer, &rapi->last_error) &&
           rapi_buffer_read_uint32(rapi->recv_buffer, result);
}

bool FrondRapiStartReplication(FrondRapi* client, uint32_t* result) {
    if (client->legacy) return LegacyStartReplication(client, result);
    RapiContext* rapi = &client->rapi;
    // CeStartReplication: posts start replication to the device's ActiveSync window.
    return rapi_context_begin_command(rapi, 0x02) && rapi2_context_call(rapi) &&
           rapi_buffer_read_uint32(rapi->recv_buffer, &rapi->last_error) &&
           rapi_buffer_read_uint32(rapi->recv_buffer, result);
}

bool FrondRapiSyncResume(FrondRapi* client, uint32_t* result) {
    if (client->legacy) return LegacyUnsupported(client);
    RapiContext* rapi = &client->rapi;
    // CeSyncResume: lets the device start desktop syncs again.
    return rapi_context_begin_command(rapi, 0x10) && rapi2_context_call(rapi) &&
           rapi_buffer_read_uint32(rapi->recv_buffer, &rapi->last_error) &&
           rapi_buffer_read_uint32(rapi->recv_buffer, result);
}

bool FrondRapiSyncPause(FrondRapi* client, uint32_t* result) {
    if (client->legacy) return LegacyUnsupported(client);
    RapiContext* rapi = &client->rapi;
    // CeSyncPause: holds the device's desktop syncs until CeSyncResume.
    return rapi_context_begin_command(rapi, 0x0f) && rapi2_context_call(rapi) &&
           rapi_buffer_read_uint32(rapi->recv_buffer, &rapi->last_error) &&
           rapi_buffer_read_uint32(rapi->recv_buffer, result);
}

uint32_t FrondRapiRegOpenKey(FrondRapi* client, uint32_t key, const uint16_t* subKey, uint32_t* result) {
    if (client->legacy) return LegacyRegOpenKey(client, key, subKey, result);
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
    if (client->legacy) return LegacyRegQueryValue(client, key, name, type, data, size);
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
    if (client->legacy) return LegacyRegCloseKey(client, key);
    RapiContext* rapi = &client->rapi;
    int32_t status = 31;
    if (!rapi_context_begin_command(rapi, 0x32) || !rapi_buffer_write_uint32(rapi->send_buffer, key) ||
        !rapi2_context_call(rapi) || !rapi_buffer_read_uint32(rapi->recv_buffer, &rapi->last_error) ||
        !rapi_buffer_read_int32(rapi->recv_buffer, &status)) return 31;
    return (uint32_t)status;
}

uint32_t FrondRapiRegCreateKey(FrondRapi* client, uint32_t key, const uint16_t* subKey, uint32_t* result) {
    if (client->legacy) return LegacyRegCreateKey(client, key, subKey, result);
    client->rapi.last_error = 50;  // ERROR_NOT_SUPPORTED
    return 50;
}

uint32_t FrondRapiRegSetValue(FrondRapi* client, uint32_t key, const uint16_t* name, uint32_t type, const void* data,
                              uint32_t size) {
    if (client->legacy) return LegacyRegSetValue(client, key, name, type, data, size);
    client->rapi.last_error = 50;
    return 50;
}

static uint32_t CreateFile(FrondRapi* client, const uint16_t* path, uint32_t access, uint32_t share,
                           uint32_t disposition, uint32_t attributes) {
    if (client->legacy) return LegacyCreateFile(client, path, access, share, disposition, attributes);
    return _CeCreateFile2(&client->rapi, path, access, share, NULL, disposition, attributes, 0);
}

uint32_t FrondRapiOpenFile(FrondRapi* client, const uint16_t* path) {
    return CreateFile(client, path, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL);
}

bool FrondRapiRead(FrondRapi* client, uint32_t handle, void* data, uint32_t capacity, uint32_t* count) {
    if (client->legacy) return LegacyRead(client, handle, data, capacity, count);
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
    if (client->legacy) return LegacyMakeDirectory(client, path);
    return FileCommand(client, 0x28, path, NULL) || client->rapi.last_error == ERROR_ALREADY_EXISTS;
}

bool FrondRapiMove(FrondRapi* client, const uint16_t* source, const uint16_t* destination) {
    if (client->legacy) return LegacyMove(client, source, destination);
    return FileCommand(client, 0x2b, source, destination);
}

bool FrondRapiSpecialFolder(FrondRapi* client, uint32_t folder, uint16_t* path, size_t capacity) {
    if (client->legacy) return LegacySpecialFolder(client, folder, path, capacity);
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

static bool ModernList(FrondRapi* client, const uint16_t* pattern, bool times, FrondRapiTimedEntry entry, void* context) {
    RapiContext* rapi = &client->rapi;
    RapiBuffer* reply = rapi->recv_buffer;
    // CeFindAllFiles requests the name, attributes and full size, and the last write time (0x8) if it's wanted.
    const uint32_t flags = times ? 0xb9 : 0xb1;
    uint32_t status, count;
    if (!rapi_context_begin_command(rapi, 0x1a) ||
        !rapi2_buffer_write_string(rapi->send_buffer, pattern) ||
        !rapi_buffer_write_uint32(rapi->send_buffer, flags) || !rapi2_context_call(rapi) ||
        !rapi_buffer_read_uint32(reply, &rapi->last_error) ||
        !rapi_buffer_read_uint32(reply, &status) ||
        !rapi_buffer_read_uint32(reply, &count) || count > entryLimit ||
        // The shortest entry is a name of just its ending zero.
        count > Remaining(reply) / (times ? 26 : 18))
        return false;
    if (rapi->last_error) return rapi->last_error == ERROR_FILE_NOT_FOUND && !count;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t length, attributes, high, low;
        uint64_t written = 0;
        uint16_t name[260];
        if (!rapi_buffer_read_uint32(reply, &length) || length < 2 ||
            length > sizeof(name) || length % 2 ||
            !rapi_buffer_read_uint32(reply, &attributes) ||
            (times && !ReadUint64(reply, &written)) ||
            !rapi_buffer_read_uint32(reply, &high) ||
            !rapi_buffer_read_uint32(reply, &low))
            return false;
        for (size_t j = 0; j < length / 2; ++j) {
            uint8_t word[2];
            if (!rapi_buffer_read_data(reply, word, sizeof(word))) return false;
            name[j] = (uint16_t)word[0] | ((uint16_t)word[1] << 8);
        }
        if (name[length / 2 - 1] != 0 || !entry(context, name, length / 2 - 1, attributes,
                                               ((uint64_t)high << 32) | low, written))
            return false;
    }
    return true;
}

bool FrondRapiListTimes(FrondRapi* client, const uint16_t* pattern, FrondRapiTimedEntry entry, void* context) {
    return client->legacy ? LegacyList(client, pattern, entry, context) : ModernList(client, pattern, true, entry, context);
}

typedef struct {
    FrondRapiEntry entry;
    void* context;
} PlainEntry;

static bool WithoutTime(void* context, const uint16_t* name, size_t length, uint32_t attributes, uint64_t size,
                        uint64_t written) {
    const PlainEntry* plain = context;
    (void)written;
    return plain->entry(plain->context, name, length, attributes, size);
}

bool FrondRapiList(FrondRapi* client, const uint16_t* pattern, FrondRapiEntry entry, void* context) {
    PlainEntry plain = {entry, context};
    return client->legacy ? LegacyList(client, pattern, WithoutTime, &plain)
                          : ModernList(client, pattern, false, WithoutTime, &plain);
}

uint32_t FrondRapiReplace(FrondRapi* client, const uint16_t* path) {
    return CreateFile(client, path, GENERIC_WRITE, 0, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL);
}

uint32_t FrondRapiCreate(FrondRapi* client, const uint16_t* path) {
    return CreateFile(client, path, GENERIC_WRITE, 0, CREATE_NEW, FILE_ATTRIBUTE_NORMAL);
}

uint32_t FrondRapiCreateHidden(FrondRapi* client, const uint16_t* path) {
    return CreateFile(client, path, GENERIC_WRITE, 0, CREATE_NEW, FILE_ATTRIBUTE_HIDDEN);
}

bool FrondRapiWrite(FrondRapi* client, uint32_t handle, const void* data, uint32_t size) {
    uint32_t written = 0;
    if (client->legacy) return LegacyWrite(client, handle, data, size, &written) && written == size;
    return _CeWriteFile2(&client->rapi, handle, data, size, &written, NULL) && written == size;
}

bool FrondRapiWritePart(FrondRapi* client, uint32_t handle, const void* data, uint32_t size, uint32_t* written) {
    if (client->legacy) return LegacyWrite(client, handle, data, size, written);
    RapiContext* rapi = &client->rapi;
    return rapi_context_begin_command(rapi, 0x18) && rapi_buffer_write_uint32(rapi->send_buffer, handle) &&
           rapi_buffer_write_uint32(rapi->send_buffer, size) && rapi_buffer_write_data(rapi->send_buffer, data, size) &&
           ModernCall(client) && rapi_buffer_read_uint32(rapi->recv_buffer, written) && *written <= size;
}

uint32_t FrondRapiOpenForTimes(FrondRapi* client, const uint16_t* path) {
    // Reading the times needs read access as well.
    return CreateFile(client, path, GENERIC_READ | GENERIC_WRITE, 0, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL);
}

bool FrondRapiCloseFile(FrondRapi* client, uint32_t handle) {
    if (client->legacy) return LegacyCloseHandle(client, handle);
    return _CeCloseHandle2(&client->rapi, handle);
}

bool FrondRapiRemove(FrondRapi* client, const uint16_t* path) {
    if (client->legacy) return LegacyRemove(client, path);
    return _CeDeleteFile2(&client->rapi, path);
}

bool FrondRapiRun(FrondRapi* client, const uint16_t* path, const uint16_t* args) {
    if (client->legacy) return LegacyRun(client, path, args);
    PROCESS_INFORMATION info = {0};
    if (!_CeCreateProcess2(&client->rapi, path, args, NULL, NULL, false, 0, NULL, NULL, NULL, &info))
        return false;
    if (info.hThread) _CeCloseHandle2(&client->rapi, info.hThread);
    if (info.hProcess) _CeCloseHandle2(&client->rapi, info.hProcess);
    return true;
}
