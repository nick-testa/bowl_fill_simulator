#include "portioner.hh"

#include "step_table.hh"
#include "text.hh"

#include <algorithm>
#include <cmath>
#include <format>

namespace bowlfill
{

double PortionerSettings::usable_ml() const
{
    return std::max(0.0, capacity_ml) * std::clamp(fill_share, 0.0, 1.0);
}

int portioner_cups(double ml, const PortionerSettings &settings)
{
    if (ml <= 0)
    {
        return 0;
    }
    const double usable = settings.usable_ml();
    if (usable <= 0)
    {
        return 0;
    }
    // A hair of tolerance, so a portion landing exactly on the threshold is one cup.
    return std::max(1, static_cast<int>(std::ceil(ml / usable - 1e-9)));
}

double grams_in_ml(const BowlItem &item, double ml)
{
    return grams_for_ml(item, 0.0, ml);
}

PortionerCheck portioner_check(const BowlItem &item, double grams, const PortionerSettings &settings)
{
    PortionerCheck c;
    c.ingredient = item.name;
    c.kind = item.kind;
    c.grams = std::max(0.0, grams);
    c.ml = item.volume_oz(c.grams) * CurveSet::kMlPerFlOz;
    c.share = settings.capacity_ml > 0 ? c.ml / settings.capacity_ml : 0.0;
    c.cups = portioner_cups(c.ml, settings);
    return c;
}

std::vector<PortionerCheck> portioner_checks(const std::vector<BowlItem> &items, const PortionerSettings &settings)
{
    std::vector<PortionerCheck> out;
    out.reserve(items.size());
    for (const BowlItem &it : items)
    {
        out.push_back(portioner_check(it, it.final_g, settings));
    }
    return out;
}

std::vector<PortionerCheck> portioner_flags(const std::vector<BowlItem> &items, const PortionerSettings &settings)
{
    std::vector<PortionerCheck> out;
    for (const PortionerCheck &c : portioner_checks(items, settings))
    {
        if (c.flagged())
        {
            out.push_back(c);
        }
    }
    return out;
}

int most_cups(const std::vector<PortionerCheck> &checks)
{
    int most = 0;
    for (const PortionerCheck &c : checks)
    {
        most = std::max(most, c.cups);
    }
    return most;
}

std::string portioner_summary(const std::vector<PortionerCheck> &flags)
{
    std::vector<std::string> parts;
    for (const PortionerCheck &c : flags)
    {
        parts.push_back(std::format("{} {} g, {} ml: {} cups ({}%)",
                                    c.ingredient,
                                    general(std::round(c.grams)),
                                    general(std::round(c.ml)),
                                    c.cups,
                                    general(std::round(c.share * 100))));
    }
    return join(parts, "; ");
}

std::vector<PortionerRow> portioner_table(const Menu &menu,
                                          const CurveSet &curves,
                                          const PortionerSettings &settings,
                                          double flat_protein_rate,
                                          double flat_topping_rate)
{
    std::vector<PortionerRow> rows;
    for (Kind kind : {Kind::Base, Kind::Protein, Kind::Topping})
    {
        for (const std::string &name : menu.names_of(kind))
        {
            const Ingredient *ing = menu.find(name);
            if (!ing)
            {
                continue;
            }
            const BowlItem item = make_item(*ing, curves, flat_protein_rate, flat_topping_rate);
            PortionerRow row;
            row.ingredient = name;
            row.kind = kind;
            row.source = choose_curve(name, kind, curves).source;
            row.g_at_threshold = grams_in_ml(item, settings.usable_ml());
            row.g_to_brim = grams_in_ml(item, settings.capacity_ml);
            row.portion = portioner_check(item, ing->full_portion(), settings);
            row.max = portioner_check(item, ing->max_dispense_weight_g, settings);
            rows.push_back(row);
        }
    }
    return rows;
}

std::string portioner_table_csv(const std::string &brand,
                                const std::vector<PortionerRow> &rows,
                                const PortionerSettings &settings)
{
    std::string out = std::format("brand,ingredient,kind,curve,g_at_{}_pct,g_to_brim_{}_ml,"
                                  "portion_g,portion_ml,portion_pct_of_cup,portion_cups,"
                                  "max_g,max_ml,max_pct_of_cup,max_cups\n",
                                  general(std::round(settings.fill_share * 100)),
                                  general(settings.capacity_ml));
    auto check = [](const PortionerCheck &c) {
        if (c.grams <= 0)
        {
            return std::string("n/a,n/a,n/a,n/a");
        }
        return std::format("{},{},{},{}", fixed(c.grams, 1), fixed(c.ml, 0), fixed(c.share * 100, 0), c.cups);
    };
    for (const PortionerRow &r : rows)
    {
        out += std::format("{},{},{},{},{},{},{},{}\n",
                           csv_escape(brand),
                           csv_escape(r.ingredient),
                           to_string(r.kind),
                           curve_label(r.source),
                           fixed(r.g_at_threshold, 0),
                           fixed(r.g_to_brim, 0),
                           check(r.portion),
                           check(r.max));
    }
    return out;
}

} // namespace bowlfill
