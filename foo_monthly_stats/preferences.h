#pragma once
#include "stdafx.h"

namespace fms
{

    // Settings exposed via cfg_var (persistent across foobar2000 sessions).
    // Global accessors declared here, defined in preferences.cpp.

    extern cfg_var_modern::cfg_string g_cfg_db_path;
    extern cfg_var_modern::cfg_int g_cfg_export_track_limit; // 10 / 25 / 50 / 100, 0 = all (set from the dashboard)

    // Returns the effective DB path (default = profile dir / foo_monthly_stats.db)
    std::string effectiveDbPath();

} // namespace fms
