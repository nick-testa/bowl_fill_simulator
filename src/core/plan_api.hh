#pragma once

#include "curves.hh"
#include "menu_model.hh"
#include "simulator.hh"

#include <string>
#include <vector>

namespace bowlfill
{

///
/// Volume Fill as a JSON request and response, for scripts and other services: send a bowl's
/// ingredients and ordered grams, get back the grams to dispense. Field names follow lab37 and
/// its Catalog (sauce_cup_ml, piece_above_food_share, bowls/<BowlSize>), and volumes are in ml.
///
/// Anything the request leaves out takes the app's value: ingredients are looked up in the
/// loaded menus (kind, step_g, max_g, piece height) and the measured curves, and the settings
/// are the ones last set in the window. See plan_api_help() for the format.
///
struct PlanDefaults
{
    /// The window's settings: cups, pieces, compression and dispense variation. The bowl and
    /// lid come from the chosen bowl size.
    SimSettings settings;
    VolumeFillSettings volume_fill;
    /// Each size with its saved measurements; the first is the fallback.
    std::vector<BowlSize> bowl_sizes;
    std::string bowl_size; ///< the size the window has picked
};

struct PlanContext
{
    const CurveSet *curves = nullptr;
    /// Searched in order, for ingredients a request names without a brand.
    const std::vector<Menu> *menus = nullptr;
    PlanDefaults defaults;
};

struct PlanReply
{
    bool ok = false;  ///< false: a bad request, and `body` says why
    std::string body; ///< JSON
};

/// One bowl, or an array of bowls answered as an array.
PlanReply plan_volume_fill_json(const std::string &request, const PlanContext &context);

/// The ingredients the menus know, as JSON: name, kind, step_g, max_g and brands. Limited to
/// one brand when `brand` is not empty.
std::string list_ingredients_json(const PlanContext &context, const std::string &brand = {});

/// The request and response format, for --help and GET /.
std::string plan_api_help();

} // namespace bowlfill
