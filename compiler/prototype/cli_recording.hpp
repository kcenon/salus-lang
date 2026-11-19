#pragma once

#include "recording.hpp"
#include "syntax.hpp"

namespace salus::cli {

// Exactly one of destination and playback is supplied. Returns normally on a debugger disconnect.
void recorded_run(const Program& program, const std::string& source, const std::string& path,
                  const std::optional<std::string>& destination, replay::Recording* playback,
                  const std::optional<std::string>& input_file, bool embed, bool mir,
                  bool debug, bool editor, std::ostream* hits, RunOptions options);

} // namespace salus::cli
