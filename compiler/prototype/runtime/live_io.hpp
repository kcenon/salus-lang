#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace salus::live_io {

enum class Op : std::int32_t {
    BytesNew, BytesFromText, BytesLen, BytesGet, BytesPush, BytesClear,
    Listen, Port, Accept, Connect, Read, Write,
    BytesToText, FileRead, FilePublishNew, TryConnect, ConnectStatus,
    TermIsTty, TermOpen, TermCols, TermRows, TermWrite, TermReadEvent,
    EnvArgCount, EnvArg, EnvHas, EnvGet, IoEprintln, TimeNowUnixMs, TimeMonotonicMs,
    FileWrite, FileAppend, FileExists, FileSize, FileRemove, FsMkdirAll, FsListDir,
    MapNew, MapSet, MapGet, MapHas, MapRemove, MapLen, MapKeys,
    JsonValid, JsonHas, JsonGetStr, JsonGetI64, JsonEscape,
    ListenAddr, ConnectAddr, TryConnectAddr,
    JsonIsStr, JsonIsI64, JsonArrayLen, JsonGetNumStr,
    BytesIsValidUtf8,
};

// Pin all Op discriminants so recording / native runtime ABI cannot silently shift.
static_assert(static_cast<std::int32_t>(Op::BytesNew) == 0);
static_assert(static_cast<std::int32_t>(Op::BytesFromText) == 1);
static_assert(static_cast<std::int32_t>(Op::BytesLen) == 2);
static_assert(static_cast<std::int32_t>(Op::BytesGet) == 3);
static_assert(static_cast<std::int32_t>(Op::BytesPush) == 4);
static_assert(static_cast<std::int32_t>(Op::BytesClear) == 5);
static_assert(static_cast<std::int32_t>(Op::Listen) == 6);
static_assert(static_cast<std::int32_t>(Op::Port) == 7);
static_assert(static_cast<std::int32_t>(Op::Accept) == 8);
static_assert(static_cast<std::int32_t>(Op::Connect) == 9);
static_assert(static_cast<std::int32_t>(Op::Read) == 10);
static_assert(static_cast<std::int32_t>(Op::Write) == 11);
static_assert(static_cast<std::int32_t>(Op::BytesToText) == 12);
static_assert(static_cast<std::int32_t>(Op::FileRead) == 13);
static_assert(static_cast<std::int32_t>(Op::FilePublishNew) == 14);
static_assert(static_cast<std::int32_t>(Op::TryConnect) == 15);
static_assert(static_cast<std::int32_t>(Op::ConnectStatus) == 16);
static_assert(static_cast<std::int32_t>(Op::TermIsTty) == 17);
static_assert(static_cast<std::int32_t>(Op::TermOpen) == 18);
static_assert(static_cast<std::int32_t>(Op::TermCols) == 19);
static_assert(static_cast<std::int32_t>(Op::TermRows) == 20);
static_assert(static_cast<std::int32_t>(Op::TermWrite) == 21);
static_assert(static_cast<std::int32_t>(Op::TermReadEvent) == 22);
static_assert(static_cast<std::int32_t>(Op::EnvArgCount) == 23);
static_assert(static_cast<std::int32_t>(Op::EnvArg) == 24);
static_assert(static_cast<std::int32_t>(Op::EnvHas) == 25);
static_assert(static_cast<std::int32_t>(Op::EnvGet) == 26);
static_assert(static_cast<std::int32_t>(Op::IoEprintln) == 27);
static_assert(static_cast<std::int32_t>(Op::TimeNowUnixMs) == 28);
static_assert(static_cast<std::int32_t>(Op::TimeMonotonicMs) == 29);
static_assert(static_cast<std::int32_t>(Op::FileWrite) == 30);
static_assert(static_cast<std::int32_t>(Op::FileAppend) == 31);
static_assert(static_cast<std::int32_t>(Op::FileExists) == 32);
static_assert(static_cast<std::int32_t>(Op::FileSize) == 33);
static_assert(static_cast<std::int32_t>(Op::FileRemove) == 34);
static_assert(static_cast<std::int32_t>(Op::FsMkdirAll) == 35);
static_assert(static_cast<std::int32_t>(Op::FsListDir) == 36);
static_assert(static_cast<std::int32_t>(Op::MapNew) == 37);
static_assert(static_cast<std::int32_t>(Op::MapSet) == 38);
static_assert(static_cast<std::int32_t>(Op::MapGet) == 39);
static_assert(static_cast<std::int32_t>(Op::MapHas) == 40);
static_assert(static_cast<std::int32_t>(Op::MapRemove) == 41);
static_assert(static_cast<std::int32_t>(Op::MapLen) == 42);
static_assert(static_cast<std::int32_t>(Op::MapKeys) == 43);
static_assert(static_cast<std::int32_t>(Op::JsonValid) == 44);
static_assert(static_cast<std::int32_t>(Op::JsonHas) == 45);
static_assert(static_cast<std::int32_t>(Op::JsonGetStr) == 46);
static_assert(static_cast<std::int32_t>(Op::JsonGetI64) == 47);
static_assert(static_cast<std::int32_t>(Op::JsonEscape) == 48);
static_assert(static_cast<std::int32_t>(Op::ListenAddr) == 49);
static_assert(static_cast<std::int32_t>(Op::ConnectAddr) == 50);
static_assert(static_cast<std::int32_t>(Op::TryConnectAddr) == 51);
static_assert(static_cast<std::int32_t>(Op::JsonIsStr) == 52);
static_assert(static_cast<std::int32_t>(Op::JsonIsI64) == 53);
static_assert(static_cast<std::int32_t>(Op::JsonArrayLen) == 54);
static_assert(static_cast<std::int32_t>(Op::JsonGetNumStr) == 55);
static_assert(static_cast<std::int32_t>(Op::BytesIsValidUtf8) == 56);

void set_program_args(std::vector<std::string> args);

constexpr bool may_block(Op op) {
    return op == Op::Accept || op == Op::Connect || op == Op::TryConnect ||
           op == Op::ConnectAddr || op == Op::TryConnectAddr || op == Op::Read || op == Op::Write ||
           op == Op::FileRead || op == Op::FilePublishNew || op == Op::FileWrite || op == Op::FileAppend ||
           op == Op::FileExists || op == Op::FileSize || op == Op::FileRemove || op == Op::FsMkdirAll ||
           op == Op::FsListDir || op == Op::TermWrite || op == Op::TermReadEvent || op == Op::IoEprintln;
}

constexpr bool is_async_socket_op(Op op) {
    return op == Op::Accept || op == Op::Connect || op == Op::TryConnect ||
           op == Op::ConnectAddr || op == Op::TryConnectAddr || op == Op::Read || op == Op::Write;
}

constexpr bool allocates_memory(Op op) {
    switch (op) {
    case Op::BytesNew:
    case Op::BytesFromText:
    case Op::BytesPush:
    case Op::BytesToText:
    case Op::Listen:
    case Op::ListenAddr:
    case Op::Accept:
    case Op::Connect:
    case Op::TryConnect:
    case Op::ConnectAddr:
    case Op::TryConnectAddr:
    case Op::FileRead:
    case Op::FsListDir:
    case Op::TermOpen:
    case Op::TermReadEvent:
    case Op::EnvArg:
    case Op::EnvGet:
    case Op::MapNew:
    case Op::MapSet:
    case Op::MapGet:
    case Op::MapKeys:
    case Op::JsonGetStr:
    case Op::JsonEscape:
    case Op::JsonGetNumStr:
        return true;
    default:
        return false;
    }
}

enum class Kind { Bytes, Listener, Stream, Terminal, StrMap };

struct Resource {
    explicit Resource(Kind type) : kind(type) {}
    virtual ~Resource() = default;
    const Kind kind;
};

struct Error : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct Result {
    std::int32_t integer = 0;
    std::unique_ptr<Resource> resource;
    std::optional<std::string> text{};
    std::int64_t integer64 = 0;
    bool has_i64 = false;
};

using Scalars = std::array<std::int32_t, 4>;
using Resources = std::array<Resource*, 4>;
Result call(Op op, const Scalars& scalars, const Resources& resources,
            std::string_view bytes, std::string_view extra = {});

struct AsyncOp {
    struct PollStep {
        bool done = false;
        Result result{};
        int wait_fd = -1;
        bool wait_write = false;
        std::chrono::steady_clock::time_point deadline{};
    };
    virtual ~AsyncOp() = default;
    virtual PollStep advance(std::int32_t io_status) = 0;
};

std::unique_ptr<AsyncOp> start_async(Op op, const Scalars& scalars, const Resources& resources,
                                     std::string_view bytes, std::string_view extra = {});

// Strict JSON object inspection helpers reusing Parser (rejects duplicate keys and trailing tokens).
std::optional<bool> json_get_bool(std::string_view text, std::string_view path);
std::optional<std::string> json_get_string(std::string_view text, std::string_view path);
std::optional<std::int64_t> json_get_int(std::string_view text, std::string_view path);
std::optional<std::size_t> json_array_len(std::string_view text, std::string_view path);
std::optional<std::vector<std::string>> json_object_keys(std::string_view text, std::string_view path);

// Copies raw bytes from a live_io::Kind::Bytes resource and immediately zeroes its source buffer.
bool extract_and_wipe_bytes(Resource* resource, std::vector<std::uint8_t>& out);

} // namespace salus::live_io
