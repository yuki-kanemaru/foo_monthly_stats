#include "stdafx.h"
#include "version.h"

// Component declaration
DECLARE_COMPONENT_VERSION(
    "Monthly Stats",
    FMS_VERSION,
    "foo_monthly_stats\n"
    "Visualizes monthly play counts for foobar2000 1.6+\n"
    "License: MIT\n"
    "https://github.com/shirafukayayoi/foo_monthly_stats");

VALIDATE_COMPONENT_FILENAME("foo_monthly_stats.dll");

FOOBAR2000_IMPLEMENT_CFG_VAR_DOWNGRADE;
