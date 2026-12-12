#pragma once

#include <array>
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
    JsonIsStr, JsonIsI64,
    ListenAddr, ConnectAddr, TryConnectAddr,
};

void set_program_args(std::vector<std::string> args);

constexpr bool may_block(Op op) {
    return op == Op::Accept || op == Op::Connect || op == Op::TryConnect ||
           op == Op::ConnectAddr || op == Op::TryConnectAddr || op == Op::Read || op == Op::Write ||
           op == Op::FileRead || op == Op::FilePublishNew || op == Op::FileWrite || op == Op::FileAppend ||
           op == Op::FileExists || op == Op::FileSize || op == Op::FileRemove || op == Op::FsMkdirAll ||
           op == Op::FsListDir || op == Op::TermWrite || op == Op::TermReadEvent || op == Op::IoEprintln;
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

} // namespace salus::live_io
