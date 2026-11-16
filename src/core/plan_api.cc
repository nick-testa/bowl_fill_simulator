#include "plan_api.hh"

#include "manual_entry.hh"
#include "text.hh"

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <optional>
#include <stdexcept>

#include <nlohmann/json.hpp>

namespace bowlfill
{

namespace
{

using nlohmann::json;

/// A request the API turns away, with a message for the caller.
struct BadRequest : std::runtime_error
{
    using std::runtime_error::runtime_error;
};

double ml(double oz)
{
    return std::round(oz * CurveSet::kMlPerFlOz * 10.0) / 10.0;
}

std::string status_name(VolumeFillStatus s)
{
    // lab37's VolumeFillStatus enumerators.
    switch (s)
    {
    case VolumeFillStatus::FilledToLimit:
        return "FilledToLimit";
    case VolumeFillStatus::AtMax:
        return "AtMax";
    case VolumeFillStatus::SteppedDown:
        return "SteppedDown";
    case VolumeFillStatus::StillOver:
        return "StillOver";
    }
    return {};
}

std::string kind_name(Kind k)
{
    switch (k)
    {
    case Kind::Base:
        return "base";
    case Kind::Protein:
        return "protein";
    case Kind::Topping:
        return "topping";
    }
    return {};
}

/// "base", "protein", "topping" or "sauce", in any case and singular or plural, as lab37 reads a
/// Catalog category_name.
std::string parse_kind(std::string text)
{
    text = to_lower(trim(text));
    if (!text.empty() && text.back() == 's')
    {
        text.pop_back();
    }
    if (text == "base" || text == "protein" || text == "topping" || text == "sauce")
    {
        return text;
    }
    throw BadRequest(std::format("kind \"{}\" is not base, protein, topping or sauce", text));
}

Kind to_kind(const std::string &kind)
{
    return kind == "base" ? Kind::Base : kind == "protein" ? Kind::Protein : Kind::Topping;
}

/// An optional number, which must be a number when present and within [lo, hi].
std::optional<double> number(const json &j, const char *key, double lo, double hi, const std::string &where = {})
{
    const auto it = j.find(key);
    if (it == j.end() || it->is_null())
    {
        return std::nullopt;
    }
    if (!it->is_number())
    {
        throw BadRequest(std::format("{}{} must be a number", where, key));
    }
    const double v = it->get<double>();
    if (!std::isfinite(v) || v < lo || v > hi)
    {
        throw BadRequest(std::format("{}{} is {}; it must be within [{}, {}]", where, key, v, lo, hi));
    }
    return v;
}

std::optional<bool> flag(const json &j, const char *key)
{
    const auto it = j.find(key);
    if (it == j.end() || it->is_null())
    {
        return std::nullopt;
    }
    if (!it->is_boolean())
    {
        throw BadRequest(std::format("{} must be true or false", key));
    }
    return it->get<bool>();
}

std::optional<std::string> text(const json &j, const char *key, const std::string &where = {})
{
    const auto it = j.find(key);
    if (it == j.end() || it->is_null())
    {
        return std::nullopt;
    }
    if (!it->is_string())
    {
        throw BadRequest(std::format("{}{} must be a string", where, key));
    }
    return it->get<std::string>();
}

/// An ingredient as a menu knows it.
struct Known
{
    const Menu *menu = nullptr;
    const Ingredient *ingredient = nullptr; ///< null for a sauce
    std::string name;                       ///< the name the simulator uses
    bool sauce = false;
};

bool brand_matches(const Menu &m, const std::string &brand)
{
    if (brand.empty())
    {
        return m.brand != kManualEntryBrand;
    }
    return iequals(m.brand, brand);
}

/// The first menu (of `brand`, when given) that spells or maps an ingredient as `wanted`.
std::optional<Known> find_known(const std::vector<Menu> &menus, const std::string &wanted, const std::string &brand)
{
    for (const Menu &m : menus)
    {
        if (!brand_matches(m, brand))
        {
            continue;
        }
        for (const MenuName &n : m.names)
        {
            if (!iequals(n.raw, wanted) && !iequals(n.name, wanted))
            {
                continue;
            }
            if (n.kind == "sauce" || m.is_sauce(n.name))
            {
                return Known{&m, nullptr, n.name, true};
            }
            if (const Ingredient *ing = m.find(n.name))
            {
                return Known{&m, ing, n.name, false};
            }
        }
        for (const auto &[name, ing] : m.ingredients)
        {
            if (iequals(name, wanted))
            {
                return Known{&m, &ing, name, false};
            }
        }
        for (const std::string &s : m.sauces)
        {
            if (iequals(s, wanted))
            {
                return Known{&m, nullptr, s, true};
            }
        }
    }
    return std::nullopt;
}

const BowlSize &pick_bowl_size(const PlanDefaults &d, const std::string &wanted)
{
    for (const BowlSize &b : d.bowl_sizes)
    {
        if (iequals(b.name, wanted) || iequals(b.label, wanted) || iequals(replace_all(b.label, " ", ""), wanted))
        {
            return b;
        }
    }
    std::vector<std::string> names;
    for (const BowlSize &b : d.bowl_sizes)
    {
        names.push_back(b.name);
    }
    throw BadRequest(std::format("bowl_size \"{}\" is not one of {}", wanted, join(names, ", ")));
}

json plan_one(const json &req, const PlanContext &ctx)
{
    if (!req.is_object())
    {
        throw BadRequest("a bowl must be a JSON object");
    }
    const PlanDefaults &d = ctx.defaults;
    std::vector<std::string> warnings;

    // ---- settings: the window's, then the request's
    SimSettings s = d.settings;
    VolumeFillSettings vf = d.volume_fill;
    if (d.bowl_sizes.empty())
    {
        throw BadRequest("no bowl sizes are configured");
    }
    BowlSize bowl = pick_bowl_size(d, text(req, "bowl_size").value_or(d.bowl_size));
    if (const auto it = req.find("bowl"); it != req.end() && !it->is_null())
    {
        if (!it->is_object())
        {
            throw BadRequest("bowl must be an object");
        }
        const json &b = *it;
        bowl.capacity_oz = number(b, "bowl_capacity_oz", 1, 200, "bowl.").value_or(bowl.capacity_oz);
        bowl.depth_mm = number(b, "depth_mm", 1, 500, "bowl.").value_or(bowl.depth_mm);
        bowl.rim_diameter_mm = number(b, "rim_diameter_mm", 1, 1000, "bowl.").value_or(bowl.rim_diameter_mm);
        bowl.floor_diameter_mm = number(b, "floor_diameter_mm", 1, 1000, "bowl.").value_or(bowl.floor_diameter_mm);
        bowl.lid_rise_mm = number(b, "lid_rise_mm", 0, 200, "bowl.").value_or(bowl.lid_rise_mm);
        bowl.lid_plateau_diameter_mm =
            number(b, "lid_plateau_diameter_mm", 0, 1000, "bowl.").value_or(bowl.lid_plateau_diameter_mm);
    }
    bowl.apply_to(s.geometry);
    s.bowl_capacity_oz = bowl.capacity_oz;
    s.geometry.enabled = flag(req, "judge_by_height").value_or(s.geometry.enabled);
    s.sauce.cup_ml = number(req, "sauce_cup_ml", 0, 1000).value_or(s.sauce.cup_ml);
    s.geometry.piece_above_food_share =
        number(req, "piece_above_food_share", 0, 1).value_or(s.geometry.piece_above_food_share);
    s.compress = flag(req, "compress").value_or(s.compress);
    s.load_transfer = number(req, "load_transfer", 0, 10).value_or(s.load_transfer);
    vf.fit_share = number(req, "fit_share", 0.01, 2).value_or(vf.fit_share);
    vf.min_share = number(req, "min_share", 0, 1).value_or(vf.min_share);
    const std::string brand = text(req, "brand").value_or("");
    if (!brand.empty() && ctx.menus &&
        std::none_of(ctx.menus->begin(), ctx.menus->end(), [&](const Menu &m) { return iequals(m.brand, brand); }))
    {
        throw BadRequest(std::format("no menu is loaded for brand \"{}\"", brand));
    }

    // ---- ingredients
    const auto list = req.find("ingredients");
    if (list == req.end() || !list->is_array() || list->empty())
    {
        throw BadRequest("ingredients must be a non-empty array");
    }
    std::vector<BowlItem> items;
    std::vector<json> rows; // one per item, filled in after planning
    std::vector<json> sauces;
    for (size_t i = 0; i < list->size(); ++i)
    {
        const json &in = (*list)[i];
        const std::string where = std::format("ingredients[{}].", i);
        if (!in.is_object())
        {
            throw BadRequest(std::format("ingredients[{}] must be an object", i));
        }
        const auto name = text(in, "name", where);
        if (!name || trim(*name).empty())
        {
            throw BadRequest(where + "name is required");
        }
        const std::optional<Known> known =
            ctx.menus ? find_known(*ctx.menus, trim(*name), brand) : std::optional<Known>{};
        const std::optional<std::string> asked_kind =
            text(in, "kind", where) ? std::optional(parse_kind(*text(in, "kind", where))) : std::nullopt;
        const bool sauce = asked_kind ? *asked_kind == "sauce" : known && known->sauce;
        if (sauce)
        {
            sauces.push_back({{"name", *name}, {"brand", known ? json(known->menu->brand) : json(nullptr)}});
            continue;
        }

        Ingredient ing;
        if (known && known->ingredient)
        {
            ing = *known->ingredient;
        }
        else
        {
            ing.name = trim(*name);
            ing.kind = Kind::Topping;
            warnings.push_back(std::format("\"{}\" is not on {}; give its kind, step_g and max_g",
                                           *name,
                                           brand.empty() ? "any loaded menu" : brand + "'s menu"));
        }
        if (asked_kind)
        {
            ing.kind = to_kind(*asked_kind);
        }
        const auto grams = number(in, "grams", 0, 5000, where);
        if (!grams)
        {
            throw BadRequest(where + "grams is required");
        }
        ing.weights = {*grams};
        ing.step_increment_g = number(in, "step_g", 0, 1000, where).value_or(ing.step_increment_g);
        ing.max_dispense_weight_g = number(in, "max_g", 0, 5000, where).value_or(ing.max_dispense_weight_g);
        ing.piece_height_mm = number(in, "piece_height_mm", 0, 200, where).value_or(ing.piece_height_mm);

        BowlItem item = ctx.curves ? make_item(ing, *ctx.curves) : BowlItem{};
        if (!ctx.curves)
        {
            item.name = ing.name;
            item.kind = ing.kind;
            item.start_g = *grams;
            item.step_g = ing.step_increment_g;
            item.max_g = ing.max_dispense_weight_g;
        }
        std::string source = ctx.curves ? describe(choose_curve(ing.name, ing.kind, *ctx.curves)) : "flat rate";
        if (const Fit *f = ctx.curves ? ctx.curves->fit(ing.name) : nullptr; f && f->tuned)
        {
            source += ", tuned by hand";
        }
        const auto ml_at_1_g = number(in, "ml_at_1_g", 1e-6, 100, where);
        const auto exponent = number(in, "volume_exponent", 0.05, 3, where);
        if (exponent && !ml_at_1_g)
        {
            throw BadRequest(where + "volume_exponent needs ml_at_1_g");
        }
        if (ml_at_1_g)
        {
            // As the Catalog's volume_curve overrides a compiled curve.
            item.has_curve = true;
            item.K = *ml_at_1_g / CurveSet::kMlPerFlOz;
            item.p = exponent.value_or(1.0);
            source = "given in the request";
        }
        if (item.step_g > 0 && item.max_g < item.start_g)
        {
            warnings.push_back(
                std::format("\"{}\" is ordered above its max_g ({} g > {} g)", *name, item.start_g, item.max_g));
        }

        json row = {{"name", *name},
                    {"matched", known ? json{{"brand", known->menu->brand}, {"name", known->name}} : json(nullptr)},
                    {"kind", kind_name(item.kind)},
                    {"ordered_g", item.start_g},
                    {"step_g", item.step_g},
                    {"max_g", item.max_g},
                    {"piece_height_mm", item.piece_height_mm},
                    {"curve",
                     {{"ml_at_1_g", (item.has_curve ? item.K : item.flat_oz_per_100g / 100.0) * CurveSet::kMlPerFlOz},
                      {"volume_exponent", item.has_curve ? item.p : 1.0},
                      {"source", source}}}};
        rows.push_back(std::move(row));
        items.push_back(std::move(item));
    }
    if (items.empty())
    {
        throw BadRequest("a bowl needs at least one dispensed (non-sauce) ingredient");
    }
    int cups = static_cast<int>(sauces.size());
    if (const auto asked = number(req, "sauce_cups", 0, SauceCups::kMax))
    {
        cups = static_cast<int>(std::lround(*asked));
    }
    else if (cups > SauceCups::kMax)
    {
        warnings.push_back(std::format("{} sauces, but a bowl holds at most {} cups", cups, SauceCups::kMax));
        cups = SauceCups::kMax;
    }
    s.sauce.cups = cups;

    // ---- plan
    const VolumeFillResult r = volume_fill(items, s, vf);
    const SimResult &sim = r.sim;
    const double room_oz = sim.settings.food_capacity_oz();
    double ordered_g = 0.0, final_g = 0.0;
    for (size_t i = 0; i < sim.items.size(); ++i)
    {
        const BowlItem &it = sim.items[i];
        ordered_g += it.start_g;
        final_g += it.final_g;
        json &row = rows[i];
        row["target_g"] = it.final_g;
        row["change_g"] = it.final_g - it.start_g;
        row["floor_g"] =
            it.kind == Kind::Protein || it.step_g <= 0 ? it.start_g : it.start_g * std::clamp(vf.min_share, 0.0, 1.0);
        row["ordered_ml"] = ml(sim.first().per_item_oz[i]);
        row["target_ml"] = ml(sim.last().per_item_oz[i]);
    }

    json out = {
        {"status", status_name(r.status)},
        {"ingredients", rows},
        {"sauces", sauces},
        {"ordered_g", ordered_g},
        {"target_g", final_g},
        {"volume_ml",
         {{"food_room", ml(room_oz)},
          {"limit", ml(r.limit_oz)},
          {"ordered", ml(sim.first().ounces)},
          {"planned", ml(r.planned_oz)},
          {"target", ml(sim.last().ounces)},
          {"rim", ml(sim.settings.rim_oz())}}},
        {"passes_up", r.passes_up},
        {"passes_down", r.passes_down},
        {"overfill_chance", sim.fill.valid ? json(sim.fill.p_over_room) : json(nullptr)},
        {"settings",
         {{"bowl_size", bowl.name},
          {"bowl",
           {{"bowl_capacity_oz", bowl.capacity_oz},
            {"depth_mm", bowl.depth_mm},
            {"rim_diameter_mm", bowl.rim_diameter_mm},
            {"floor_diameter_mm", bowl.floor_diameter_mm},
            {"lid_rise_mm", bowl.lid_rise_mm},
            {"lid_plateau_diameter_mm", bowl.lid_plateau_diameter_mm}}},
          {"fit_share", vf.fit_share},
          {"min_share", vf.min_share},
          {"sauce_cup_ml", s.sauce.cup_ml},
          {"sauce_cups", s.sauce.cups},
          {"piece_above_food_share", s.geometry.piece_above_food_share},
          {"judge_by_height", s.geometry.enabled},
          {"compress", s.compress},
          {"load_transfer", s.load_transfer}}},
        {"warnings", warnings},
    };
    return out;
}

json error_body(const std::string &message)
{
    return {{"error", message}};
}

} // namespace

PlanReply plan_volume_fill_json(const std::string &request, const PlanContext &context)
{
    PlanReply reply;
    json req;
    try
    {
        req = json::parse(request);
    }
    catch (const json::exception &e)
    {
        reply.body = error_body(std::format("not valid JSON: {}", e.what())).dump(2);
        return reply;
    }
    try
    {
        json out;
        if (req.is_array())
        {
            out = json::array();
            for (size_t i = 0; i < req.size(); ++i)
            {
                try
                {
                    out.push_back(plan_one(req[i], context));
                }
                catch (const BadRequest &e)
                {
                    throw BadRequest(std::format("bowl {}: {}", i, e.what()));
                }
            }
        }
        else
        {
            out = plan_one(req, context);
        }
        reply.ok = true;
        reply.body = out.dump(2);
    }
    catch (const BadRequest &e)
    {
        reply.body = error_body(e.what()).dump(2);
    }
    catch (const json::exception &e)
    {
        reply.body = error_body(e.what()).dump(2);
    }
    return reply;
}

std::string list_ingredients_json(const PlanContext &context, const std::string &brand)
{
    std::map<std::string, json> rows; // by name as the menus spell it
    if (context.menus)
    {
        for (const Menu &m : *context.menus)
        {
            if (!brand_matches(m, brand))
            {
                continue;
            }
            for (const MenuName &n : m.names)
            {
                const bool sauce = n.kind == "sauce" || m.is_sauce(n.name);
                const Ingredient *ing = sauce ? nullptr : m.find(n.name);
                if (!sauce && !ing)
                {
                    continue;
                }
                auto [it, added] = rows.try_emplace(n.raw);
                json &row = it->second;
                if (added)
                {
                    row = {{"name", n.raw},
                           {"maps_to", n.name},
                           {"kind", sauce ? "sauce" : kind_name(ing->kind)},
                           {"brands", json::array()}};
                    if (ing)
                    {
                        row["step_g"] = ing->step_increment_g;
                        row["max_g"] = ing->max_dispense_weight_g;
                        row["piece_height_mm"] = ing->piece_height_mm;
                    }
                }
                row["brands"].push_back(m.brand);
            }
        }
    }
    json out = json::array();
    for (auto &[name, row] : rows)
    {
        out.push_back(std::move(row));
    }
    return out.dump(2);
}

std::string plan_api_help()
{
    return R"(Volume Fill API: one bowl as a JSON object, or several as an array.

Request (only "ingredients" is required; everything else takes the window's setting):
  {
    "brand": "Casa Condesa",          look ingredients up on this menu first
    "bowl_size": "Bowl32Oz",          Bowl32Oz or Bowl44Oz (or "32 oz", "44oz")
    "bowl": { "bowl_capacity_oz": 32, "depth_mm": 45, "rim_diameter_mm": 180,
              "floor_diameter_mm": 160, "lid_rise_mm": 5, "lid_plateau_diameter_mm": 160 },
    "fit_share": 0.85,                fit within this share of the food room
    "min_share": 0.4,                 never step bases or toppings below this share
    "sauce_cup_ml": 100,              room charged per sauce cup
    "sauce_cups": 2,                  default: the sauces listed in ingredients
    "piece_above_food_share": 0.35,
    "judge_by_height": true,          false: volume alone
    "compress": true, "load_transfer": 1.0,
    "ingredients": [
      { "name": "White Rice", "grams": 200 },
      { "name": "Chicken", "grams": 120, "kind": "protein", "step_g": 10, "max_g": 200 },
      { "name": "Salsa Verde", "kind": "sauce" },
      { "name": "Slaw", "grams": 60, "ml_at_1_g": 2.7, "volume_exponent": 1.1 }
    ]
  }
An ingredient is matched by its menu spelling or the simulator's name, which fills in its
kind, step_g, max_g and piece_height_mm; the request's own values override them. Its curve is
the simulator's, unless ml_at_1_g (and optionally volume_exponent) is given, as the Catalog's
volume_curve would. An ingredient with no step_g is never changed.

Response: "status" (FilledToLimit, AtMax, SteppedDown, StillOver), and for each dispensed
ingredient "target_g" (the grams to dispense, in 5 g steps as lab37 dispenses), "change_g",
"ordered_ml" and "target_ml"; the bowl's "volume_ml" (food_room, limit, ordered, planned,
target, rim), "overfill_chance", the "settings" used, and "warnings". A bad request answers
{"error": "..."}.
)";
}

} // namespace bowlfill
