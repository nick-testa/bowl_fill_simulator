#pragma once

#include "curves.hh"
#include "menu_model.hh"
#include "portioner.hh"
#include "simulator.hh"

#include <string>
#include <vector>

namespace bowlfill
{

///
/// Builds the bowl a recipe describes, in dispense order: bases, then proteins, then
/// toppings. Shared by the UI, the audit and the tests so all three agree on what a
/// recipe means.
///
std::vector<BowlItem> bowl_from_recipe(const Menu &menu,
                                       const Recipe &recipe,
                                       const CurveSet &curves,
                                       double flat_protein_rate = 3.5,
                                       double flat_topping_rate = 4.5);

/// One row of the per-brand feasibility audit.
struct RecipeAudit
{
    std::string recipe;
    int pinned = 0; ///< ingredients the template fixes
    bool customer_built = false;
    bool complete_bowl = false; ///< pins enough to be judged as a whole bowl

    double nominal_oz = 0.0;
    double nominal_g = 0.0;
    double floor_g = 0.0;
    bool floor_matched = false;

    SimResult legacy;
    VolumeFillResult volume;

    /// Ingredients whose dispensed portion (Volume Fill's final grams) needs more than
    /// one portioner cup, so its station cannot fill it ahead of the bowl; and the most
    /// cups any one of the recipe's ingredients takes.
    std::vector<PortionerCheck> portioner;
    int portioner_cups = 0;
    /// Ingredients that fit one cup as dispensed but would not at their max dispense
    /// weight, so a ramp toward the max could tip them over.
    std::vector<PortionerCheck> portioner_at_max;

    /// A short, plain description of what goes wrong, or that nothing does.
    std::string legacy_summary() const;
    std::string volume_summary() const;
    /// Ordering for the report: worst first.
    int severity() const;
    /// The legacy verdict's part of severity(), without the portioner cups.
    int legacy_severity() const;
    bool legacy_ok() const;
};

struct BrandAudit
{
    std::string brand;
    std::vector<RecipeAudit> rows;
    int complete = 0, partial = 0, customer_built = 0;

    /// Overflowing and never filling are different problems with different fixes, so
    /// they are counted apart rather than summed into one "fails" number.
    int legacy_over = 0, legacy_short = 0;
    /// Volume Fill: still over with bases and toppings stepped down as far as allowed,
    /// and finished bowls that stay under the limit with everything at its max.
    int volume_over = 0, volume_short = 0;
    /// Recipes with an ingredient needing more than one portioner cup as dispensed.
    int portioner_flagged = 0;

    int legacy_failing() const
    {
        return legacy_over + legacy_short;
    }

    std::string headline() const;
    std::string to_csv() const;
};

BrandAudit audit_brand(const Menu &menu,
                       const CurveSet &curves,
                       const SimSettings &legacy_settings,
                       const VolumeFillSettings &volume_settings = {},
                       const PortionerSettings &portioner = {});

} // namespace bowlfill
