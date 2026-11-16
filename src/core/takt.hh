#pragma once

#include "menu_model.hh"
#include "portioner.hh"
#include "simulator.hh"

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace bowlfill
{

///
/// How long a bowl takes to make, start to finish, with the line to itself: the conveyor
/// carrying it from the bowl dispenser to the bowl mover, plus the time each station it
/// stops at spends on it. Nothing waits on another bowl, so this is the ideal, not what a
/// busy line delivers.
///
/// Station times are production medians from the Gizmo Food Dispenser KPIs notebook in
/// Hex (catalog_metrics.execution_metrics): a station's dwell is first execution start
/// to last execution end for one puck, so retries, drips, settling and the trolley are
/// all in it. Ingredients are keyed by their production spelling, as the robots log them.
///

/// One station and ingredient's measured dwell on one robot.
struct DispenseTime
{
    std::string robot;
    int station_id = 0;
    std::string ingredient; ///< production spelling, or Bowl / Alignment check / Lid / Bowl mover
    int visits = 0;
    double p50_s = 0.0;
    double p5_s = 0.0;
    double p95_s = 0.0;
    double retry_rate = 0.0;
};

/// A puck's unobstructed travel from one stop to the next, on one robot.
struct TransitLeg
{
    std::string robot;
    int from = 0, to = 0; ///< station ids; `to` may skip stations the puck did not stop at
    int legs = 0;
    double p5_s = 0.0; ///< the conveyor itself, not time spent waiting on the line
    double p50_s = 0.0;
};

///
/// The measured times, from data/dispense_times.csv and data/station_transit.csv.
/// Robots are looked up in preference order: the first with enough visits wins.
///
class TaktData
{
public:
    bool load_dispense_csv(const std::string &path, std::string *error = nullptr);
    bool load_transit_csv(const std::string &path, std::string *error = nullptr);
    /// data/dispense_time_aliases.csv: menu_name,dispense_name. A menu's production
    /// spelling the robots log under another name (a renamed sauce, a new recipe version).
    /// A missing file is not an error.
    bool load_aliases_csv(const std::string &path, std::string *error = nullptr);

    bool empty() const
    {
        return dispense_.empty() && transit_.empty();
    }

    const std::vector<DispenseTime> &dispense() const
    {
        return dispense_;
    }
    const std::vector<TransitLeg> &transit() const
    {
        return transit_;
    }

    /// The best measured dwell among `spellings` (one ingredient's production names, or a
    /// fixed station's name): the first robot in `robots` where one has at least
    /// `min_visits`, the spelling with most visits there. Below the minimum on every robot,
    /// the one with most visits anywhere, if it has any. Nothing when none is measured.
    std::optional<DispenseTime> best(const std::vector<std::string> &spellings,
                                     const std::vector<std::string> &robots,
                                     int min_visits) const;

    /// `robot`'s unobstructed travel from `from` to `to`, measured with at least `min_legs`.
    std::optional<TransitLeg> leg(const std::string &robot, int from, int to, int min_legs) const;

private:
    std::vector<DispenseTime> dispense_;
    std::vector<TransitLeg> transit_;
    std::map<std::string, std::vector<std::string>> aliases_; ///< lower-cased menu name -> dispense names
};

///
/// The line, and the times to use where nothing is measured. Edited under Settings →
/// Robot stations.
///
struct StationLayout
{
    /// Robots to take station times from, best first. K119 is the Gizmo line; K115 has far
    /// more data. Station times are the dispenser's, whatever station it sits at.
    std::vector<std::string> robots = {"Bowl Builder (Melwood, K119)", "Bowl Builder (Melwood, K115)"};
    int min_visits = 20; ///< fewer than this on a robot, and the next robot is tried

    /// The line the bowl travels, whose conveyor times are used. Station numbers differ
    /// between robots, so the conveyor comes from this one robot alone. K119: bowl at 1,
    /// ingredients from 2, lidder at 20, bowl mover at 21; no alignment check.
    std::string line_robot = "Bowl Builder (Melwood, K119)";
    int min_legs = 5;
    int first_station = 1;  ///< the bowl dispenser
    int last_station = 21;  ///< the bowl mover; the bowl travels every position between
    bool alignment_check = false; ///< K115 checks the puck at station 2; K119 does not

    /// Used where a time is not measured.
    double hop_s = 2.3;          ///< one position to the next, unobstructed (K119 measures ~2.3 s)
    double bowl_s = 1.6;         ///< dropping the bowl
    double alignment_s = 0.2;    ///< the puck alignment check
    double lid_s = 10.3;         ///< attaching the lid
    double mover_s = 11.8;       ///< moving the bowl off the line
    double ingredient_s = 13.0;  ///< an ingredient with no data
    double sauce_cup_s = 15.4;   ///< a sauce with no data (K115's upstream sauce dispenser)

    /// Each portioner cup past the first adds this share of the ingredient's median.
    double extra_cup_share = 0.5;
};

/// Where a time came from.
enum class TimeSource
{
    Measured,    ///< a robot with enough visits
    FewVisits,   ///< measured, but below the minimum on every robot
    Default      ///< the layout's default
};

std::string to_string(TimeSource source);

/// One stop, or one stretch of conveyor, in a bowl's time.
struct BowlTimeLine
{
    std::string label;      ///< the ingredient, or the station's job
    std::string spelling;   ///< the production name the time was found under
    std::string robot;      ///< empty for a default
    int visits = 0;
    double median_s = 0.0;  ///< one cup's dwell
    int cups = 1;           ///< portioner cups; 1 for everything that is not an ingredient
    double extra_s = 0.0;   ///< the cups past the first
    double total_s = 0.0;   ///< median_s + extra_s
    TimeSource source = TimeSource::Default;
};

struct BowlTime
{
    std::vector<BowlTimeLine> stops;  ///< bowl, alignment, ingredients in order, sauces, lid, mover
    double station_s = 0.0;           ///< every stop
    double transit_s = 0.0;           ///< the conveyor, first station to last
    /// The conveyor as it was put together: measured legs (some skipping stations no puck
    /// stopped at), and positions with nothing measured that took the default hop.
    struct Leg
    {
        int from = 0, to = 0;
        double s = 0.0;
        bool measured = false;
    };
    std::vector<Leg> legs;
    int positions_measured = 0, positions_default = 0;
    double total_s = 0.0;
};

///
/// The ideal time for a bowl of `items` (at their final_g, through `portioner` for the
/// cup count) and `sauces`, one cup each. `spellings` gives each item's production names,
/// in the items' order; an empty list falls back to the item's own name. `sauce_spellings`
/// does the same for the sauces.
///
BowlTime ideal_bowl_time(const std::vector<BowlItem> &items,
                         const std::vector<std::string> &sauces,
                         const std::vector<std::vector<std::string>> &spellings,
                         const std::vector<std::vector<std::string>> &sauce_spellings,
                         const TaktData &data,
                         const StationLayout &layout,
                         const PortionerSettings &portioner);

/// Every production spelling `menu` uses for the ingredient named `name` (after mappings),
/// sorted; the name itself when the menu lists none (Manual Entry, or a written-in name).
std::vector<std::string> production_names(const Menu &menu, const std::string &name);

} // namespace bowlfill
