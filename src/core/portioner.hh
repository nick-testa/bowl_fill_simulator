#pragma once

#include "curves.hh"
#include "menu_model.hh"
#include "simulator.hh"

#include <string>
#include <vector>

namespace bowlfill
{

///
/// The portioner cup: each station has one, just under its auger. The station
/// dispenses into it ahead of the bowl reaching the station, then tips it into the
/// bowl, so a portion that fits in one cup is ready and waiting. A portion that needs
/// more than one cup cannot be prefilled: the bowl waits while the cup is refilled.
///
/// The food is loose in the cup with nothing on top of it, so its volume is read from
/// the ingredient's curve unloaded, as the Volume per gram table reads it.
///
struct PortionerSettings
{
    /// The cup's volume, to the brim. 698 ml, from the part's drawing.
    double capacity_ml = 698.0;
    /// The share of the cup a portion may fill before it is counted as needing another:
    /// food heaps, and a brim-full cup spills when it tips.
    double fill_share = 0.85;

    /// What one cup holds: capacity_ml * fill_share.
    double usable_ml() const;
};

/// Cups a portion of `ml` takes: none for nothing, otherwise one per usable_ml, rounded
/// up. A portion exactly at the threshold still takes one.
int portioner_cups(double ml, const PortionerSettings &settings);

/// The grams of `item` that fill `ml` of a cup, unloaded: the inverse of its curve.
double grams_in_ml(const BowlItem &item, double ml);

/// One ingredient's portion in its station's cup.
struct PortionerCheck
{
    std::string ingredient;
    Kind kind = Kind::Topping;
    double grams = 0.0;
    double ml = 0.0;
    double share = 0.0; ///< of one cup's capacity_ml (to the brim)
    int cups = 0;

    /// It needs more than one cup, so it cannot be dispensed ahead of the bowl.
    bool flagged() const
    {
        return cups > 1;
    }
};

PortionerCheck portioner_check(const BowlItem &item, double grams, const PortionerSettings &settings);

/// Each item of a bowl at its final_g (what is dispensed), in the bowl's order.
std::vector<PortionerCheck> portioner_checks(const std::vector<BowlItem> &items, const PortionerSettings &settings);

/// The flagged ones of portioner_checks().
std::vector<PortionerCheck> portioner_flags(const std::vector<BowlItem> &items, const PortionerSettings &settings);

/// The most cups any one checked item takes; 0 when there are none.
int most_cups(const std::vector<PortionerCheck> &checks);

/// "Chicken 450 g, 790 ml: 2 cups (113%)", one per flag, joined with "; ".
std::string portioner_summary(const std::vector<PortionerCheck> &flags);

///
/// How much of each of a brand's dispensed ingredients one portioner cup holds, at
/// the threshold and to the brim, and what its portions take. Sauces are left out:
/// they are served in sauce cups, not from a station.
///
struct PortionerRow
{
    std::string ingredient;
    Kind kind = Kind::Topping;
    CurveSource source = CurveSource::Flat;

    double g_at_threshold = 0.0; ///< grams that fill usable_ml()
    double g_to_brim = 0.0;      ///< grams that fill capacity_ml

    /// The largest menu portion, and the most the dispenser will give (0 when unset).
    PortionerCheck portion;
    PortionerCheck max;

    /// The portion needs a second cup, or the ramp could take it there.
    bool portion_flagged() const
    {
        return portion.flagged();
    }
    bool max_flagged() const
    {
        return max.flagged();
    }
};

std::vector<PortionerRow> portioner_table(const Menu &menu,
                                          const CurveSet &curves,
                                          const PortionerSettings &settings,
                                          double flat_protein_rate = kFlatProteinRate,
                                          double flat_topping_rate = kFlatToppingRate);

std::string portioner_table_csv(const std::string &brand,
                                const std::vector<PortionerRow> &rows,
                                const PortionerSettings &settings);

} // namespace bowlfill
