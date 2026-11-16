#include "takt.hh"

#include "text.hh"

#include <algorithm>
#include <map>

namespace bowlfill
{

namespace
{

/// The header's column positions by name, so the files can gain columns.
std::map<std::string, size_t> header_index(const std::vector<std::string> &cells)
{
    std::map<std::string, size_t> out;
    for (size_t i = 0; i < cells.size(); ++i)
    {
        out[to_lower(trim(cells[i]))] = i;
    }
    return out;
}

/// Reads `path` as CSV with a header, '#' comments allowed. Calls `row` with the cells
/// and a lookup by column name; returns false when the file cannot be read or lacks
/// one of `required`.
template <typename F>
bool read_table(const std::string &path, const std::vector<std::string> &required, std::string *error, F &&row)
{
    std::vector<std::string> lines;
    if (!read_lines(path, lines))
    {
        if (error)
        {
            *error = "could not open " + path;
        }
        return false;
    }
    std::map<std::string, size_t> cols;
    for (const std::string &raw : lines)
    {
        const std::string line = trim(raw);
        if (line.empty() || line.starts_with('#'))
        {
            continue;
        }
        const std::vector<std::string> cells = split_csv(line);
        if (cols.empty())
        {
            cols = header_index(cells);
            for (const std::string &r : required)
            {
                if (!cols.count(r))
                {
                    if (error)
                    {
                        *error = path + " has no " + r + " column";
                    }
                    return false;
                }
            }
            continue;
        }
        auto cell = [&](const std::string &name) -> std::string {
            const auto it = cols.find(name);
            return it != cols.end() && it->second < cells.size() ? trim(cells[it->second]) : std::string();
        };
        auto number = [&](const std::string &name) { return parse_double(cell(name)).value_or(0.0); };
        row(cell, number);
    }
    return true;
}

int robot_rank(const std::vector<std::string> &robots, const std::string &robot)
{
    const auto it = std::find(robots.begin(), robots.end(), robot);
    return it == robots.end() ? static_cast<int>(robots.size()) : static_cast<int>(it - robots.begin());
}

} // namespace

bool TaktData::load_dispense_csv(const std::string &path, std::string *error)
{
    std::vector<DispenseTime> rows;
    const bool ok = read_table(
        path, {"robot", "station_id", "ingredient_name", "visits", "dwell_p50_s"}, error, [&](auto cell, auto number) {
            DispenseTime d;
            d.robot = cell("robot");
            d.station_id = static_cast<int>(number("station_id"));
            d.ingredient = cell("ingredient_name");
            d.visits = static_cast<int>(number("visits"));
            d.p50_s = number("dwell_p50_s");
            d.p5_s = number("dwell_p5_s");
            d.p95_s = number("dwell_p95_s");
            d.retry_rate = number("retry_rate");
            if (!d.ingredient.empty() && d.visits > 0 && d.p50_s >= 0)
            {
                rows.push_back(d);
            }
        });
    if (ok)
    {
        dispense_ = std::move(rows);
    }
    return ok;
}

bool TaktData::load_transit_csv(const std::string &path, std::string *error)
{
    std::vector<TransitLeg> rows;
    const bool ok = read_table(
        path, {"robot", "station_id", "next_station", "legs", "transit_p5_s"}, error, [&](auto cell, auto number) {
            TransitLeg t;
            t.robot = cell("robot");
            t.from = static_cast<int>(number("station_id"));
            t.to = static_cast<int>(number("next_station"));
            t.legs = static_cast<int>(number("legs"));
            t.p5_s = number("transit_p5_s");
            t.p50_s = number("transit_p50_s");
            if (t.to > t.from && t.legs > 0 && t.p5_s >= 0)
            {
                rows.push_back(t);
            }
        });
    if (ok)
    {
        transit_ = std::move(rows);
    }
    return ok;
}

bool TaktData::load_aliases_csv(const std::string &path, std::string *error)
{
    aliases_.clear();
    std::vector<std::string> probe;
    if (!read_lines(path, probe))
    {
        return true; // nothing aliased yet
    }
    return read_table(path, {"menu_name", "dispense_name"}, error, [&](auto cell, auto) {
        const std::string from = cell("menu_name"), to = cell("dispense_name");
        if (!from.empty() && !to.empty())
        {
            append_unique(aliases_[to_lower(from)], to);
        }
    });
}

std::optional<DispenseTime> TaktData::best(const std::vector<std::string> &names,
                                           const std::vector<std::string> &robots,
                                           int min_visits) const
{
    std::vector<std::string> spellings = names;
    for (const std::string &n : names)
    {
        if (const auto it = aliases_.find(to_lower(n)); it != aliases_.end())
        {
            for (const std::string &a : it->second)
            {
                append_unique(spellings, a);
            }
        }
    }
    std::vector<const DispenseTime *> found;
    for (const DispenseTime &d : dispense_)
    {
        for (const std::string &s : spellings)
        {
            if (iequals(d.ingredient, s))
            {
                found.push_back(&d);
                break;
            }
        }
    }
    if (found.empty())
    {
        return std::nullopt;
    }
    // A robot in preference order with enough visits; the most visits within it.
    for (const std::string &robot : robots)
    {
        const DispenseTime *pick = nullptr;
        for (const DispenseTime *d : found)
        {
            if (d->robot == robot && d->visits >= min_visits && (!pick || d->visits > pick->visits))
            {
                pick = d;
            }
        }
        if (pick)
        {
            return *pick;
        }
    }
    // Nothing reaches the minimum: the most visits anywhere, preferring the earlier robot.
    const DispenseTime *pick = nullptr;
    for (const DispenseTime *d : found)
    {
        if (!pick || d->visits > pick->visits ||
            (d->visits == pick->visits && robot_rank(robots, d->robot) < robot_rank(robots, pick->robot)))
        {
            pick = d;
        }
    }
    return *pick;
}

std::optional<TransitLeg> TaktData::leg(const std::string &robot, int from, int to, int min_legs) const
{
    for (const TransitLeg &t : transit_)
    {
        if (t.robot == robot && t.from == from && t.to == to && t.legs >= min_legs)
        {
            return t;
        }
    }
    return std::nullopt;
}

std::string to_string(TimeSource source)
{
    switch (source)
    {
    case TimeSource::Measured:
        return "measured";
    case TimeSource::FewVisits:
        return "few visits";
    case TimeSource::Default:
        return "default";
    }
    return {};
}

std::vector<std::string> production_names(const Menu &menu, const std::string &name)
{
    std::vector<std::string> out;
    for (const MenuName &n : menu.names)
    {
        if (n.name == name)
        {
            append_unique(out, n.raw);
        }
    }
    if (out.empty())
    {
        out.push_back(name);
    }
    std::sort(out.begin(), out.end());
    return out;
}

BowlTime ideal_bowl_time(const std::vector<BowlItem> &items,
                         const std::vector<std::string> &sauces,
                         const std::vector<std::vector<std::string>> &spellings,
                         const std::vector<std::vector<std::string>> &sauce_spellings,
                         const TaktData &data,
                         const StationLayout &layout,
                         const PortionerSettings &portioner)
{
    BowlTime out;

    // A stop from the data under `names`, or the default.
    auto stop = [&](const std::string &label, const std::vector<std::string> &names, double fallback_s) {
        BowlTimeLine line;
        line.label = label;
        if (const std::optional<DispenseTime> d = data.best(names, layout.robots, layout.min_visits))
        {
            line.spelling = d->ingredient;
            line.robot = d->robot;
            line.visits = d->visits;
            line.median_s = d->p50_s;
            line.source = d->visits >= layout.min_visits ? TimeSource::Measured : TimeSource::FewVisits;
        }
        else
        {
            line.median_s = fallback_s;
        }
        line.total_s = line.median_s;
        return line;
    };
    auto names_or = [](const std::vector<std::vector<std::string>> &lists, size_t i, const std::string &name) {
        return i < lists.size() && !lists[i].empty() ? lists[i] : std::vector<std::string>{name};
    };

    out.stops.push_back(stop("Bowl", {"Bowl"}, layout.bowl_s));
    if (layout.alignment_check)
    {
        out.stops.push_back(stop("Alignment check", {"Alignment check"}, layout.alignment_s));
    }
    for (size_t i = 0; i < items.size(); ++i)
    {
        const BowlItem &it = items[i];
        if (it.final_g <= 0)
        {
            continue;
        }
        BowlTimeLine line = stop(it.name, names_or(spellings, i, it.name), layout.ingredient_s);
        line.cups = std::max(1, portioner_check(it, it.final_g, portioner).cups);
        line.extra_s = line.median_s * layout.extra_cup_share * (line.cups - 1);
        line.total_s = line.median_s + line.extra_s;
        out.stops.push_back(line);
    }
    for (size_t i = 0; i < sauces.size(); ++i)
    {
        out.stops.push_back(stop(sauces[i], names_or(sauce_spellings, i, sauces[i]), layout.sauce_cup_s));
    }
    out.stops.push_back(stop("Lid", {"Lid"}, layout.lid_s));
    out.stops.push_back(stop("Bowl mover", {"Bowl mover"}, layout.mover_s));
    for (const BowlTimeLine &l : out.stops)
    {
        out.station_s += l.total_s;
    }

    // The conveyor, first station to last, on the line robot. From each position: the
    // measured leg to the next one, or else the shortest measured leg onward that skips
    // stations no puck stopped at (a puck passing an empty stretch); with neither, one
    // default hop.
    int s = layout.first_station;
    while (s < layout.last_station)
    {
        std::optional<TransitLeg> pick;
        for (const TransitLeg &t : data.transit())
        {
            if (t.robot == layout.line_robot && t.from == s && t.to <= layout.last_station && t.legs >= layout.min_legs &&
                (!pick || t.to < pick->to))
            {
                pick = t;
            }
        }
        if (pick)
        {
            out.legs.push_back({s, pick->to, pick->p5_s, true});
            out.transit_s += pick->p5_s;
            out.positions_measured += pick->to - s;
            s = pick->to;
        }
        else
        {
            out.legs.push_back({s, s + 1, layout.hop_s, false});
            out.transit_s += layout.hop_s;
            ++out.positions_default;
            ++s;
        }
    }
    out.total_s = out.station_s + out.transit_s;
    return out;
}

} // namespace bowlfill
