#include "live_io.hpp"
#include "native_object.hpp"
#include "native_text.hpp"

#include <iostream>
#include <string>
#include <utility>
#include <vector>

extern "C" void salus_live_set_args(std::int32_t argc, const char* const* argv) {
    std::vector<std::string> args;
    if (argc > 1 && argv) {
        args.reserve(static_cast<std::size_t>(argc - 1));
        for (std::int32_t i = 1; i < argc; ++i) args.emplace_back(argv[i] ? argv[i] : "");
    }
    salus::live_io::set_program_args(std::move(args));
}

extern "C" std::int32_t salus_live_task_options(std::int32_t argc, const char* const* argv) {
    for (std::int32_t i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--") break;
        if (arg == "--record" || arg == "--embed-input" || arg == "--schedule-path") {
            std::cerr << "salus: binary I/O is unavailable in recording or replay\n";
            return 0;
        }
    }
    return 1;
}

extern "C" [[noreturn]] void salus_raise(const char*, std::int32_t, std::int32_t, const char*);

extern "C" std::int32_t salus_live_call(
    std::int32_t op, std::int32_t a, std::int32_t b, std::int32_t c, std::int32_t d,
    salus::native::Object* first, salus::native::Object* second,
    const salus::native::Text* text, const salus::native::Text* extra_text,
    void* output, const char* source, std::int32_t line, std::int32_t column) {
    const auto operation = static_cast<salus::live_io::Op>(op);
    if (salus::live_io::may_block(operation)) std::cout.flush();
    try {
        const std::string_view input = text && text->size > 0
            ? std::string_view(text->bytes, static_cast<std::size_t>(text->size))
            : std::string_view{};
        const std::string_view extra = extra_text && extra_text->size > 0
            ? std::string_view(extra_text->bytes, static_cast<std::size_t>(extra_text->size))
            : std::string_view{};
        auto result = salus::live_io::call(operation, {a, b, c, d},
                                           {first ? first->resource.get() : nullptr,
                                            second ? second->resource.get() : nullptr}, input, extra);
        if (result.resource) {
            auto object = std::make_unique<salus::native::Object>();
            object->created = {line, column};
            object->resource = std::move(result.resource);
            *static_cast<salus::native::Object**>(output) = object.release();
        } else if (result.text) {
            *static_cast<salus::native::Text**>(output) = salus::native::make_text(std::move(*result.text));
        } else if (result.has_i64 && output) {
            *static_cast<std::int64_t*>(output) = result.integer64;
        }
        return result.integer;
    } catch (const salus::live_io::Error& error) {
        salus_raise(source, line, column, error.what());
    } catch (const std::bad_alloc&) {
        salus_raise(source, line, column, "binary I/O allocation failed");
    }
}
