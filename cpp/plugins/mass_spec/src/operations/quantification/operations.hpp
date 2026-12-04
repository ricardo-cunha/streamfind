#pragma once

#include "streamfind/export.hpp"
#include "streamfind/sdk/plugin_project_access.hpp"

namespace streamfind::mass_spec::quantification
{
STREAMFIND_DOMAIN_API Json set_mrm_quantification_method(sdk::PluginProjectAccess &, const Json &);
STREAMFIND_DOMAIN_API Json quantify(sdk::PluginProjectAccess &, const Json &);
STREAMFIND_DOMAIN_API Json mrm_calibration(sdk::PluginProjectAccess &, const Json &);
STREAMFIND_DOMAIN_API Json mrm_quantification(sdk::PluginProjectAccess &, const Json &);
STREAMFIND_DOMAIN_API Json save_mrm_calibration(sdk::PluginProjectAccess &, const Json &);
STREAMFIND_DOMAIN_API Json load_mrm_calibration(sdk::PluginProjectAccess &, const Json &);
}
