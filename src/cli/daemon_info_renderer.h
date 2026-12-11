#pragma once

#include "daemon_info.h"

#include <string>

namespace pm_tiny { namespace cli {

std::string render_daemon_info(const daemon_info_snapshot &snapshot, bool json);
std::string render_daemon_capabilities(const daemon_info_snapshot &snapshot);

} } // namespace pm_tiny::cli
