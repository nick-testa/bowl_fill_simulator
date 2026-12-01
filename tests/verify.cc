///
/// Checks the C++ core against values produced by the HTML simulator it was ported
/// from. Any drift here means the port changed behaviour, which is the one thing
/// this rewrite must not do.
///
#include "core/bowl_data.hh"
#include "core/costs.hh"
#include "core/measurements.hh"
#include "core/curves.hh"
#include "core/feasibility.hh"
#include "core/fitted_curves.hh"
#include "core/manual_entry.hh"
#include "core/menu_model.hh"
#include "core/simulator.hh"
#include "core/portioner.hh"
#include "core/step_table.hh"
#include "core/takt.hh"
#include "core/sweep.hh"
#include "core/plan_api.hh"
#include "core/volume_fill_export.hh"

#include "core/text.hh"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

using namespace bowlfill;
namespace fs = std::filesystem;

namespace {

int failures = 0;
int checks = 0;

void expect_near(const std::string &what, double got, double want, double tol)
{
    ++checks;
    if (std::fabs(got - want) > tol) {
        ++failures;
        std::printf("  FAIL %-46s got %10.3f  want %10.3f  (tol %g)\n",
                    what.c_str(), got, want, tol);
    } else {
        std::printf("  ok   %-46s %10.3f\n", what.c_str(), got);
    }
}

void expect_eq(const std::string &what, const std::string &got, const std::string &want)
{
    ++checks;
    if (got != want) {
        ++failures;
        std::printf("  FAIL %-46s got %-22s want %s\n", what.c_str(),
                    got.c_str(), want.c_str());
    } else {
        std::printf("  ok   %-46s %s\n", what.c_str(), got.c_str());
    }
}

void expect_true(const std::string &what, bool ok)
{
    ++checks;
    if (!ok) { ++failures; std::printf("  FAIL %s\n", what.c_str()); }
    else std::printf("  ok   %s\n", what.c_str());
}

/// Number of fields in one RFC4180 record, so the report's quoting is checked rather
/// than assumed -- every summary sentence contains commas.
int csv_fields(const std::string &line)
{
    int n = 1;
    bool quoted = false;
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (c == '"') quoted = !quoted;
        else if (c == ',' && !quoted) ++n;
    }
    return n;
}

const RecipeAudit *row_named(const BrandAudit &a, const std::string &name)
{
    for (const RecipeAudit &r : a.rows)
        if (r.recipe == name) return &r;
    return nullptr;
}

/// A path under the system's temporary directory.
std::string temp_path(const std::string &name)
{
    return (fs::temp_directory_path() / name).string();
}

/// Writes `text` to `path`; false when it cannot be opened.
bool write_file(const std::string &path, const std::string &text)
{
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f << text;
    return static_cast<bool>(f);
}

std::string read_file(const std::string &path)
{
    std::ifstream f(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

/// Lines of `text`, empty ones dropped.
std::vector<std::string> nonempty_lines(const std::string &text)
{
    std::vector<std::string> out;
    for (std::string &line : split(text, '\n'))
        if (!line.empty()) out.push_back(std::move(line));
    return out;
}

std::string verdict_name(Verdict v)
{
    switch (v) {
    case Verdict::NoFloor: return "NoFloor";
    case Verdict::FitsMassBound: return "Fits";
    case Verdict::Saturated: return "Saturated";
    case Verdict::OverAtStart: return "OverAtStart";
    case Verdict::OverWhileRamping: return "OverWhileRamping";
    }
    return "?";
}

const Menu *by_brand(const std::vector<Menu> &menus, const std::string &brand)
{
    for (const Menu &m : menus)
        if (m.brand == brand) return &m;
    return nullptr;
}

std::vector<std::string> names_in(const std::vector<BowlItem> &items)
{
    std::vector<std::string> out;
    for (const BowlItem &it : items) out.push_back(it.name);
    return out;
}

SimResult run_recipe(const Menu &menu, const std::string &recipe_name, const CurveSet &curves,
                     double cap = 32.0)
{
    const Recipe *rec = nullptr;
    for (const Recipe &r : menu.recipes)
        if (r.name == recipe_name) rec = &r;
    if (!rec) {
        std::printf("  FAIL recipe not found: %s\n", recipe_name.c_str());
        ++failures;
        ++checks;
        return {};
    }
    std::vector<BowlItem> items = bowl_from_recipe(menu, *rec, curves);
    SimSettings s;
    s.bowl_capacity_oz = cap;
    if (const FloorRule *f = menu.floor_for(names_in(items)))
        s.floor_g = f->minimum_product_weight_g;
    return simulate(items, s);
}

}  // namespace

int main()
{
    const std::string assets = BOWLFILL_ASSET_DIR;
    // The menus the checks below pin details of (brands, recipes, portions): a frozen
    // snapshot, so pulling the current menus into menus/ never breaks them. The current
    // menus are checked on their own at the end.
    const std::string fixture_menus = assets + "/menus/archive/2026-10-14";

    std::printf("Curve fitting (robot arm, against the published power-law fits)\n");
    CurveSet curves;
    // The published fits, and everything checked against the HTML simulator below,
    // were made on log-log; the app's default fits on the volume itself.
    curves.set_fit_space(FitSpace::Log);
    std::string err;
    if (!curves.load_csv(assets + "/tests/data/mass_to_volume.csv", &err)) {
        std::printf("  FATAL could not load mass_to_volume.csv: %s\n", err.c_str());
        return 1;
    }
    struct { const char *name; double K, p, r2, lo, hi; } expected[] = {
        {"Massaged Kale", 1.106, 0.718, 0.958, 47, 99},
        {"Mexican Rice",  0.298, 0.723, 0.921, 183, 300},
        {"Romaine Base",  0.311, 0.938, 0.983, 67, 141},
    };
    for (const auto &e : expected) {
        const Fit *f = curves.fit(e.name);
        if (!f) { std::printf("  FAIL no fit for %s\n", e.name); ++failures; ++checks; continue; }
        expect_near(std::format("{} K", e.name), f->K, e.K, 0.002);
        expect_near(std::format("{} p", e.name), f->p, e.p, 0.002);
        expect_near(std::format("{} R2", e.name), f->r2, e.r2, 0.01);
        expect_near(std::format("{} range lo", e.name), f->lo_g, e.lo, 0.01);
        expect_near(std::format("{} range hi", e.name), f->hi_g, e.hi, 0.01);
        expect_near(std::format("{} n", e.name), f->n, 6, 0.01);
    }
    // Curves are robot-only: the bundled set's hand-filled half is skipped, so each
    // curve rests on its six robot bowls alone.
    if (const Fit *k = curves.fit("Massaged Kale"))
        expect_near("Massaged Kale uses only robot bowls", k->n, 6, 0.01);

    std::printf("\nMenu loading\n");
    LoadResult loaded = load_menus(fixture_menus);
    for (const std::string &w : loaded.warnings) std::printf("  warn %s\n", w.c_str());
    for (const std::string &w : loaded.issues) std::printf("  issue %s\n", w.c_str());
    // The snapshot holds the active brands and the deprecated ones the checks below use.
    expect_true(std::format("at least 7 brands parsed ({})", loaded.menus.size()),
                loaded.menus.size() >= 7);

    const Menu *farmstand = by_brand(loaded.menus, "Farmstand");
    const Menu *cowgirl = by_brand(loaded.menus, "The Hungry Cowgirl");
    const Menu *siren = by_brand(loaded.menus, "The Hungry Siren");
    const Menu *pita = by_brand(loaded.menus, "Pita Dust");
    const Menu *meatrice = by_brand(loaded.menus, "Meat + Rice");
    if (!farmstand || !cowgirl || !siren || !pita || !meatrice) {
        std::printf("  FATAL a brand is missing\n");
        return 1;
    }

    expect_near("Farmstand floors", farmstand->floors.size(), 4, 0.01);
    // Its ten cup sauces (Ranch, Tzatziki, the cremas...) are menu.sauces, not ingredients.
    expect_near("Farmstand ingredients", farmstand->ingredients.size(), 19, 0.01);
    expect_near("Farmstand sauces", farmstand->sauces.size(), 10, 0.01);
    expect_true("Farmstand Ranch is a sauce, not a topping",
                farmstand->is_sauce("Ranch") && !farmstand->find("Ranch"));
    // 10 plated templates plus the two build-your-own shells, which pin nothing but
    // still have to appear in the feasibility report.
    expect_near("Farmstand recipes", farmstand->recipes.size(), 12, 0.01);
    expect_near("Meat + Rice floors", meatrice->floors.size(), 0, 0.01);
    expect_near("Meat + Rice recipes", meatrice->recipes.size(), 4, 0.01);

    // Casa Condesa uses none of the old ingredient names, and its one
    // dynamic_portion_increases entry ramps its rices, proteins and toppings: options come
    // from mappings.ingredients, kinds read from the names, and sauces left to the cups.
    if (const Menu *casa = by_brand(loaded.menus, "Casa Condesa")) {
        expect_near("Casa Condesa bases", casa->names_of(Kind::Base).size(), 2, 0.01);
        // Braised Beef is a stale template target borrowed from another brand.
        expect_near("Casa Condesa proteins", casa->names_of(Kind::Protein).size(), 4, 0.01);
        // Cotija goes in a cup though nothing in its name says so; the brand's own
        // spellings ("Green Salsa Macha") still land on the list.
        expect_near("Casa Condesa toppings", casa->names_of(Kind::Topping).size(), 2, 0.01);
        expect_eq("Casa Condesa sauces", join(casa->sauces, " | "),
                  "Cilantro Crema | Cotija | Green Salsa Macha | Guacachile Salsa | "
                  "Salsa Cremosa");
        expect_eq("Casa Condesa bases named",
                  join(casa->names_of(Kind::Base), " | "), "Mexican Rice | White Jasmine Rice");
        const Ingredient *rice = casa->find("Mexican Rice");
        expect_true("Casa Condesa rice is a base", rice && rice->kind == Kind::Base);
        expect_near("Casa Condesa rice portion", rice ? rice->full_portion() : 0, 160, 0.01);
        expect_true("Casa Condesa sauces are not toppings",
                    !casa->find("Salsa Cremosa Portioned"));
        expect_true("Casa Condesa sweeps", combinations_for(*casa, SweepLimits{}) > 0);
    } else {
        expect_true("Casa Condesa loaded", false);
    }

    // M+R2 spells White Jasmine Rice three ways across stores; they are one option.
    if (const Menu *mr2 = by_brand(loaded.menus, "M+R2")) {
        expect_eq("M+R2 bases named", join(mr2->names_of(Kind::Base), " | "),
                  "Mexican Rice | White Jasmine Rice");
        expect_true("M+R2 carnitas spellings merged", !mr2->find("Pork Carnitas Cooked v11"));
    } else {
        expect_true("M+R2 loaded", false);
    }

    std::printf("\nName mappings\n");
    {
        // Two brands spell the same chicken differently from a third; mapping both
        // onto the established name is what lets them share its cost and curve.
        NameMappings maps;
        maps[{"Casa Condesa", "Guajillo  Cumin Chicken cooked"}] = {"Chicken Tex-Mex", ""};
        maps[{"M+R2", "Guajillo  Cumin Chicken cooked"}] = {"Chicken Tex-Mex", ""};
        maps[{"Casa Condesa", "Cotija portion"}] = {"", "sauce"};
        const LoadResult mapped = load_menus(fixture_menus, &maps);
        const Menu *casa = by_brand(mapped.menus, "Casa Condesa");
        const Menu *mr2 = by_brand(mapped.menus, "M+R2");
        const Ingredient *tex = casa ? casa->find("Chicken Tex-Mex") : nullptr;
        expect_true("mapped name replaces the menu's", tex && !casa->find("Guajillo Cumin Chicken"));
        expect_true("mapped ingredient keeps its kind", tex && tex->kind == Kind::Protein);
        // The menu lists a 60 g half portion and a 120 g full one; the full one is used.
        expect_near("mapped ingredient keeps its weight", tex ? tex->full_portion() : 0, 120, 0.01);
        expect_true("mapping applies per brand",
                    mr2 && mr2->find("Chicken Tex-Mex") && !mr2->find("Guajillo Cumin Chicken"));
        expect_true("kind override to sauce leaves the pool", casa && !casa->find("Cotija"));

        std::string smoky_item;
        bool listed = false;
        if (casa) {
            for (const Recipe &r : casa->recipes)
                if (r.name == "Smoky Roasted Chicken Bowl" && !r.items.empty())
                    smoky_item = r.items[0].name;
            for (const MenuName &n : casa->names)
                if (n.raw == "Guajillo  Cumin Chicken cooked")
                    listed = n.automatic == "Guajillo Cumin Chicken" && n.name == "Chicken Tex-Mex";
        }
        expect_eq("recipe target follows the mapping", smoky_item, "Chicken Tex-Mex");
        expect_true("menu lists raw, automatic and mapped names", listed);

        const std::string path = temp_path("bowlfill-verify-aliases.csv");
        std::string err;
        NameMappings back;
        const bool saved = save_name_mappings(path, maps, &err);
        const bool read = load_name_mappings(path, back, &err);
        expect_true("mappings round-trip through CSV (names with commas)",
                    saved && read && back == maps);
        fs::remove(path);
    }

    {
        int built = 0;
        for (const Recipe &r : farmstand->recipes)
            if (r.customer_built) { ++built; if (!r.items.empty()) built = -99; }
        expect_near("Farmstand customer-built shells", built, 2, 0.01);
    }

    // Portion resolution: romaine must read its standalone (build-your-own) weight,
    // not the 100 g a preconfigured salad is plated at.
    expect_near("Farmstand romaine portion", farmstand->find("Romaine Base")->full_portion(),
                35, 0.01);
    expect_near("Farmstand romaine step", farmstand->find("Romaine Base")->step_increment_g,
                3.5, 0.001);
    expect_near("Farmstand romaine max",
                farmstand->find("Romaine Base")->max_dispense_weight_g, 100, 0.01);
    expect_eq("Farmstand Mexican Rice source",
              to_string(farmstand->find("Mexican Rice")->source), "template");
    expect_near("Farmstand Mexican Rice portion",
                farmstand->find("Mexican Rice")->full_portion(), 136, 0.01);
    expect_near("Cowgirl Mexican Rice portion",
                cowgirl->find("Mexican Rice")->full_portion(), 180, 0.01);

    std::printf("\nFloor matching (first rule wins, must_not_have vetoes)\n");
    expect_near("Farmstand romaine only",
                farmstand->floor_for({"Romaine Base"})->minimum_product_weight_g, 365, 0.01);
    expect_near("Farmstand kale only",
                farmstand->floor_for({"Massaged Kale"})->minimum_product_weight_g, 300, 0.01);
    expect_near("Farmstand grain only",
                farmstand->floor_for({"White Rice"})->minimum_product_weight_g, 455, 0.01);
    expect_near("Farmstand green + grain",
                farmstand->floor_for({"Romaine Base", "White Rice"})->minimum_product_weight_g,
                400, 0.01);
    expect_near("Farmstand two greens (ExactlyOne fails)",
                farmstand->floor_for({"Romaine Base", "Massaged Kale"})
                    ->minimum_product_weight_g,
                400, 0.01);
    ++checks;
    if (meatrice->floor_for({"White Rice"}) != nullptr) {
        ++failures;
        std::printf("  FAIL Meat + Rice should match no floor\n");
    } else {
        std::printf("  ok   Meat + Rice matches no floor\n");
    }

    // Originally asserted against the HTML simulator. Recipes with sauces now differ
    // from it: the HTML dispenses a recipe's sauces into the bowl as toppings, which
    // double-counts them against the cups. Cowgirl, Siren, Ranch Salad and Meat Rice
    // Meat moved for that reason; the rest still match the HTML.
    std::printf("\nEnd-to-end recipes (sauces in cups, not in the bowl)\n");
    struct { const Menu *menu; const char *recipe; double g, oz; Verdict v; } cases[] = {
        {cowgirl,   "The Hungry Cowgirl Bowl", 578, 24.1, Verdict::FitsMassBound},
        {cowgirl,   "Pollo Verde Asado Bowl",  125,  4.4, Verdict::Saturated},
        {siren,     "The Hungry Siren Bowl",   571, 24.8, Verdict::FitsMassBound},
        {farmstand, "Farmstand Ranch Salad",   407, 50.9, Verdict::OverAtStart},
        // Over since the cups were charged 70 ml or more each (they were taken as 50).
        {pita,      "The Oasis",               620, 27.9, Verdict::OverAtStart},
        {meatrice,  "Meat Rice Meat",          545, 23.1, Verdict::NoFloor},
    };
    for (const auto &c : cases) {
        SimResult r = run_recipe(*c.menu, c.recipe, curves);
        if (r.frames.empty()) continue;
        std::printf("  -- %s / %s\n", c.menu->brand.c_str(), c.recipe);
        expect_near(std::string("   final oz"), r.last().ounces, c.oz, 0.15);
        expect_eq(std::string("   verdict"), verdict_name(r.verdict), verdict_name(c.v));
    }

    std::printf("\nBuild-your-own default (Farmstand, romaine + first protein)\n");
    {
        std::vector<BowlItem> items;
        items.push_back(make_item(*farmstand->find("Romaine Base"), curves,
                                  3.5, 4.5));
        items.push_back(make_item(*farmstand->find("Chicken Herby"), curves,
                                  3.5, 4.5));
        SimSettings s;
        s.floor_g = farmstand->floor_for(names_in(items))->minimum_product_weight_g;
        SimResult r = simulate(items, s);
        expect_near("floor", s.floor_g, 365, 0.01);
        expect_near("final g", r.last().grams, 225, 0.6);
        expect_near("final oz", r.last().ounces, 27.8, 0.15);
        // Two 100 ml cups leave 25.2 oz, so the ramp runs into the volume limit.
        expect_eq("verdict", verdict_name(r.verdict), "OverWhileRamping");
    }

    std::printf("\nCompression model (reduces to the plain fit at zero load)\n");
    {
        const Fit *f = curves.fit("Massaged Kale");
        BowlItem kale;
        kale.name = "Massaged Kale";
        kale.kind = Kind::Base;
        kale.has_curve = true;
        kale.K = f->K;
        kale.p = f->p;
        kale.start_g = 110;
        kale.max_g = 110;
        SimSettings s;
        s.floor_g = 0;
        s.compress = true;
        SimResult alone = simulate({kale}, s);
        expect_near("kale 110 g, nothing on top", alone.last().ounces,
                    f->volume_oz(110), 0.001);

        BowlItem topping;
        topping.name = "Load";
        topping.kind = Kind::Topping;
        topping.start_g = 150;
        topping.max_g = 150;
        topping.flat_oz_per_100g = 0;
        SimResult loaded = simulate({kale, topping}, s);
        expect_near("kale 110 g under 150 g", loaded.last().per_item_oz[0], 22.30, 0.02);
    }

    std::printf("\nCSV ingest\n");
    {
        CurveSet c2;
        std::string e;
        c2.load_csv(assets + "/tests/data/mass_to_volume.csv", &e);
        expect_near("built-in rows (hand-filled half skipped)", c2.observations().size(), 18, 0.01);
        expect_near("built-in ingredients", c2.ingredients().size(), 3, 0.01);

        // A CSV that adds points to a known ingredient and introduces two new ones,
        // using the alternative column spellings and a missing method column.
        const double kale_p_before = c2.fit("Massaged Kale")->p;
        int added = 0;
        std::vector<std::string> fresh;
        std::string note;
        int hand = 0;
        const bool ok = c2.load_csv(assets + "/tests/extra_curve.csv", &note, &added, &fresh, &hand);
        ++checks;
        if (!ok) { ++failures; std::printf("  FAIL upload rejected: %s\n", note.c_str()); }
        else std::printf("  ok   upload accepted\n");
        expect_near("rows added", added, 7, 0.01);
        expect_near("hand-filled rows skipped", hand, 1, 0.01);
        expect_true("the upload note says hand rows were skipped", note.find("hand-filled") != std::string::npos);
        expect_true("a hand-filled ingredient gets no curve", c2.count("Farro") == 0);
        expect_near("ingredients after", c2.ingredients().size(), 5, 0.01);
        expect_eq("new curves reported", join(fresh, ", "), "Quinoa, Sweet Potato");

        // "kale" and "KALE " must land in the existing bucket, not create new ones.
        expect_near("kale robot n after", c2.count("Massaged Kale"), 8, 0.01);
        ++checks;
        if (std::fabs(c2.fit("Massaged Kale")->p - kale_p_before) < 1e-9) {
            ++failures;
            std::printf("  FAIL kale curve did not refit after new points\n");
        } else {
            std::printf("  ok   kale curve refitted\n");
        }

        // A brand-new ingredient with four points gets a usable curve.
        const Fit *sweet = c2.fit("Sweet Potato");
        ++checks;
        if (!sweet || !sweet->valid) { ++failures; std::printf("  FAIL no Sweet Potato fit\n"); }
        else std::printf("  ok   Sweet Potato fitted: K=%.3f p=%.3f R2=%.3f\n",
                         sweet->K, sweet->p, sweet->r2);
        if (sweet) expect_near("Sweet Potato in measured range", sweet->volume_oz(150), 10.4, 0.4);

        // One point is not a curve.
        ++checks;
        if (c2.fit("Quinoa")) {
            ++failures;
            std::printf("  FAIL a single point produced a curve\n");
        } else {
            std::printf("  ok   single-point ingredient produces no curve\n");
        }

        // Reset must discard uploads and restore exactly the bundled set.
        c2.reset_to_builtin(assets + "/tests/data/mass_to_volume.csv");
        expect_near("rows after reset", c2.observations().size(), 18, 0.01);
        expect_near("ingredients after reset", c2.ingredients().size(), 3, 0.01);

        // A metric sheet is the same measurement in another unit: it must land on the
        // same curve as an ounces sheet would, not a curve 29.6x larger.
        CurveSet mc;
        std::string mnote;
        int madded = 0;
        ++checks;
        if (!mc.load_csv(assets + "/tests/metric.csv", &mnote, &madded)) {
            ++failures;
            std::printf("  FAIL metric CSV rejected: %s\n", mnote.c_str());
        } else {
            std::printf("  ok   metric CSV accepted\n");
        }
        expect_near("metric rows", madded, 2, 0.01);
        // 710 ml is 24.0 fl oz; the stored observation must be in fluid ounces.
        ++checks;
        if (mc.observations().empty()) {
            ++failures;
            std::printf("  FAIL no metric observations\n");
        } else {
            const double got = mc.observations().front().ounces;
            if (std::fabs(got - 710.0 / 29.5735295625) > 0.01) {
                ++failures;
                std::printf("  FAIL metric not converted: %.3f\n", got);
            } else {
                std::printf("  ok   710 ml stored as %.2f fl oz\n", got);
            }
        }

        // A file missing the required columns is rejected with a useful message.
        CurveSet c3;
        std::string why;
        ++checks;
        if (c3.load_csv(assets + "/tests/bad_columns.csv", &why)) {
            ++failures;
            std::printf("  FAIL bad-column CSV was accepted\n");
        } else if (why.find('g') == std::string::npos || why.find("oz") == std::string::npos) {
            ++failures;
            std::printf("  FAIL unhelpful error: %s\n", why.c_str());
        } else {
            std::printf("  ok   bad columns rejected: %s\n",
                        split(why, '\n').front().c_str());
        }
    }

    std::printf("\nIngredient costs\n");
    {
        CostTable costs;
        std::string cerr;
        ++checks;
        if (!costs.load_csv(assets + "/data/ingredient_costs.csv", &cerr)) {
            ++failures;
            std::printf("  FAIL cost table: %s\n", cerr.c_str());
        } else {
            std::printf("  ok   cost table loaded, %d priced ingredients\n", costs.size());
        }
        // 100 g of romaine at 1.77/kg.
        bool known = false;
        expect_near("cost of 100 g romaine",
                    costs.cost_of("Romaine Base", Kind::Base, 100, &known), 0.177, 0.001);
        ++checks;
        if (!known) { ++failures; std::printf("  FAIL romaine should be a real entry\n"); }
        else std::printf("  ok   romaine priced from the table\n");
        bool unknown_known = true;
        costs.cost_of("Nonesuch", Kind::Protein, 100, &unknown_known);
        ++checks;
        if (unknown_known) { ++failures; std::printf("  FAIL unlisted should fall back\n"); }
        else std::printf("  ok   unlisted ingredient falls back and is flagged\n");

        // The source column: KitchenOS prices, and placeholders for the rest.
        ++checks;
        if (costs.source_of("Suadero Beef") != CostSource::KitchenOs
            || costs.source_of("Romaine Base") != CostSource::KitchenOs
            || costs.source_of("Chicken Herby") != CostSource::Placeholder
            || costs.source_of("Nonesuch") != CostSource::Placeholder) {
            ++failures;
            std::printf("  FAIL price sources read from the source column\n");
        } else std::printf("  ok   price sources read from the source column\n");

        // A finished bowl is costed at its final masses, not its starting portions.
        std::vector<BowlItem> bowl(2);
        bowl[0].name = "White Rice";
        bowl[0].kind = Kind::Base;
        bowl[0].start_g = 200;
        bowl[0].final_g = 255;
        bowl[1].name = "Guajillo Cumin Chicken";
        bowl[1].kind = Kind::Protein;
        bowl[1].start_g = 170;
        bowl[1].final_g = 170;
        const BowlCost bc = cost_bowl(bowl, costs);
        expect_near("bowl cost at final masses", bc.total, 0.255 * 1.22 + 0.170 * 7.56, 0.001);
        ++checks;
        if (!bc.complete() || !bc.all_kitchenos()) {
            ++failures;
            std::printf("  FAIL a KitchenOS-priced bowl reads as complete\n");
        } else std::printf("  ok   a KitchenOS-priced bowl reads as complete\n");

        SauceCups two;
        two.cups = 2;
        expect_near("two sauce cups in oz", two.volume_oz(), 6.763, 0.01);
    }

    std::printf("\nPer-brand feasibility audit\n");
    {
        SimSettings ls;
        const BrandAudit a = audit_brand(*farmstand, curves, ls);

        expect_true("every recipe is audited",
                    a.rows.size() == farmstand->recipes.size());
        expect_true("counts partition the rows",
                    a.complete + a.partial + a.customer_built
                        == static_cast<int>(a.rows.size()));

        bool ordered = true;
        for (size_t i = 1; i < a.rows.size(); ++i)
            if (a.rows[i].severity() > a.rows[i - 1].severity()) ordered = false;
        expect_true("rows are ordered worst first", ordered);

        int failing = 0, customer_built = 0;
        for (const RecipeAudit &r : a.rows) {
            if (r.customer_built) { ++customer_built; continue; }
            if (!r.legacy_ok() && r.complete_bowl) ++failing;
        }
        expect_true("legacy_failing counts exactly the failing recipes",
                    a.legacy_failing() == failing);
        expect_true("overflowing and never-filling are counted apart",
                    a.legacy_over > 0 && a.legacy_short > 0);
        expect_true("customer-built bowls are excluded from the failure count",
                    a.customer_built == customer_built && customer_built > 0);

        const RecipeAudit *ranch = row_named(a, "Farmstand Ranch Salad");
        expect_true("Ranch Salad is found", ranch != nullptr);
        if (ranch) {
            expect_true("Ranch Salad overflows as written",
                        ranch->legacy.verdict == Verdict::OverAtStart);
            expect_true("Ranch Salad is judged a complete bowl", ranch->complete_bowl);
        }

        const RecipeAudit *chili = row_named(a, "Chili Crisp Crunch Salad");
        expect_true("Chili Crisp never reaches its floor",
                    chili && chili->legacy.verdict == Verdict::Saturated);

        const RecipeAudit *byo = row_named(a, "Build Your Own Farmstand Bowl");
        expect_true("the build-your-own template is audited, not dropped",
                    byo && byo->customer_built && byo->pinned == 0);
        expect_true("a customer-built bowl is never reported as a failure",
                    byo && byo->severity() == 0);

        // A partial template pins only a protein; judging it as a finished bowl would
        // report a false failure, so it is separated rather than counted as one.
        const BrandAudit cow = audit_brand(*cowgirl, curves, ls);
        const RecipeAudit *pollo = row_named(cow, "Pollo Verde Asado Bowl");
        expect_true("a one-ingredient template is flagged partial, not complete",
                    pollo && !pollo->complete_bowl && !pollo->customer_built);
        expect_true("a partial falling short is not a failure",
                    pollo && pollo->legacy.verdict == Verdict::Saturated
                        && pollo->severity() == 0);
        expect_true("finished bowls sort above modifier templates at equal severity",
                    cow.rows.front().complete_bowl);
        // Seven protein-only templates all fall short; none of them may be counted.
        // (Hungry Cowboy used to fall short too, until the target was taken from the
        // food room, which the cups make smaller.)
        expect_true("partial shortfalls stay out of the brand's failure count",
                    cow.partial == 7 && cow.legacy_short == 0);

        bool volume_ran = true;
        for (const RecipeAudit &r : a.rows)
            if (!r.customer_built && r.volume.sim.frames.empty()) volume_ran = false;
        expect_true("the audit runs Volume Fill on every recipe", volume_ran);
        const std::vector<std::string> lines = nonempty_lines(a.to_csv());
        expect_true("CSV carries a header and one row per recipe",
                    lines.size() == a.rows.size() + 1);
        const int width = csv_fields(lines.front());
        bool rectangular = true;
        for (const std::string &line : lines)
            if (csv_fields(line) != width) rectangular = false;
        expect_true("CSV rows are rectangular once quoting is honoured", rectangular);
    }

    std::printf("\nSauce cups take space in both models\n");
    {
        SimSettings none;
        none.sauce.cups = 0;
        expect_near("no cups leaves the whole bowl", none.food_capacity_oz(), 32.0, 1e-9);
        SimSettings two;
        two.sauce.cups = 2;
        expect_near("two cups", two.food_capacity_oz(), 32.0 - 6.763, 0.01);
        SimSettings over_max;
        over_max.sauce.cups = 5;
        expect_near("cups are capped at two", over_max.food_capacity_oz(),
                    two.food_capacity_oz(), 1e-9);

        // Yiayia's Garden fills the bowl almost exactly, so it is the case that the cups
        // decide. (Old Hank used to be; without Seeds in the bowl it ramps over anyway.)
        const Recipe *hank = nullptr;
        for (const Recipe &r : farmstand->recipes)
            if (r.name == "Yiayia S Mediterranean Garden") hank = &r;
        expect_true("Yiayia's Garden is found", hank != nullptr);
        if (hank) {
            std::vector<BowlItem> items =
                bowl_from_recipe(*farmstand, *hank, curves);
            SimSettings s;
            s.floor_g = farmstand->floor_for(names_in(items))->minimum_product_weight_g;
            s.sauce.cups = 0;
            expect_eq("without cups it fits", verdict_name(simulate(items, s).verdict),
                      "Fits");
            // It starts under the reduced ceiling and the ramp pushes it through.
            s.sauce.cups = 1;
            expect_eq("one cup puts it over", verdict_name(simulate(items, s).verdict),
                      "OverWhileRamping");
        }
    }

    std::printf("\nBowl geometry: cups and chunks by height\n");
    {
        // The measured bowl: 45 mm deep, 160 mm across the floor and 180 mm at the rim,
        // under a lid rising 5 mm over a 160 mm centre. Cups 30 mm tall, 65 mm across
        // the lid, 45 mm at the base.
        BowlGeometry g;
        g.enabled = true;
        // lab37's compiled share by default; these checks use half, for round numbers.
        expect_near("pieces stand a third above the food by default, as in lab37",
                    g.piece_above_food_share, 0.33, 1e-12);
        g.piece_above_food_share = 0.5;
        SauceCups none, one, two;
        none.cups = 0;
        one.cups = 1;
        two.cups = 2;
        const double kOz = 29.5735295625;
        // Bottom `a` mm of a frustum that widens from radius r0 by `grow` over `h`.
        auto frustum = [](double r0, double grow, double h, double a) {
            const double r1 = r0 + grow * a / h;
            return M_PI * a / 3.0 * (r0 * r0 + r0 * r1 + r1 * r1);
        };
        auto bowl_mm3 = [&](double a) { return frustum(80.0, 10.0, 45.0, a); };

        expect_near("a whole cup is 72 ml, near the camera's 70",
                    g.cup_volume_below_mm3(30.0) / 1000.0, 72.06, 0.01);
        BowlGeometry straight = g;
        straight.cup_base_diameter_mm = straight.cup_diameter_mm;
        expect_near("a straight-sided cup is a column",
                    straight.cup_volume_below_mm3(20.0), M_PI * 32.5 * 32.5 * 20.0, 1e-6);

        expect_near("the bowl holds 1023 ml to the rim", g.rim_ml(), 1022.59, 0.01);
        {
            // lab37's compiled bowls: the 32 oz one is BowlGeometry's own default, and
            // the 44 oz one is 60 mm deep under the same lid.
            const auto &sizes = compiled_bowl_sizes();
            expect_true("lab37 compiles a 32 oz and a 44 oz bowl",
                   sizes.size() == 2 && sizes[0].name == "Bowl32Oz" && sizes[1].name == "Bowl44Oz");
            BowlGeometry b32 = g, b44 = g;
            compiled_bowl_size("Bowl32Oz").apply_to(b32);
            compiled_bowl_size("Bowl44Oz").apply_to(b44);
            expect_near("the 32 oz bowl is the default bowl", b32.rim_ml(), g.rim_ml(), 1e-9);
            expect_near("the 44 oz bowl holds 1363 ml to the rim", b44.rim_ml(), 1363.45, 0.01);
            expect_near("44 oz bowl capacity", compiled_bowl_size("Bowl44Oz").capacity_oz, 44, 0);
            expect_true("an unknown size takes the 32 oz bowl",
                   compiled_bowl_size("Bowl40Oz").name == "Bowl32Oz");
        }
        expect_near("the lid's raised centre adds a 160 mm disc 5 mm deep",
                    g.volume_below_mm3(50.0) - g.volume_below_mm3(45.0),
                    M_PI * 80.0 * 80.0 * 5.0, 1e-6);
        const double fill_mm = g.height_of_mm3(32.0 * kOz * 1000.0);
        expect_near("32 oz is a fill line 3.0 mm below the rim", fill_mm, 41.98, 0.01);

        expect_near("no cups, no chunks: the fill line", food_capacity_oz(32, none, g, 0),
                    32.0, 1e-6);
        // Pressed cups take their whole charge each (SauceCups::cup_ml, 100 ml), not just
        // the part below the surface: they land tilted or upside down and do not stand
        // clear above the food.
        const double cup_ml = SauceCups{}.cup_ml;
        expect_near("a cup is charged 100 ml", cup_ml, 100.0, 1e-12);
        const double pressed = 32.0 - 2 * cup_ml / kOz;
        expect_near("pressed cups cost their whole charge", food_capacity_oz(32, two, g, 0),
                    pressed, 1e-6);
        expect_near("each cup costs the same", food_capacity_oz(32, one, g, 0),
                    32.0 - cup_ml / kOz, 1e-6);
        SauceCups smaller = two;
        smaller.cup_ml = 70;
        expect_near("a set charge is what each cup takes", food_capacity_oz(32, smaller, g, 0),
                    32.0 - 2 * 70.0 / kOz, 1e-6);
        // A 20 mm protein with half its height above the food needs the surface at 40 mm,
        // under the fill line; a 10 mm one needs it at 45 mm, which the fill line clears.
        const double chunky = (bowl_mm3(40.0) - 2 * cup_ml * 1000.0) / 1000.0 / kOz;
        expect_near("a tall chunk lowers the surface", food_capacity_oz(32, two, g, 20), chunky,
                    1e-6);
        expect_near("a short chunk clears the lid for free", food_capacity_oz(32, two, g, 10),
                    pressed, 1e-6);

        expect_near("a fill above the rim reaches into the lid",
                    food_capacity_oz(1100.0 / kOz, none, g, 0), 1100.0 / kOz, 1e-6);
        // Mounding: each layer a cone from the centre at its own slope, cut off by the
        // walls and piled on what is below.
        auto peak = [&](std::vector<MoundLayer> layers) { return mound_peak_mm(g, layers); };
        expect_near("a 0 degree mound is a level fill", peak({{600e3, 0}}),
                    g.height_of_mm3(600e3), 0.1);
        // A heap too small to reach the walls is a plain cone: V = pi h^3 / (3 tan^2).
        const double tan30 = std::tan(M_PI / 6);
        const double cone = M_PI * 40.0 * 40.0 * 40.0 / (3.0 * tan30 * tan30);
        expect_near("a small heap is a cone", peak({{cone, 30}}), 40.0, 0.2);
        expect_true("a mound peaks above the level it would settle to",
                    peak({{600e3, 30}}) > g.height_of_mm3(600e3) + 10);
        const std::vector<double> rings = mound_radii(g);
        const std::vector<std::vector<double>> heap = mound_surfaces(g, {{cone, 30}});
        expect_near("its surface falls away at the slope", heap.back()[0] - heap.back()[60],
                    (rings[60] - rings[0]) * tan30, 0.01);
        // Layers pile on each other: a steep topping on a level base peaks higher than
        // the same volume all level, and lower than all steep.
        const double mixed = peak({{400e3, 0}, {200e3, 30}});
        expect_true("a steep layer on a flat one makes a peak",
                    mixed > peak({{600e3, 0}}) + 5 && mixed < peak({{600e3, 30}}));
        expect_near("layers keep their volume",
                    [&] {
                        const auto s = mound_surfaces(g, {{400e3, 0}, {200e3, 30}});
                        const auto f = mound_surfaces(g, {}).front();
                        double v = 0, dr = rings[1] - rings[0];
                        for (size_t i = 0; i < rings.size(); ++i)
                            v += 2 * M_PI * rings[i] * dr * (s.back()[i] - f[i]);
                        return v;
                    }(),
                    600e3, 600e3 * 0.002);
        // Roll-off: chunks that roll off anything steeper than 10 degrees leave a 15
        // degree couscous mound's top bare and ring its foot instead.
        {
            const std::vector<MoundLayer> stays = {{400e3, 15, -1}, {150e3, 40, -1}};
            const std::vector<MoundLayer> rolls = {{400e3, 15, -1}, {150e3, 40, 10}};
            const auto s_stay = mound_surfaces(g, stays), s_roll = mound_surfaces(g, rolls);
            const auto base = mound_surfaces(g, {{400e3, 15, -1}});
            expect_near("rolled chunks leave the centre bare", s_roll.back()[0], base.back()[0],
                        1e-9);
            expect_true("chunks that stay pile on the centre", s_stay.back()[0] > base.back()[0] + 5);
            // Somewhere off-centre the rolled layer is thicker than the one that stayed.
            bool ridge = false;
            for (size_t i = rings.size() / 2; i < rings.size(); ++i)
                ridge |= s_roll.back()[i] > s_stay.back()[i] + 2;
            expect_true("and pile in a ridge round its foot", ridge);
            double v = 0, dr = rings[1] - rings[0];
            for (size_t i = 0; i < rings.size(); ++i)
                v += 2 * M_PI * rings[i] * dr * (s_roll.back()[i] - base.back()[i]);
            expect_near("a rolled layer keeps its volume", v, 150e3, 150e3 * 0.003);
            expect_near("on an empty, flat floor nothing rolls",
                        mound_peak_mm(g, {{300e3, 30, 5}}), mound_peak_mm(g, {{300e3, 30, -1}}),
                        1e-9);
        }
        BowlItem steep, flat_item;
        steep.mound_slope_deg = 40;
        steep.roll_off_deg = 12;
        BowlGeometry deflt = g;
        deflt.mound_slope_deg = 15;
        const std::vector<MoundLayer> ml =
            mound_layers({flat_item, steep}, {10.0, 5.0}, deflt, 2.0);
        expect_true("unset slopes take the default, set ones their own, volumes scale",
                    ml.size() == 2 && ml[0].slope_deg == 15 && ml[1].slope_deg == 40
                        && ml[0].roll_off_deg < 0 && ml[1].roll_off_deg == 12
                        && std::fabs(ml[1].volume_mm3 - 10.0 * 29.5735295625 * 1000) < 1e-6);

        expect_near("the rim, less the pressed cups' whole volume", rim_food_oz(two, g),
                    (bowl_mm3(45.0) - 2 * cup_ml * 1000.0) / 1000.0 / kOz, 1e-6);


        BowlGeometry off;
        expect_near("geometry off keeps the volume model", food_capacity_oz(32, two, off, 20),
                    32.0 - two.volume_oz(), 1e-9);

        BowlItem rice, chicken;
        rice.kind = Kind::Base;
        rice.start_g = 150;
        chicken.kind = Kind::Protein;
        chicken.start_g = 95;
        chicken.piece_height_mm = 20;
        SimSettings ss;
        ss.geometry = g;
        const SimResult sr = simulate({rice, chicken}, ss);
        expect_near("simulate() finds the tallest chunk", sr.settings.chunk_height_mm, 20, 1e-9);
        expect_near("and judges the bowl against it", sr.settings.food_capacity_oz(),
                    food_capacity_oz(32, ss.sauce, g, 20), 1e-9);
    }

    std::printf("\nGrams for a volume\n");
    {
        // A compacting base under a flat-rate topping: the base's volume depends on the
        // topping's grams, so the inverse has to solve them together.
        BowlItem base, topping;
        base.kind = Kind::Base;
        base.has_curve = true;
        base.K = 0.5;
        base.p = 0.8;
        topping.kind = Kind::Topping;
        topping.flat_oz_per_100g = 4.5;
        const std::vector<BowlItem> items = {base, topping};
        const std::vector<double> targets = {10.0, 3.0};

        SimSettings on;
        on.compress = true;
        on.load_transfer = 1.0;
        const Frame f = bowl_frame(items, grams_for_volumes(items, targets, on), on);
        expect_near("compressed base lands on its volume", f.per_item_oz[0], targets[0], 1e-6);
        expect_near("and the topping on its", f.per_item_oz[1], targets[1], 1e-6);

        SimSettings off;
        const std::vector<double> g = grams_for_volumes(items, targets, off);
        expect_near("uncompressed, the base inverts its curve", g[0], std::pow(10.0 / 0.5, 1 / 0.8), 1e-4);
        expect_near("and the topping its flat rate", g[1], 3.0 / 4.5 * 100, 1e-4);
        expect_near("a zero volume is zero grams", grams_for_volumes(items, {0.0, 3.0}, on)[0], 0.0, 1e-12);
    }

    std::printf("\nPiece heights\n");
    {
        PieceHeights pieces{{"Chicken Tex-Mex", 25.0}, {"Beef Shawarma", 0.0}};
        const LoadResult withp = load_menus(fixture_menus, nullptr, &pieces);
        const Menu *cg = by_brand(withp.menus, "The Hungry Cowgirl");
        const Ingredient *tex = cg ? cg->find("Chicken Tex-Mex") : nullptr;
        const Ingredient *shaw = cg ? cg->find("Beef Shawarma") : nullptr;
        const Ingredient *rice = cg ? cg->find("Mexican Rice") : nullptr;
        expect_near("a listed height is used", tex ? tex->piece_height_mm : -1, 25, 1e-9);
        expect_near("a listed 0 smears", shaw ? shaw->piece_height_mm : -1, 0, 1e-9);
        expect_true("an unlisted base smears", rice && rice->piece_height_mm == 0);
        const Ingredient *herby = nullptr;
        for (const Menu &m : withp.menus)
            if (!herby) herby = m.find("Chicken Herby");
        expect_true("an unlisted protein takes the placeholder",
                    herby && herby->piece_height_mm == kPlaceholderProteinPieceMm
                        && herby->piece_height_placeholder);

        const std::string path = temp_path("bowlfill-verify-pieces.csv");
        PieceHeights back;
        expect_true("piece heights round-trip through CSV",
                    save_piece_heights(path, pieces) && load_piece_heights(path, back)
                        && back == pieces);
        fs::remove(path);
    }

    std::printf("\nCombinatorial sweep\n");
    {
        // Bases only, one sauce: 5 single-base bowls plus 10 pairs.
        SweepLimits base_only;
        base_only.min_proteins = base_only.max_proteins = 0;
        base_only.min_toppings = base_only.max_toppings = 0;
        base_only.max_sauces = 1;
        expect_near("base-only combinations", combinations_for(*farmstand, base_only), 15,
                    0.01);

        SweepLimits lim = base_only;
        lim.min_proteins = lim.max_proteins = 1;
        expect_near("exactly one protein", combinations_for(*farmstand, lim), 15 * 3, 0.01);
        lim.min_toppings = lim.max_toppings = 1;
        // 11 toppings, now that the sauces go in cups instead.
        expect_near("exactly one topping", combinations_for(*farmstand, lim), 15 * 3 * 11,
                    0.01);
        lim.max_sauces = 2;
        expect_near("the second sauce doubles the space", combinations_for(*farmstand, lim),
                    15 * 3 * 11 * 2, 0.01);

        // The menu requires a base, a topping and a sauce, so the default sweep must
        // never emit a bowl missing any of them.
        const SweepLimits fallback;
        SweepLimits no_floor_bounds = fallback;
        no_floor_bounds.min_toppings = 0;
        expect_true("dropping the topping minimum admits strictly more bowls",
                    combinations_for(*farmstand, no_floor_bounds)
                        > combinations_for(*farmstand, fallback));
        SweepLimits no_protein_bound = fallback;
        no_protein_bound.min_proteins = 0;
        expect_true("dropping the protein minimum admits strictly more bowls",
                    combinations_for(*farmstand, no_protein_bound)
                        > combinations_for(*farmstand, fallback));

        bool grows = true;
        std::int64_t prev = 0;
        for (int k = 1; k <= 5; ++k) {
            SweepLimits step;
            step.max_toppings = k;
            const std::int64_t n = combinations_for(*farmstand, step);
            if (n <= prev) grows = false;
            prev = n;
        }
        expect_true("raising the topping cap strictly grows the space", grows);

        const SweepPlan plan = plan_sweep(*farmstand, base_only);
        expect_near("plan rows = combinations x recipes", plan.rows(), 15 * 12, 0.01);

        std::ostringstream out;
        std::vector<SweepTotals> totals;
        // Compression is forced on for every swept bowl, so passing it off must not
        // change what comes out.
        SimSettings no_compress;
        no_compress.compress = false;
        const bool finished =
            run_sweep({farmstand}, curves, no_compress, nullptr, base_only, out, {}, &totals);
        const std::string csv = out.str();
        expect_true("sweep runs to completion", finished);
        expect_near("rows emitted = rows planned", totals.at(0).rows, plan.rows(), 0.01);

        const std::vector<std::string> lines = nonempty_lines(csv);
        expect_near("CSV line count", lines.size(), plan.rows() + 1, 0.01);
        const int width = csv_fields(lines.front());
        bool rectangular = true;
        for (const std::string &line : lines)
            if (csv_fields(line) != width) rectangular = false;
        expect_true("sweep CSV is rectangular", rectangular);

        expect_near("verdicts partition the rows",
                    totals.at(0).legacy_fits + totals.at(0).legacy_over
                        + totals.at(0).legacy_short,
                    totals.at(0).rows, 0.01);
        expect_true("the sweep carries Volume Fill", lines.front().find("volume_status") != std::string::npos
                                                         && lines.front().ends_with("volume_p_over_rim"));
        expect_near("Volume Fill outcomes partition the rows",
                    totals.at(0).volume_fits + totals.at(0).volume_short + totals.at(0).volume_over,
                    totals.at(0).rows, 0.01);

        // A recipe pin must survive into the swept bowl, and must not leak into a bowl
        // built by a recipe that does not pin that ingredient.
        const double romaine_portion = farmstand->find("Romaine Base")->full_portion();
        double pinned_g = 0, shell_g = 0;
        for (const std::string &line : lines) {
            const std::vector<std::string> f = split(line, ',');
            if (f.size() < 9 || f[3] != "Romaine Base") continue;
            if (f[1] == "Farmstand Ranch Salad") pinned_g = parse_double(f[8]).value_or(0);
            if (f[1] == "Build Your Own Farmstand Bowl") shell_g = parse_double(f[8]).value_or(0);
        }
        expect_near("a customer-built shell uses the menu portion", shell_g,
                    romaine_portion, 0.51);
        expect_true("a recipe's pinned weight overrides the menu portion",
                    pinned_g > 0 && std::fabs(pinned_g - romaine_portion) > 0.5);

        // Every recipe has to appear, including the shells the dropdown hides.
        int distinct = 0;
        for (const Recipe &r : farmstand->recipes)
            if (csv.find("," + r.name + ",") != std::string::npos) ++distinct;
        expect_near("every recipe appears in the sweep", distinct,
                    farmstand->recipes.size(), 0.01);
    }


    std::printf("\nBowl data import (one row per scanned bowl)\n");
    {
        // Volumes generated from the model at a known squash, so the fit must recover it.
        const double truth = 3.0;
        auto row = [](std::vector<std::pair<std::string, double>> items, int cups) {
            BowlRow r;
            r.items = std::move(items);
            r.cups = cups;
            return r;
        };
        const std::vector<BowlRow> mixed = {
            row({{"Romaine Base", 55}, {"White Jasmine Rice", 90}, {"Chicken Al Pastor", 100},
                 {"Pico de Gallo", 50}}, 2),
            row({{"Romaine Base", 100}, {"Pico de Gallo", 50}, {"Feta", 25}}, 0),
            row({{"Romaine Base", 80}, {"Massaged Kale", 40}, {"Chicken Al Pastor", 100}}, 1),
        };
        auto ml = [&](const BowlRow &r) {
            return predicted_scan_oz(r, curves, truth) * CurveSet::kMlPerFlOz;
        };
        // The camera reads each cup at its ~70 ml, not the 100 ml room planning charges it.
        expect_near("a scanned cup reads 70 ml, not its planning charge",
                    ml(row(mixed[0].items, 2)) - ml(row(mixed[0].items, 0)), 2 * SauceCups::kScannedCupMl, 1e-6);

        const std::string path = temp_path("bowlfill-verify-bowls.csv");
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        expect_true("temp file opens", static_cast<bool>(out));
        // Station spellings, in station (dispense) order.
        out << "Romaine Base,Massaged Kale,White Jasmine Rice retherm v11,"
               "Chicken Al Pastor [Cooked],Pico de Gallo,Feta,ml,cups,lid,notes\n";
        out << "55,,90,100,50,," << ml(mixed[0]) << ",2,closed,first bowl\n";
        out << "100,,,,50,25," << ml(mixed[1]) << ",,,\n";
        out << "80,40,,100,,," << ml(mixed[2]) << ",1,forced,\n";
        out << "60,,,,,,390,,,ladder\n";
        out << "120,,,,,,760,,,ladder\n";
        out << ",,,,,,,,,blank row with a note\n";
        out.close();

        BowlSheet sheet;
        std::string err;
        expect_true("bowl sheet loads", load_bowl_csv(path, sheet, &err));
        fs::remove(path);
        expect_eq("station names are cleaned",
                  join(sheet.ingredients, " | "),
                  "Romaine Base | Massaged Kale | White Jasmine Rice | Chicken Al Pastor | "
                  "Pico de Gallo | Feta");
        expect_near("bowls read", sheet.rows.size(), 5, 0.01);
        expect_near("mixed bowls", sheet.mixed_rows(), 3, 0.01);
        expect_near("rows skipped", sheet.skipped, 1, 0.01);
        expect_eq("columns keep dispense order",
                  sheet.rows[0].items.front().first + " > " + sheet.rows[0].items.back().first,
                  "Romaine Base > Pico de Gallo");
        expect_near("cups read", sheet.rows[0].cups, 2, 0.01);
        expect_eq("lid read", sheet.rows[2].lid, "forced");

        const std::vector<Observation> pts = single_ingredient_points(sheet);
        expect_near("ladder rows become curve points", pts.size(), 2, 0.01);
        expect_near("ml converted to oz", pts.empty() ? 0 : pts[0].ounces,
                    390 / CurveSet::kMlPerFlOz, 1e-9);

        const SquashFit fit = fit_squash(sheet, curves);
        expect_true("squash fit is valid", fit.valid);
        expect_near("squash recovers the generating factor", fit.load_transfer, truth, 0.01);
        expect_near("fitted error is ~0", fit.rmse_fitted_oz, 0.0, 0.01);
        expect_true("fitted beats no squash", fit.rmse_fitted_oz < fit.rmse_uncompressed_oz);
        expect_true("unmeasured ingredients are flagged",
                    contains(fit.flat_rate, "Chicken Al Pastor")
                        && contains(fit.flat_rate, "Pico de Gallo"));
    }

    std::printf("\nCurve fitting on the volume itself\n");
    {
        const double kOz = CurveSet::kMlPerFlOz;
        auto fit_of = [](const std::vector<std::pair<double, double>> &pts, FitSpace space) {
            CurveSet c;
            c.set_fit_space(space);
            for (const auto &[g, oz] : pts) c.add({"probe", g, oz, {}});
            c.refit();
            const Fit *f = c.fit("probe");
            return f ? *f : Fit{};
        };
        // Exact power-law data is recovered exactly.
        std::vector<std::pair<double, double>> exact;
        for (double g = 20; g <= 400; g += 20) exact.push_back({g, 0.5 * std::pow(g, 0.8)});
        const Fit lin = fit_of(exact, FitSpace::Linear);
        expect_near("recovers K", lin.K, 0.5, 1e-4);
        expect_near("recovers p", lin.p, 0.8, 1e-4);

        // A camera reading 5 ml low on every scan bends a log-log fit far more than a
        // fit on the volume: the small readings carry the log fit.
        std::vector<std::pair<double, double>> low;
        for (double g = 10; g <= 450; g += 20)
            low.push_back({g, (1.1 * g - 5.0) / kOz});   // truly linear, 5 ml short
        const double p_log = fit_of(low, FitSpace::Log).p, p_lin = fit_of(low, FitSpace::Linear).p;
        expect_true(std::format("a 5 ml zero error bends log-log (p {}) more than linear (p {})",
                                fixed(p_log, 3), fixed(p_lin, 3)),
                    p_log > p_lin && p_lin < 1.03);

        // Compression must leave a curve with p >= 1 at its measured volume: it shows
        // no self-compaction to scale. It used to collapse to K*g, even unloaded.
        {
            BowlItem rice;
            rice.name = "white rice";
            rice.kind = Kind::Base;
            rice.has_curve = true;
            rice.K = 0.02;
            rice.p = 1.13;
            rice.start_g = 150;
            BowlItem chicken;
            chicken.kind = Kind::Protein;
            chicken.start_g = 120;
            SimSettings on;
            on.compress = true;
            on.load_transfer = 1.0;
            const double want = rice.volume_oz(150);
            expect_near("p > 1 base keeps its volume under load",
                        simulate({rice, chicken}, on).first().per_item_oz[0], want, 1e-9);
            expect_near("p > 1 base keeps its volume alone",
                        simulate({rice}, on).first().per_item_oz[0], want, 1e-9);
        }

        // A trusted scale total rescales the robot's per-ingredient weights.
        {
            const std::string sp = temp_path("bowlfill-verify-scale.csv");
            expect_true("test file opens",
                        write_file(sp, "Romaine Base,lemon couscous,ml,scale_g\n70,140,500,231\n60,,300,\n"));
            BowlSheet sheet;
            load_bowl_csv(sp, sheet);
            expect_near("rows rescaled", sheet.rescaled, 1, 0.01);
            expect_near("the robot's split is kept: romaine 70 * 231/210",
                        sheet.rows[0].items[0].second, 77.0, 1e-9);
            expect_near("... couscous 140 * 231/210", sheet.rows[0].items[1].second, 154.0, 1e-9);
            expect_near("a row with no scale total is left alone", sheet.rows[1].items[0].second, 60.0, 1e-9);
            expect_near("largest correction reported", sheet.largest_rescale_g, 21.0, 1e-9);
            fs::remove(sp);
        }

        // The empty-bowl correction rescues small scans that read below zero.
        const std::string path = temp_path("bowlfill-verify-zero.csv");
        expect_true("test file opens", write_file(path, "test beans,ml\n2.3,-3\n4.4,-1\n100,105\n"));
        BowlSheet raw, fixed;
        load_bowl_csv(path, raw);
        load_bowl_csv(path, fixed, nullptr, -5.0);
        expect_near("uncorrected, negative readings are dropped", raw.rows.size(), 1, 0.01);
        expect_near("corrected by -5 ml, they count", fixed.rows.size(), 3, 0.01);
        expect_near("-3 ml reads as 2 ml", fixed.rows[0].ounces * kOz, 2.0, 1e-9);
        expect_near("105 ml reads as 110 ml", fixed.rows[2].ounces * kOz, 110.0, 1e-9);
        fs::remove(path);
    }

    std::printf("\nComposite curves for unmeasured proteins and toppings\n");
    {
        CurveSet c;
        // Two measured proteins, linear for easy averaging: 1.0 and 2.0 ml per g.
        // Al Pastor has far more readings; each must still count once.
        const double kOz = CurveSet::kMlPerFlOz;
        for (double g = 50; g <= 200; g += 5)
            c.add({"Chicken Al Pastor", g, 1.0 * g / kOz, {}});
        for (double g : {50.0, 200.0}) c.add({"Suadero Beef", g, 2.0 * g / kOz, {}});
        for (double g : {50.0, 200.0}) c.add({"test beans", g, 9.0 * g / kOz, {}});
        for (double g : {50.0, 200.0}) c.add({"Mexican Slaw", g, 3.0 * g / kOz, {}});
        for (double g : {50.0, 200.0}) c.add({"white rice", g, 1.5 * g / kOz, {}});
        c.refit();

        std::vector<std::string> members;
        const Fit pro = composite_curve(Kind::Protein, c, &members);
        expect_eq("protein composite takes the measured proteins only",
                  join(members, ", "), "Chicken Al Pastor, Suadero Beef");
        expect_near("each member counts once: halfway between 1.0 and 2.0 ml/g",
                    pro.volume_oz(120) * kOz, 1.5 * 120, 0.5);
        std::vector<std::string> tops;
        composite_curve(Kind::Topping, c, &tops);
        expect_eq("test curves are references, not food", join(tops, ", "), "Mexican Slaw");
        expect_true("bases never get a composite",
                    !composite_curve(Kind::Base, c).valid);

        const CurveChoice guajillo = choose_curve("Guajillo Cumin Chicken", Kind::Protein, c);
        expect_true("an unmeasured protein uses the composite",
                    guajillo.source == CurveSource::Composite && guajillo.from.size() == 2);
        expect_true("a measured protein uses its own curve",
                    choose_curve("Suadero Beef", Kind::Protein, c).source
                        == CurveSource::Own);
        expect_true("a family stand-in wins over the composite",
                    choose_curve("White Jasmine Rice", Kind::Base, c).source
                        == CurveSource::Family);
        CurveSet empty;
        expect_true("nothing measured: flat rate",
                    choose_curve("Guajillo Cumin Chicken", Kind::Protein, empty).source
                        == CurveSource::Flat);
    }

    std::printf("\nBackfill from a rigid reference, and impossible readings\n");
    {
        // A camera that reads true volume t as 0.8 * t^1.1 ml. Test beans are rigid
        // (true = g / 0.8); the food's true volume is 1.5 ml per g.
        auto camera = [](double true_ml) { return 0.8 * std::pow(true_ml, 1.1); };
        const fs::path root = temp_path("bowlfill-verify-backfill");
        fs::remove_all(root);
        fs::create_directories(root);
        {
            std::ofstream out(root / "beans.csv", std::ios::binary);
            expect_true("test file opens", static_cast<bool>(out));
            out << "test beans,ml\n";
            for (double g = 10; g <= 460; g += 15) out << g << "," << camera(g / 0.8) << "\n";
        }
        {
            std::ofstream out(root / "food.csv", std::ios::binary);
            expect_true("test file opens", static_cast<bool>(out));
            out << "slaw,ml\n";
            for (double g : {20.0, 60.0, 120.0, 200.0}) out << g << "," << camera(1.5 * g) << "\n";
        }
        // 40 g reading 12 ml: below its solids
        expect_true("test file opens", write_file((root / "wet.csv").string(), "pico,ml\n40,12\n60,70\n"));

        const double kOz = CurveSet::kMlPerFlOz;
        auto slaw_ratio = [&](const CurveSet &c, double g) {
            for (const Observation &o : c.observations())
                if (o.ingredient == "slaw" && std::fabs(o.grams - g) < 1e-6)
                    return o.ounces * kOz / (1.5 * g);
            return -1.0;
        };
        CurveSet plain, back;
        load_measurements(root.string(), plain);
        MeasurementOptions bo;
        bo.backfill = true;
        const MeasurementSet bs = load_measurements(root.string(), back, bo);
        expect_true("the reference is found", bs.backfill.valid && bs.backfill.reference == "test beans");
        expect_near("it learns the camera's bend", bs.backfill.p, 1.1, 0.01);
        const double low = slaw_ratio(back, 20), high = slaw_ratio(back, 200);
        expect_true(std::format("without it, small readings run low (read/true {} at 20 g, {} at 200 g)",
                                fixed(slaw_ratio(plain, 20), 2), fixed(slaw_ratio(plain, 200), 2)),
                    slaw_ratio(plain, 20) < slaw_ratio(plain, 200) * 0.85);
        expect_near("backfilled, every size reads in the same proportion", low / high, 1.0, 0.01);
        CurveSet ref_check;
        bool beans_untouched = true;
        for (const Observation &o : back.observations())
            if (o.ingredient == "test beans")
                beans_untouched &= std::fabs(o.ounces * kOz - camera(o.grams / 0.8)) < 1e-3;
        expect_true("the reference itself is not corrected", beans_untouched);

        MeasurementOptions drop;
        drop.drop_impossible = true;
        CurveSet dropped_set;
        const MeasurementSet ds = load_measurements(root.string(), dropped_set, drop);
        expect_near("a reading below its solids is ignored", ds.dropped.count("pico") ? ds.dropped.at("pico") : 0, 1, 0.01);
        expect_near("the rest of that ingredient stays", dropped_set.count("pico"), 1, 0.01);
        expect_near("off again, it is back", plain.count("pico"), 2, 0.01);
        expect_true("the file is not changed",
                    read_file((root / "wet.csv").string()).find("40,12") != std::string::npos);
        fs::remove_all(root);
    }

    std::printf("\nOverfill odds and the 80%% range\n");
    {
        // Scatter: readings 10% either side of an exact curve, alternating.
        CurveSet c;
        for (int i = 0; i < 20; ++i) {
            const double g = 50 + 10 * i;
            c.add({"slaw", g, 0.1 * g * (i % 2 ? 1.1 : 0.9), {}});
        }
        c.refit();
        const Fit *f = c.fit("slaw");
        expect_near("a curve measures its own scatter (10%)", f ? f->rel_sd : 0, 0.10, 0.01);

        // Two items of 10 oz, each 10% scatter, no curve or dispense term: sd = sqrt(2) oz.
        BowlItem a, b;
        a.rel_sd = b.rel_sd = 0.10;
        a.curve_rel_se = b.curve_rel_se = 0.0;
        const FillUncertainty u = fill_uncertainty({a, b}, {10.0, 10.0}, 20.0, 22.0, nullptr);
        expect_near("median is the sum", u.median_oz, 20.0, 1e-12);
        expect_near("independent scatter adds in variance", u.sd_oz, std::sqrt(2.0), 1e-9);
        expect_near("80% range low", u.p10_oz, 20.0 - kZ80 * std::sqrt(2.0), 1e-9);
        expect_near("a median right at the room is a coin flip", u.p_over_room, 0.5, 1e-12);
        expect_near("2 oz of headroom at sd 1.414 is a 7.9% chance", u.p_over_rim,
                    0.5 * std::erfc(2.0 / (std::sqrt(2.0) * std::sqrt(2.0))), 1e-12);
        DispenseVariation d;
        d.topping = 0.10;
        a.kind = b.kind = Kind::Topping;
        DispenseVariation unbiased = d;
        unbiased.base_bias = unbiased.protein_bias = unbiased.topping_bias = 0;
        const FillUncertainty ud =
            fill_uncertainty({a, b}, {10.0, 10.0}, 20.0, 22.0, &unbiased);
        expect_near("dispense variation widens it (flat-rate items: p = 1)", ud.sd_oz, 2.0, 1e-9);
        DispenseVariation heavy = unbiased;
        heavy.topping_bias = 0.05;
        const FillUncertainty uh = fill_uncertainty({a, b}, {10.0, 10.0}, 20.0, 22.0, &heavy);
        expect_near("a robot running 5% heavy moves the median 5%", uh.median_oz, 21.0, 1e-9);
        BowlItem curved = a;
        curved.has_curve = true;
        curved.p = 0.8;
        expect_near("along a curve the shift is (1 + b)^p",
                    fill_uncertainty({curved}, {10.0}, 20.0, 22.0, &heavy).median_oz,
                    10.0 * std::pow(1.05, 0.8), 1e-9);
        expect_near("a weighed bowl (no dispense) has no bias",
                    fill_uncertainty({a, b}, {10.0, 10.0}, 20.0, 22.0, nullptr).median_oz,
                    20.0, 1e-12);

        // Stand-ins carry wider bands than measured curves.
        CurveSet m;
        // Readings 5% either side of their curves, so ranges have width.
        for (double g : {50.0, 100.0, 150.0, 200.0, 250.0, 300.0}) {
            const double wiggle = (static_cast<int>(g) / 50) % 2 ? 1.05 : 0.95;
            m.add({"Chicken Al Pastor", g, wiggle * g / 30.0, {}});
            m.add({"Suadero Beef", g, wiggle * g / 20.0, {}});
        }
        m.refit();
        const CurveChoice own = choose_curve("Suadero Beef", Kind::Protein, m);
        const CurveChoice comp = choose_curve("Guajillo Cumin Chicken", Kind::Protein, m);
        const CurveChoice flat = choose_curve("Corn", Kind::Topping, m);
        expect_true("a composite of members that disagree is wider than either",
                    comp.rel_sd > own.rel_sd + 0.1);
        expect_near("a flat rate carries the widest band", flat.rel_sd, kFlatRateRelSd, 1e-12);

        // The range check: bowls built exactly as the curves predict sit inside.
        BowlSheet sheet;
        for (double g : {60.0, 90.0, 120.0}) {
            BowlRow r;
            r.items = {{"Suadero Beef", g}, {"Chicken Al Pastor", g}};
            r.ounces = g / 20.0 + g / 30.0;
            sheet.rows.push_back(r);
        }
        BowlRow way_over;
        way_over.items = {{"Suadero Beef", 60.0}, {"Chicken Al Pastor", 60.0}};
        way_over.ounces = 3 * (60 / 20.0 + 60 / 30.0);
        sheet.rows.push_back(way_over);
        const RangeCheck rc = check_ranges(sheet, m, 0.0);
        expect_true(std::format("range check: {} inside, {} above", rc.inside, rc.above),
                    rc.bowls == 4 && rc.inside == 3 && rc.above == 1);

        // A simulated bowl carries its distribution.
        SimSettings ss;
        BowlItem rice;
        rice.kind = Kind::Base;
        rice.has_curve = true;
        rice.K = 0.05;
        rice.p = 1.0;
        rice.rel_sd = 0.1;
        rice.start_g = 300;
        const SimResult sr = simulate({rice}, ss);
        expect_true("simulate() fills in the distribution",
                    // 15 oz planned; the robot runs heavy by the base bias on average.
                    sr.fill.valid
                        && std::fabs(sr.fill.median_oz - 15.0 * (1 + ss.dispense.base_bias)) < 1e-9
                        && sr.fill.room_oz == ss.food_capacity_oz());
    }

    std::printf("\nMeasurement store (data/measurements)\n");
    {
        const fs::path root = temp_path("bowlfill-verify-store");
        fs::remove_all(root);
        fs::create_directories(root);
        auto write = [&](const std::string &name, const std::string &text) {
            expect_true("test file opens", write_file((root / name).string(), text));
        };
        write("curves.csv", "method,ingredient,g,ml\nrobot,white rice,100,90\nrobot,White Rice,200,170\n");
        write("bowls.csv", "Romaine Base,Pico de Gallo,ml,notes\n60,,390,\n120,,760,\n55,50,500,mixed\n");
        write(".~lock.bowls.csv#", "junk");
        write("broken.csv", "not,a,measurement\n");

        CurveSet curves;
        const MeasurementSet set = load_measurements(root.string(), curves);
        expect_near("both formats load from one folder", curves.observations().size(), 4, 0.01);
        expect_near("lock files are ignored", set.files.size(), 3, 0.01);
        expect_near("a broken file is reported, not fatal", set.failed_files(), 1, 0.01);
        expect_near("mixed bowls are kept for the squash fit", set.bowls.mixed_rows(), 1, 0.01);
        expect_true("names match regardless of case",
                    curves.fit("WHITE RICE") && curves.count("White rice") == 2);
        expect_eq("an unmeasured rice borrows a measured one",
                  to_lower(proxy_curve_for("White Jasmine Rice", curves)), "white rice");

        CurveSet couscous;
        couscous.add({"lemon couscous", 109, 98 / CurveSet::kMlPerFlOz, {}});
        couscous.add({"lemon couscous", 183, 213 / CurveSet::kMlPerFlOz, {}});
        couscous.refit();
        expect_eq("plain couscous borrows lemon couscous", proxy_curve_for("Couscous", couscous),
                  "lemon couscous");
        expect_eq("a measured ingredient borrows nothing",
                  proxy_curve_for("Lemon Couscous", couscous), "");

        CurveSet reloaded;
        load_measurements(root.string(), reloaded);
        expect_near("loading twice does not double up", reloaded.observations().size(), 4, 0.01);

        // Uploads land in the folder; the same file twice is stored once.
        const fs::path outside = temp_path("bowlfill-verify-upload");
        fs::remove_all(outside);
        fs::create_directories(outside);
        const std::string up = (outside / "curves.csv").string();
        expect_true("test file opens", write_file(up, "ingredient,g,ml\nfeta,50,60\n"));
        std::string err;
        const std::string stored = store_measurement_file(up, root.string(), &err);
        expect_eq("a name clash gets a numbered copy", fs::path(stored).filename().string(), "curves_2.csv");
        expect_eq("the same file again is not copied twice",
                  fs::path(store_measurement_file(up, root.string(), &err)).filename().string(),
                  "curves_2.csv");
        CurveSet after;
        load_measurements(root.string(), after);
        expect_near("a stored upload loads with the rest", after.observations().size(), 5, 0.01);
        fs::remove_all(root);
        fs::remove_all(outside);
    }

    std::printf("\nSauces are cups, never ramped ingredients\n");
    {
        // A sauce is one container in the bowl. Anything still in a brand's ingredients
        // can be stepped by the ramps and Volume Fill, so no sauce may be left there.
        std::vector<std::string> leaked;
        for (const Menu &m : loaded.menus)
            for (const auto &[name, ing] : m.ingredients)
                if (m.is_sauce(name) || is_sauce_name(name)) leaked.push_back(m.brand + ": " + name);
        expect_eq("no brand ramps a sauce", join(leaked, ", "), "");
        const Menu *jerk = by_brand(loaded.menus, "BIG JERK");
        expect_true("BIG JERK's chutney is a cup, unmapped",
                    jerk && jerk->is_sauce("MintCilantro Chutney")
                        && !jerk->find("MintCilantro Chutney"));
        expect_true("dressings and hummus are cups", is_sauce_name("Lemon Garlic Dressing")
                                                         && is_sauce_name("Hummus"));
    }

    std::printf("\nVolume Fill export for lab37\n");
    {
        SimSettings settings;
        settings.geometry.enabled = true;
        settings.compress = true;
        VolumeFillSettings vf;
        vf.fit_share = 0.85;
        const VolumeFillExport ex = export_volume_fill(loaded.menus, curves, settings, vf);

        // Only active brands reach lab37: a deprecated menu's spellings and curves stay out.
        const VolumeFillExport only = export_volume_fill(loaded.menus, curves, settings, vf,
                                                         {"casa condesa", "No Such Brand"});
        expect_eq("an active list exports just those brands (any case)", join(only.brands, ", "), "Casa Condesa");
        expect_true("the other brands are reported as left out",
                    std::find(only.skipped.begin(), only.skipped.end(), "Farmstand") != only.skipped.end());
        expect_eq("a listed brand with no menu is reported", join(only.missing, ", "), "No Such Brand");
        bool all_casa = !only.rows.empty();
        for (const VolumeFillRow &row : only.rows)
            all_casa = all_casa && row.brands == std::vector<std::string>{"Casa Condesa"};
        expect_true("every exported row comes from an active brand", all_casa);
        expect_true("the generated file names its brands",
                    only.source.find("// Brands: Casa Condesa (") != std::string::npos);
        expect_true("no active list means every brand", ex.skipped.empty() && ex.brands.size() > 1);

        const Ingredient &romaine = *farmstand->find("Romaine Base");
        const BowlItem r = make_item(romaine, curves);
        std::string spelling;
        for (const MenuName &n : farmstand->names)
            if (n.name == "Romaine Base") spelling = n.raw;
        expect_true("rows are keyed by the production spelling, with the window's curve in ml",
                    ex.source.find(std::format("{{\"{}\", {}, {}, 0}}",
                                               spelling, r.K * CurveSet::kMlPerFlOz, r.p))
                        != std::string::npos);
        expect_true("the manifest names the fields as the Catalog does",
                    ex.manifest.find("\"ml_at_1_g\"") != std::string::npos
                        && ex.manifest.find("\"volume_exponent\"") != std::string::npos
                        && ex.manifest.find("\"k\"") == std::string::npos);
        expect_true("sauces are cups, with no curve",
                    ex.source.find("{.ingredient_name = \"MintCilantro Chutney portion\", .cup = true}")
                        != std::string::npos);
        expect_true("the kind is left to the Catalog's category_name",
                    ex.source.find("VolumeFillKind") == std::string::npos
                        && ex.manifest.find("\"category_name\": \"Base\"") != std::string::npos
                        && ex.manifest.find("\"kind\"") == std::string::npos);
        size_t rice_rows = 0;
        for (const VolumeFillRow &row : ex.rows)
            if (row.ingredient_name == "White Jasmine Rice retherm v11") {
                ++rice_rows;
                expect_true("an ingredient lists every brand that serves it", row.brands.size() >= 2);
            }
        expect_near("an ingredient has one curve whichever brands serve it", rice_rows, 1, 0.01);
        bool curves_ok = true;
        for (const VolumeFillRow &row : ex.rows)
            if (row.kind != "Sauce") curves_ok = curves_ok && row.ml_at_1_g > 0 && row.volume_exponent > 0;
        expect_true("every dispensed ingredient gets a usable curve", curves_ok);
        expect_true("the manifest lists curves and sauces apart",
                    ex.manifest.find("\"volume_curves\"") != std::string::npos
                        && ex.manifest.find("\"sauces\"") != std::string::npos);
        expect_true("settings carry over", ex.source.find(".fit_share = 0.85,") != std::string::npos
                                               && ex.source.find(".compress = true,") != std::string::npos);
        expect_true("Manual Entry is not a brand", ex.source.find("\"Manual Entry\"") == std::string::npos);
    }

    std::printf("\nStacking layers, as lab37 stacks a bowl\n");
    {
        auto base = [](const char *name, double K, double p, int layer) {
            BowlItem it;
            it.name = name;
            it.kind = Kind::Base;
            it.has_curve = true;
            it.K = K;
            it.p = p;
            it.layer = layer;
            return it;
        };
        SimSettings s;
        s.compress = true;
        const BowlItem rice = base("Rice", 0.0452, 0.92, 1), couscous = base("Couscous", 0.06, 0.95, 1);
        const double forward = bowl_frame({rice, couscous}, {230, 240}, s).ounces;
        const double reversed = bowl_frame({couscous, rice}, {240, 230}, s).ounces;
        expect_near("two bases in one layer give the same volume in either order", forward, reversed, 1e-12);
        BowlItem rice_listed = rice, couscous_listed = couscous;
        rice_listed.layer = couscous_listed.layer = -1;
        expect_true("a measured bowl, in list order, still depends on its order",
                    std::abs(bowl_frame({rice_listed, couscous_listed}, {230, 240}, s).ounces
                             - bowl_frame({couscous_listed, rice_listed}, {240, 230}, s).ounces) > 1e-6);
        const BowlItem romaine = base("Romaine", 0.1, 0.8, 0);
        BowlItem romaine_grain = romaine;
        romaine_grain.layer = 1;
        expect_true("greens under the grains carry all of them, so the bowl is smaller",
                    bowl_frame({rice, romaine}, {200, 60}, s).ounces < bowl_frame({rice, romaine_grain}, {200, 60}, s).ounces);
    }

    std::printf("\nVolume per gram, for volume-proportional steps\n");
    {
        const double kMl = CurveSet::kMlPerFlOz;
        const Ingredient &romaine = *farmstand->find("Romaine Base");
        const BowlItem r = make_item(romaine, curves);
        const double added = grams_for_ml(r, 35, 50);
        expect_near("grams_for_ml adds exactly the volume asked for",
                    (r.volume_oz(35 + added) - r.volume_oz(35)) * kMl, 50, 1e-9);
        BowlItem flat;
        flat.flat_oz_per_100g = 4.5;
        expect_near("a flat-rate ingredient takes volume / rate",
                    grams_for_ml(flat, 80, 10), 10 / (4.5 / 100 * kMl), 1e-9);

        const std::vector<StepRow> rows = step_table(*farmstand, curves, 20);
        expect_near("one row per dispensed ingredient, sauces left out", rows.size(),
                    farmstand->ingredients.size(), 0.01);
        expect_true("bases come first", !rows.empty() && rows.front().kind == Kind::Base);
        const StepRow *row = nullptr;
        for (const StepRow &x : rows)
            if (x.ingredient == "Romaine Base") row = &x;
        expect_true("romaine has a row", row != nullptr);

        // The Catalog k and p shown per row are exactly what the export writes for every
        // production spelling the row stands for, so they can be copied into the Catalog.
        {
            const VolumeFillExport ex = export_volume_fill(loaded.menus, curves, SimSettings{}, VolumeFillSettings{});
            int compared = 0, matched = 0;
            for (const StepRow &x : rows)
                for (const std::string &raw : x.catalog_names)
                    for (const VolumeFillRow &e : ex.rows)
                        if (e.ingredient_name == raw) {
                            ++compared;
                            matched += e.ml_at_1_g == x.catalog_ml_at_1_g
                                       && e.volume_exponent == x.catalog_volume_exponent;
                        }
            expect_true("each row names the production spellings it stands for",
                        row && !row->catalog_names.empty());
            expect_true(std::format("Catalog curves match the export ({} of {})", matched, compared),
                        compared > 0 && matched == compared);
            const std::string tsv = catalog_curves_tsv(rows);
            expect_true("the Catalog copy has one line per spelling, with its category",
                        tsv.starts_with("ingredient_name\tcategory_name\tml_at_1_g\tvolume_exponent\n")
                            && tsv.find("\tBase\t") != std::string::npos);
        }
        if (row) {
            expect_near("ml per g is the portion's volume over its mass", row->ml_per_g,
                        r.volume_oz(row->portion_g) * kMl / row->portion_g, 1e-9);
            expect_near("g per ml is its inverse", row->g_per_ml * row->ml_per_g, 1, 1e-9);
            expect_true("a compacting curve adds less per gram than its average",
                        r.p >= 1 || row->marginal_ml_per_g < row->ml_per_g);
            expect_near("asking for the current step's volume gives back the current step",
                        grams_for_ml(r, row->portion_g, row->step_ml), row->step_g, 1e-9);
            expect_near("the step for the target adds the target",
                        (r.volume_oz(row->portion_g + row->step_g_for_target)
                         - r.volume_oz(row->portion_g)) * kMl,
                        20, 1e-9);
        }
        const std::vector<std::string> lines =
            nonempty_lines(step_table_csv("Farmstand", rows, 20));
        expect_near("CSV has a header and one line per row", lines.size(), rows.size() + 1, 0.01);
        expect_true("the header names the target", lines.front().find(",step_g_for_20_ml,") != std::string::npos
                    && lines.front().ends_with(",catalog_ml_at_1_g,catalog_volume_exponent"));
        bool rectangular = true;
        for (const std::string &line : lines)
            if (csv_fields(line) != csv_fields(lines.front())) rectangular = false;
        expect_true("step CSV is rectangular", rectangular);
    }

    std::printf("\nPortioner cups\n");
    {
        const double kMl = CurveSet::kMlPerFlOz;
        PortionerSettings ps; // 666 ml, 85%, 300 g
        expect_near("usable is capacity times the threshold", ps.usable_ml(), 666 * 0.85, 1e-9);
        expect_near("the weight limit defaults to 300 g", ps.max_g, 300, 1e-9);
        expect_near("nothing takes no cup", portioner_cups(0, 0, ps), 0, 0.01);
        expect_near("a small portion takes one", portioner_cups(100, 100, ps), 1, 0.01);
        expect_near("exactly at the threshold is still one", portioner_cups(ps.usable_ml(), 100, ps), 1, 0.01);
        expect_near("just past it takes two", portioner_cups(ps.usable_ml() + 0.5, 100, ps), 2, 0.01);
        expect_near("past two cups' worth takes three", portioner_cups(2 * ps.usable_ml() + 1, 100, ps), 3, 0.01);
        expect_near("exactly 300 g is still one", portioner_cups(100, 300, ps), 1, 0.01);
        expect_near("past 300 g takes two, however small", portioner_cups(100, 301, ps), 2, 0.01);
        expect_near("past 600 g takes three", portioner_cups(100, 601, ps), 3, 0.01);
        expect_near("the larger of the two counts wins", portioner_cups(2 * ps.usable_ml() + 1, 301, ps), 3, 0.01);
        {
            PortionerSettings unlimited = ps;
            unlimited.max_g = 0;
            expect_near("a 0 g limit means no limit", portioner_cups(100, 5000, unlimited), 1, 0.01);
        }
        expect_eq("the limit text names both", portioner_limit_text(ps), "85% of 666 ml (566 ml) or 300 g");

        // 10 ml per g, flat: 59.33 g fills the threshold.
        BowlItem flat;
        flat.name = "Flat";
        flat.kind = Kind::Protein;
        flat.flat_oz_per_100g = 1000 / kMl;
        expect_near("a flat rate holds threshold / rate grams", grams_in_ml(flat, ps.usable_ml()), ps.usable_ml() / 10, 1e-9);
        BowlItem curved;
        curved.has_curve = true;
        curved.K = 0.6;
        curved.p = 0.9;
        const double g = grams_in_ml(curved, ps.capacity_ml);
        expect_near("grams_in_ml inverts the curve", curved.volume_oz(g) * kMl, ps.capacity_ml, 1e-6);
        const PortionerCheck c = portioner_check(flat, 70, ps);
        expect_near("a check reads the unloaded volume", c.ml, 700, 1e-6);
        expect_near("its share is of the brim", c.share, 700 / 666.0, 1e-9);
        expect_true("700 ml is flagged", c.flagged());
        expect_true("by volume, not weight", !c.over_weight);
        {
            // 0.5 ml per g: 400 g is 200 ml, well inside the cup, but over 300 g.
            BowlItem dense = flat;
            dense.flat_oz_per_100g = 50 / kMl;
            const PortionerCheck d = portioner_check(dense, 400, ps);
            expect_near("a dense portion takes two cups by weight", d.cups, 2, 0.01);
            expect_true("and says so", d.over_weight && d.flagged());
            expect_near("its weight share is of 300 g", d.weight_share, 400 / 300.0, 1e-9);
            expect_true("and 300 g of it is fine", !portioner_check(dense, 300, ps).flagged());
        }
        ps.fill_share = 1.0;
        expect_true("a 100% threshold still flags past the brim", portioner_check(flat, 70, ps).flagged());
        expect_true("and not at 66 g", !portioner_check(flat, 66, ps).flagged());

        flat.final_g = 70;
        BowlItem other = flat;
        other.name = "Other";
        other.final_g = 10;
        const std::vector<PortionerCheck> flags = portioner_flags({flat, other}, PortionerSettings{});
        expect_near("only the oversized item is flagged", flags.size(), 1, 0.01);
        expect_near("most_cups is the largest", most_cups(portioner_checks({flat, other}, PortionerSettings{})), 2, 0.01);

        const std::vector<PortionerRow> rows = portioner_table(*farmstand, curves, PortionerSettings{});
        expect_near("one row per dispensed ingredient, sauces left out", rows.size(),
                    farmstand->ingredients.size(), 0.01);
        const std::vector<std::string> lines =
            nonempty_lines(portioner_table_csv("Farmstand", rows, PortionerSettings{}));
        expect_near("CSV has a header and one line per row", lines.size(), rows.size() + 1, 0.01);
        expect_true("the header names the threshold and capacity",
                    lines.front().find(",g_at_85_pct,g_to_brim_666_ml,g_per_cup_max_300_g,") != std::string::npos);
        bool capped = true;
        for (const PortionerRow &r : rows)
            if (std::fabs(r.g_per_cup - std::min(r.g_at_threshold, 300.0)) > 1e-9) capped = false;
        expect_true("one cup holds the threshold's grams, capped at 300 g", capped);
        bool rectangular = true;
        for (const std::string &line : lines)
            if (csv_fields(line) != csv_fields(lines.front())) rectangular = false;
        expect_true("portioner CSV is rectangular", rectangular);

        // A recipe with an oversized protein is flagged, counted and ranked above a clean one.
        const BrandAudit a = audit_brand(*farmstand, curves, SimSettings{}, VolumeFillSettings{},
                                         PortionerSettings{.capacity_ml = 50, .fill_share = 0.85});
        expect_true("a tiny cup flags the brand's recipes", a.portioner_flagged > 0);
        bool ranked = true;
        for (const RecipeAudit &r : a.rows)
            if (!r.portioner.empty() && r.severity() < 2) ranked = false;
        expect_true("a flagged recipe ranks at least 2", ranked);
        const std::string csv = a.to_csv();
        expect_true("the audit CSV carries the portioner columns",
                    nonempty_lines(csv).front().ends_with(",portioner_cups,portioner_flagged,portioner_at_max"));
        bool audit_rect = true;
        for (const std::string &line : nonempty_lines(csv))
            if (csv_fields(line) != csv_fields(nonempty_lines(csv).front())) audit_rect = false;
        expect_true("the audit CSV stays rectangular", audit_rect);
    }

    std::printf("\nBowl time, one bowl with the line to itself\n");
    {
        const fs::path dir = fs::temp_directory_path() / "bowlfill-verify-takt";
        fs::create_directories(dir);
        {
            std::ofstream(dir / "dispense.csv")
                << "# test\nrobot,station_id,ingredient_name,visits,dwell_p50_s\n"
                   "\"A, K119\",1,Bowl,100,1.5\n"
                   "\"A, K119\",3,Rice v2,30,12\n"
                   "\"B, K115\",4,Rice v2,900,10\n"
                   "\"A, K119\",5,Chicken,3,20\n"
                   "\"B, K115\",6,Chicken,500,15\n"
                   "\"B, K115\",7,Beans,4,9\n"
                   "\"B, K115\",20,Salsa portion,80,15.4\n"
                   "\"A, K119\",20,Lid,100,10\n"
                   "\"A, K119\",21,Bowl mover,100,12\n";
            std::ofstream(dir / "transit.csv")
                << "robot,station_id,next_station,legs,transit_p5_s,transit_p50_s\n"
                   "\"A, K119\",1,2,50,2,3\n"
                   "\"A, K119\",2,5,40,6,9\n"
                   "\"A, K119\",2,3,2,1,1\n"   // too few legs
                   "\"B, K115\",5,6,99,1,1\n"; // the other robot's line
            std::ofstream(dir / "aliases.csv") << "menu_name,dispense_name\nSalsa,Salsa portion\n";
        }
        TaktData data;
        std::string why;
        expect_true("dispense times load", data.load_dispense_csv((dir / "dispense.csv").string(), &why));
        expect_true("transit loads", data.load_transit_csv((dir / "transit.csv").string(), &why));
        expect_true("aliases load", data.load_aliases_csv((dir / "aliases.csv").string(), &why));
        expect_true("a missing alias file is fine", TaktData{}.load_aliases_csv((dir / "none.csv").string(), &why));
        expect_eq("quoted robot names keep their comma", data.dispense().front().robot, "A, K119");

        StationLayout layout;
        layout.robots = {"A, K119", "B, K115"};
        layout.line_robot = "A, K119";
        layout.min_visits = 20;
        layout.first_station = 1;
        layout.last_station = 8;
        layout.hop_s = 2.5;
        expect_near("the preferred robot wins with enough visits", data.best({"Rice v2"}, layout.robots, 20)->p50_s, 12, 1e-9);
        expect_near("too few there, the next robot", data.best({"Chicken"}, layout.robots, 20)->p50_s, 15, 1e-9);
        expect_near("too few everywhere, the most visited", data.best({"Beans"}, layout.robots, 20)->visits, 4, 0.01);
        expect_true("an alias finds the logged spelling", data.best({"Salsa"}, layout.robots, 20).has_value());
        expect_true("an unknown name has no time", !data.best({"Nope"}, layout.robots, 20));

        BowlItem rice, chicken, mystery;
        rice.name = "Rice";
        rice.kind = Kind::Base;
        rice.final_g = 200;
        rice.flat_oz_per_100g = 4;
        chicken = rice;
        chicken.name = "Chicken";
        chicken.kind = Kind::Protein;
        chicken.flat_oz_per_100g = 100; // 200 g: ~5900 ml, eleven cups at 85% of 666 ml
        mystery = rice;
        mystery.name = "Mystery";
        const PortionerSettings ps;
        const BowlTime t = ideal_bowl_time({rice, chicken, mystery}, {"Salsa"},
                                           {{"Rice v2"}, {"Chicken"}, {}}, {{"Salsa"}}, data, layout, ps);
        expect_near("stops: bowl, three ingredients, a sauce, lid, mover", t.stops.size(), 7, 0.01);
        const int chicken_cups = portioner_check(chicken, 200, ps).cups;
        expect_true("the big chicken portion takes several cups", chicken_cups > 2);
        expect_near("each extra cup adds half the median", t.stops[2].extra_s, 15 * 0.5 * (chicken_cups - 1), 1e-9);
        expect_eq("an unmeasured ingredient takes the default", to_string(t.stops[3].source), "default");
        expect_near("its default time", t.stops[3].total_s, layout.ingredient_s, 1e-9);
        expect_near("the sauce is measured under its alias", t.stops[4].total_s, 15.4, 1e-9);
        // 1->2 measured 2 s, 2->5 measured 6 s (2->3 has too few legs), 5..8 three default hops;
        // K115's 5->6 is another line.
        expect_near("conveyor: measured legs, then default hops", t.transit_s, 2 + 6 + 3 * 2.5, 1e-9);
        expect_near("positions measured", t.positions_measured, 4, 0.01);
        expect_near("positions defaulted", t.positions_default, 3, 0.01);
        double stations = 0;
        for (const BowlTimeLine &l : t.stops) stations += l.total_s;
        expect_near("the total is stations plus conveyor", t.total_s, stations + t.transit_s, 1e-9);
        layout.alignment_check = true;
        expect_near("an alignment check adds a stop",
                    ideal_bowl_time({rice}, {}, {{"Rice v2"}}, {}, data, layout, ps).stops.size(), 5, 0.01);
        fs::remove_all(dir);
    }

    std::printf("\nVolume Fill: dispensed on the 5 g grid, as lab37 rounds\n");
    {
        // 1 oz per 25 g, so 800 g is a 32 oz food room.
        auto item = [](Kind kind, double start, double step, double max) {
            BowlItem it;
            it.kind = kind;
            it.start_g = start;
            it.step_g = step;
            it.max_g = max;
            it.flat_oz_per_100g = 4.0;
            return it;
        };
        SimSettings s;
        s.bowl_capacity_oz = 32.0;
        s.sauce.cups = 0;
        VolumeFillSettings vf;

        // 852 g is over 800: 3.7 g a pass (3.2 base, 0.5 topping) takes 15 passes to fit,
        // 796.5 g with the base at 452 and the topping at 192.5. Nearest 5 g gives 450 and
        // 195, 797 g, which still fits. The protein, never stepped, keeps its off-grid 152 g.
        const std::vector<BowlItem> over = {item(Kind::Base, 500, 3.2, 600), item(Kind::Protein, 152, 0.5, 160),
                                            item(Kind::Topping, 200, 0.5, 250)};
        const VolumeFillResult nearest = volume_fill(over, s, vf);
        expect_near("a stepped-down base goes to the nearest 5 g", nearest.sim.items[0].final_g, 450, 1e-9);
        expect_near("so does a topping", nearest.sim.items[2].final_g, 195, 1e-9);
        expect_near("an unchanged portion stays as ordered", nearest.sim.items[1].final_g, 152, 1e-9);
        expect_near("the plan before rounding is kept", nearest.planned_oz * 25, 796.5, 1e-6);
        expect_near("the last frame is the bowl as dispensed", nearest.sim.last().grams, 797, 1e-9);

        // With 796.6 g to fit, the same 796.5 g plan fits but nearest 5 g (797 g) would
        // overfill it, so each changed portion rounds down instead: 450 and 190, 792 g.
        VolumeFillSettings snug;
        snug.fit_share = 796.6 / 800.0;
        const VolumeFillResult down = volume_fill(over, s, snug);
        expect_eq("rounding down keeps it fitting", to_string(down.status), "stepped down to fit");
        expect_true("within its limit", down.sim.last().ounces <= down.limit_oz + 1e-9);
        expect_near("the base rounds down", down.sim.items[0].final_g, 450, 1e-9);
        expect_near("and so does the topping, which nearest 5 g would round up", down.sim.items[2].final_g, 190, 1e-9);

        // Topped up, a portion is never rounded past its max: 403 g at most rounds down to 400.
        const VolumeFillResult up =
            volume_fill({item(Kind::Base, 397, 3.2, 403), item(Kind::Protein, 150, 0, 150)}, s, vf);
        expect_true("a stepped-up portion stays within its max", up.sim.items[0].final_g <= 403);
        expect_near("on the grid", std::fmod(up.sim.items[0].final_g, 5.0), 0, 1e-9);
    }

    std::printf("\nVolume Fill: step_g passes against the bowl\n");
    {
        // Flat-rate items keep the arithmetic in view: 1 oz per 25 g.
        auto item = [](Kind kind, double start, double step, double max) {
            BowlItem it;
            it.kind = kind;
            it.start_g = start;
            it.step_g = step;
            it.max_g = max;
            it.flat_oz_per_100g = 4.0;
            return it;
        };
        SimSettings s;
        s.bowl_capacity_oz = 32.0;
        s.sauce.cups = 0;   // a 32 oz food room
        VolumeFillSettings vf;

        // Over as written: 850 g is 34 oz. Rice and topping come down 5 g a pass each
        // (0.4 oz a pass) until it fits: five passes reach 800 g, exactly 32 oz. The
        // protein never moves.
        const std::vector<BowlItem> over = {item(Kind::Base, 500, 5, 600),
                                            item(Kind::Protein, 150, 0.5, 160),
                                            item(Kind::Topping, 200, 5, 250)};
        const VolumeFillResult down = volume_fill(over, s, vf);
        expect_eq("an overfull bowl is stepped down", to_string(down.status), "stepped down to fit");
        expect_near("until it fits", down.sim.last().ounces, 32.0, 1e-9);
        expect_near("in whole passes", down.passes_down, 5, 0);
        expect_near("the protein keeps its portion", down.sim.items[1].final_g, 150, 1e-9);
        expect_near("the base steps by its step_g", down.sim.items[0].final_g, 475, 1e-9);

        // Nothing goes below its share of the recipe portion: at 70%, 350 + 150 + 140 g
        // is 25.6 oz, still over a 20 oz limit.
        VolumeFillSettings tight;
        tight.fit_share = 20.0 / 32.0;
        const VolumeFillResult stuck = volume_fill(over, s, tight);
        expect_eq("past the lowest portions it is flagged", to_string(stuck.status),
                  "still over at the lowest");
        expect_near("bases stop at 70% of their portion", stuck.sim.items[0].final_g, 350, 1e-9);
        expect_near("toppings likewise", stuck.sim.items[2].final_g, 140, 1e-9);

        // Fits as written: topped up a pass at a time, proteins too, but never into
        // overfill. 700 g is 28 oz; each pass adds 10.5 g (0.42 oz), so nine passes
        // reach 31.78 oz and the tenth, which would pass 32, is not taken.
        const std::vector<BowlItem> under = {item(Kind::Base, 400, 5, 600),
                                             item(Kind::Protein, 150, 0.5, 200),
                                             item(Kind::Topping, 150, 5, 250)};
        const VolumeFillResult up = volume_fill(under, s, vf);
        expect_eq("a bowl with room is filled to the limit", to_string(up.status),
                  "filled to the limit");
        expect_near("one pass short of the limit", up.passes_up, 9, 0);
        expect_true("and within it", up.sim.last().ounces <= 32.0 + 1e-9
                                         && up.sim.last().ounces + 0.42 > 32.0);
        expect_true("proteins are raised with the rest", up.sim.items[1].final_g > 150);

        // The weight floor plays no part: a low floor, a high one, or none at all give
        // the same bowl.
        bool same = true;
        for (double floor : {0.0, 720.0, 900.0, 2000.0}) {
            s.floor_g = floor;
            const VolumeFillResult f = volume_fill(under, s, vf);
            same = same && f.status == up.status && f.passes_up == up.passes_up
                   && std::fabs(f.sim.last().grams - up.sim.last().grams) < 1e-9
                   && f.sim.settings.floor_g == 0;
        }
        expect_true("the weight floor makes no difference", same);
        s.floor_g = 900;
        expect_true("nor does it decide stepping down",
                    volume_fill(over, s, vf).passes_down == down.passes_down);
        s.floor_g = 0;

        VolumeFillSettings headroom;
        headroom.fit_share = 0.9;
        expect_true("a lower fit target stops sooner",
                    volume_fill(under, s, headroom).sim.last().ounces <= 0.9 * 32 + 1e-9);

        // 790 g is 31.6 oz: one more pass would reach 32.02, so it stays as written.
        const VolumeFillResult snug = volume_fill({item(Kind::Base, 490, 5, 600),
                                                   item(Kind::Protein, 150, 0.5, 200),
                                                   item(Kind::Topping, 150, 5, 250)},
                                                  s, vf);
        expect_eq("a snug bowl is already at the limit", to_string(snug.status),
                  "filled to the limit");
        expect_near("and is dispensed as written", snug.sim.last().grams, 790, 1e-9);

        // Low maxes: 240 g at most is 9.6 oz, so everything reaches its max under the limit.
        const VolumeFillResult small = volume_fill({item(Kind::Base, 100, 5, 120),
                                                    item(Kind::Protein, 50, 0.5, 60),
                                                    item(Kind::Topping, 50, 5, 60)},
                                                   s, vf);
        expect_eq("a bowl that cannot reach the limit ends at max", to_string(small.status),
                  "at max under the limit");
        expect_near("every ingredient at its max", small.sim.last().grams, 240, 1e-9);
    }

    std::printf("\nManual Entry\n");
    {
        const std::vector<std::string> catalog = ingredient_catalog(loaded.menus);
        expect_true("the catalogue lists ingredients and sauces from every brand",
                    contains(catalog, "Romaine Base") && contains(catalog, "Ranch"));
        expect_eq("a sauce is catalogued as one", catalog_kind(loaded.menus, "Ranch"), "sauce");
        expect_eq("a base is catalogued as one", catalog_kind(loaded.menus, "Romaine Base"), "base");

        const std::string protein = farmstand->names_of(Kind::Protein).front();
        ManualEntry entry;
        entry.stations[0] = {"Romaine Base", "base"};
        entry.stations[1] = {protein, "topping"};          // served as a topping here
        entry.stations[2] = {"Ranch", "sauce"};
        entry.stations[3] = {farmstand->names_of(Kind::Protein).back(), "protein"};
        entry.stations[4] = {"Dragonfruit Salsa", "topping"};   // no brand has it
        entry.stations[5] = {"Romaine Base", "base"};       // a second station, same thing
        entry.sauces = {"Ranch", "Smoked Honey"};
        entry.floor_g = 600;
        const Menu manual = manual_entry_menu(loaded.menus, entry);

        expect_eq("Manual Entry is its own brand", manual.brand, kManualEntryBrand);
        expect_near("one ingredient per distinct dispensing station",
                    manual.ingredients.size(), 4, 0.01);
        expect_eq("ingredients are offered in station order",
                  join(manual.names_of(Kind::Topping), "|"), protein + "|Dragonfruit Salsa");
        expect_true("a station's kind overrides the brand's",
                    manual.find(protein) && manual.find(protein)->kind == Kind::Topping);
        expect_near("a known ingredient keeps its brand's portion",
                    manual.find("Romaine Base")->full_portion(),
                    farmstand->find("Romaine Base")->full_portion(), 1e-9);
        const Ingredient *written = manual.find("Dragonfruit Salsa");
        expect_true("a written-in ingredient borrows typical settings, as an estimate",
                    written && written->source == WeightSource::Class
                        && written->full_portion() > 0 && written->step_increment_g > 0);
        expect_eq("sauce stations and listed sauces are the sauces, once each",
                  join(manual.sauces, "|"), "Ranch|Smoked Honey");
        expect_true("the floor applies to every bowl",
                    manual.floor_for({"Romaine Base"})
                        && manual.floor_for({"Romaine Base"})->minimum_product_weight_g == 600);
        expect_true("the brand can be swept", plan_sweep(manual, SweepLimits{}).rows() > 0);
        expect_true("an empty entry is empty", ManualEntry{}.empty() && !entry.empty());
        expect_true("an empty entry still builds",
                    manual_entry_menu(loaded.menus, ManualEntry{}).ingredients.empty());
    }

    std::printf("\nPool groups and fitted curves\n");
    {
        expect_eq("rice pools with the grains", automatic_group("white rice"), "grain");
        expect_eq("romaine pools with the greens", automatic_group("Romaine Base"), "green");
        expect_eq("a chicken pools with the proteins", automatic_group("Guajillo Cumin Chicken"), "protein");
        expect_eq("a salsa pools with the toppings", automatic_group("Pico de Gallo"), "topping");
        expect_eq("a listed protein's group does not depend on its case", automatic_group("broccoli"),
                  automatic_group("Broccoli"));
        expect_eq("nor does a listed green's", automatic_group("ROMAINE BASE"), "green");
        {
            // Two spellings of one ingredient, from different files, fit as one ingredient in one group.
            CurveSet two;
            two.add({"Broccoli", 50.0, 2.0, "a.csv"});
            two.add({"broccoli", 100.0, 4.0, "b.csv"});
            two.refit();
            const std::string in = fit_input_csv(two);
            expect_true("both spellings carry the first spelling's group",
                        in.find("Broccoli,protein,a.csv") != std::string::npos
                            && in.find("Broccoli,protein,b.csv") != std::string::npos
                            && in.find(",topping,") == std::string::npos);
        }
        const IngredientGroups set_by_hand = {{"Lemon Couscous", "grain"}, {"Sweet Potato", "dense topping"}};
        expect_eq("a listed group wins, whatever the case", pooling_group("lemon couscous", set_by_hand), "grain");
        expect_eq("a user's own group", pooling_group("sweet potato", set_by_hand), "dense topping");

        const fs::path root = temp_path("bowlfill-verify-fit");
        fs::remove_all(root);
        fs::create_directories(root);
        const std::string groups_path = (root / "ingredient_groups.csv").string();
        IngredientGroups round_trip;
        expect_true("groups save and load back",
                    save_ingredient_groups(groups_path, set_by_hand)
                        && load_ingredient_groups(groups_path, round_trip) && round_trip == set_by_hand);
        IngredientGroups none;
        expect_true("a missing groups file is not an error",
                    load_ingredient_groups((root / "absent.csv").string(), none) && none.empty());

        // Fit input: the points the curves rest on, without the calibration reference.
        CurveSet c;
        for (double g : {60.0, 120.0, 180.0}) c.add({"white rice", g, 1.8 * g / CurveSet::kMlPerFlOz, "day1.csv"});
        for (double g : {80.0, 160.0}) c.add({"Guajillo Cumin Chicken", g, 1.2 * g / CurveSet::kMlPerFlOz, "day1.csv"});
        for (double g : {50.0, 100.0}) c.add({"test beans", g, g / CurveSet::kMlPerFlOz, "beans.csv"});
        c.refit();
        const std::string input = fit_input_csv(c);
        expect_true("fit input has the expected header", input.starts_with("ingredient,group,batch,g,ml\n"));
        expect_true("fit input leaves the calibration reference out", input.find("test beans") == std::string::npos);
        expect_true("fit input carries group and batch",
                    input.find("white rice,grain,day1.csv,60.000,108.000") != std::string::npos);
        const std::string print = fit_fingerprint(input);
        expect_eq("the same data gives the same fingerprint", fit_fingerprint(fit_input_csv(c)), print);
        c.set_groups({{"white rice", "rice only"}});
        expect_true("regrouping changes the fingerprint", fit_fingerprint(fit_input_csv(c)) != print);
        c.set_groups({});

        // Without fitted curves everything is least squares, as before.
        expect_true("no fitted file means Missing", fit_status(c).state == FitState::Missing);
        FittedCurves absent;
        expect_true("a missing fitted file is not an error",
                    load_fitted_curves((root / "absent.json").string(), absent) && !absent.loaded);

        const double kOz = CurveSet::kMlPerFlOz;
        const std::string json = std::format(
            R"({{"schema": 1, "fitted_at": "2026-10-20T12:00:00-04:00", "fit_input_fingerprint": "{}",
                "batch_rel_sd": 0.15, "diagnostics": {{"divergences": 0, "max_rhat": 1.004}},
                "ingredients": [
                  {{"name": "white rice", "group": "grain", "k_oz": {}, "p": 1.0, "n": 3, "batches": 1,
                    "lo_g": 60, "hi_g": 180, "scatter_rel_sd": 0.05, "new_batch_rel_sd": 0.20}},
                  {{"name": "Guajillo Cumin Chicken", "group": "protein", "k_oz": {}, "p": 1.1, "n": 2,
                    "batches": 1, "lo_g": 80, "hi_g": 160, "scatter_rel_sd": 0.08, "new_batch_rel_sd": 0.22}}],
                "groups": [
                  {{"name": "grain", "k_oz": {}, "p": 1.0, "n": 1, "new_batch_rel_sd": 0.30}},
                  {{"name": "protein", "k_oz": {}, "p": 1.1, "n": 1, "new_batch_rel_sd": 0.35}}]}})",
            print, 1.75 / kOz, 0.5 / kOz, 1.6 / kOz, 0.55 / kOz);
        const std::string json_path = (root / "fitted_curves.json").string();
        expect_true("fitted curves file written", write_file(json_path, json));
        FittedCurves fitted;
        std::string why;
        expect_true("fitted curves load", load_fitted_curves(json_path, fitted, &why) && fitted.loaded);
        expect_near("two fitted ingredients", fitted.ingredients.size(), 2, 0.01);
        expect_near("batch spread read", fitted.batch_rel_sd, 0.15, 1e-9);
        c.set_fitted(fitted);
        expect_true("fitted on these points means Current", fit_status(c).state == FitState::Current);

        const Fit *rice = c.fit("White Rice");
        expect_true("a fitted ingredient uses its fitted curve",
                    rice && rice->fitted && std::fabs(rice->K - 1.75 / kOz) < 1e-12);
        const CurveChoice own = choose_curve("white rice", Kind::Base, c);
        expect_true("its spread is the new-batch spread, curve uncertainty included",
                    own.source == CurveSource::Own && std::fabs(own.rel_sd - 0.20) < 1e-12 && own.rel_se == 0);
        const CurveChoice lentils = choose_curve("Brown Rice and Lentils", Kind::Base, c);
        expect_true("an unmeasured grain takes the grain group's typical curve",
                    lentils.source == CurveSource::Group && std::fabs(lentils.K - 1.6 / kOz) < 1e-12
                        && std::fabs(lentils.rel_sd - 0.30) < 1e-12);
        expect_true("a group with nothing measured falls to the flat rate",
                    choose_curve("Pico de Gallo", Kind::Topping, c).source == CurveSource::Flat);

        // Tuned by hand: in place of the fitted curve, any case, keeping its range and scatter.
        c.set_tuned({{"WHITE RICE", {2.0 / kOz, 0.95}}, {"Pico de Gallo", {1.0 / kOz, 1.0}}});
        const Fit *tuned = c.fit("white rice");
        expect_true("a tuned curve takes the fitted one's place",
                    tuned && tuned->tuned && std::fabs(tuned->K - 2.0 / kOz) < 1e-12 && tuned->p == 0.95);
        expect_true("it keeps the fitted curve's range and scatter",
                    tuned && tuned->lo_g == 60 && tuned->hi_g == 180 && tuned->new_batch_rel_sd == 0.20);
        expect_true("the fitted curve is still there underneath",
                    c.untuned_fit("white rice") && !c.untuned_fit("white rice")->tuned
                        && std::fabs(c.untuned_fit("white rice")->K - 1.75 / kOz) < 1e-12);
        expect_true("with no curve of its own or of its group, an ingredient is not tuned",
                    !c.fit("Pico de Gallo"));
        expect_true("tuning leaves the fit input alone", fit_status(c).state == FitState::Current);

        // Unmeasured, it is tuned on its group's typical curve, keeping the group's scatter.
        c.set_tuned({{"Brown Rice and Lentils", {1.2 / kOz, 1.1}}});
        const CurveChoice tuned_lentils = choose_curve("Brown Rice and Lentils", Kind::Base, c);
        expect_true("an unmeasured ingredient can be tuned",
                    c.fit("Brown Rice and Lentils") && c.fit("Brown Rice and Lentils")->tuned
                        && std::fabs(tuned_lentils.K - 1.2 / kOz) < 1e-12 && tuned_lentils.p == 1.1);
        expect_true("it keeps the group curve's spread", std::fabs(tuned_lentils.rel_sd - 0.30) < 1e-12);
        expect_true("its tuning base is the group's typical curve",
                    c.tuning_base("Brown Rice and Lentils") && !c.untuned_fit("Brown Rice and Lentils")
                        && std::fabs(c.tuning_base("Brown Rice and Lentils")->K - 1.6 / kOz) < 1e-12);
        expect_true("the group's own curve is untouched",
                    std::fabs(choose_curve("Jasmine Rice", Kind::Base, c).K - 1.6 / kOz) < 1e-12);
        c.set_tuned({});
        expect_true("an empty map untunes", c.fit("white rice") && !c.fit("white rice")->tuned);

        // New measurements after the fit: still fitted where covered, flagged, and the
        // new ingredient uses least squares until refitted.
        for (double g : {40.0, 80.0}) c.add({"Mexican Slaw", g, 3.0 * g / kOz, "day2.csv"});
        c.refit();
        const FitStatus stale = fit_status(c);
        expect_true("measurements added since the fit mean Stale", stale.state == FitState::Stale);
        expect_eq("the new ingredient is named as unfitted", join(stale.unfitted, ", "), "Mexican Slaw");
        expect_true("it uses least squares meanwhile", c.fit("Mexican Slaw") && !c.fit("Mexican Slaw")->fitted);
        expect_true("the stale message says how to refit",
                    fit_status_message(stale, c.fitted()).find(refit_command()) != std::string::npos);
        expect_true("a bad file is refused", !write_file(json_path, "{not json") ||
                                                 !load_fitted_curves(json_path, fitted, &why));
        fs::remove_all(root);
    }

    std::printf("\nCurrent menus (menus/), loaded as the app loads them\n");
    {
        std::string why;
        NameMappings maps;
        PieceHeights pieces;
        expect_true("the name mappings load", load_name_mappings(assets + "/data/ingredient_aliases.csv", maps, &why));
        expect_true("the piece heights load", load_piece_heights(assets + "/data/ingredient_pieces.csv", pieces, &why));
        const LoadResult current = load_menus(assets + "/menus", &maps, &pieces);
        expect_eq("every menu file reads and parses", join(current.warnings, "; "), "");
        for (const std::string &w : current.issues) std::printf("  issue %s\n", w.c_str());

        std::vector<std::string> active;
        expect_true("the active brand list loads", load_active_brands(assets + "/data/active_brands.csv", active, &why));
        auto sorted_lower = [](std::vector<std::string> names) {
            for (std::string &n : names) n = to_lower(n);
            std::sort(names.begin(), names.end());
            return join(names, ", ");
        };
        std::vector<std::string> brands;
        for (const Menu &m : current.menus) brands.push_back(m.brand);
        expect_eq("menus/ holds exactly the active brands", sorted_lower(brands), sorted_lower(active));

        const SimSettings ls;
        for (const Menu &m : current.menus) {
            expect_true(std::format("{} has ingredients and recipes", m.brand),
                        !m.ingredients.empty() && !m.recipes.empty());
            const BrandAudit a = audit_brand(m, curves, ls);
            expect_near(std::format("{} audits every recipe", m.brand), a.rows.size(), m.recipes.size(), 0.01);
        }

        // Portioner cups on the real curves: a normal chicken portion prefills, a doubled-up
        // one does not.
        {
            const PortionerSettings ps;
            const Menu *chicken_menu = nullptr;
            const Ingredient *chicken = nullptr;
            for (const Menu &m : current.menus)
                for (const std::string &n : m.names_of(Kind::Protein))
                    if (!chicken && to_lower(n).find("chicken") != std::string::npos) {
                        chicken_menu = &m;
                        chicken = m.find(n);
                    }
            expect_true("an active menu has a chicken", chicken != nullptr);
            if (chicken) {
                const BowlItem it = make_item(*chicken, curves);
                const PortionerCheck small = portioner_check(it, 200, ps), big = portioner_check(it, 450, ps);
                std::printf("  note %s: 200 g = %.0f ml, 450 g = %.0f ml\n", chicken->name.c_str(), small.ml, big.ml);
                expect_near("200 g of chicken fits one portioner cup", small.cups, 1, 0.01);
                const double fits = std::min(grams_in_ml(it, ps.usable_ml()), ps.max_g);
                std::printf("  note one cup holds %.0f g of it at 85%% or 300 g\n", fits);
                expect_true("just under what one cup holds prefills", !portioner_check(it, fits - 5, ps).flagged());
                expect_true("just over it takes a second cup", portioner_check(it, fits + 5, ps).flagged());
                expect_true("450 g takes more room than 200 g", big.ml > small.ml);
                const std::vector<PortionerRow> rows = portioner_table(*chicken_menu, curves, ps);
                expect_near("the capacity table has a row per dispensed ingredient", rows.size(),
                            chicken_menu->ingredients.size(), 0.01);
            }
            for (const Menu &m : current.menus) {
                const BrandAudit a = audit_brand(m, curves, ls, VolumeFillSettings{}, ps);
                int flagged = 0;
                for (const RecipeAudit &r : a.rows) {
                    flagged += !r.portioner.empty();
                    for (const PortionerCheck &c : r.portioner)
                        std::printf("  note %s / %s: %s\n", m.brand.c_str(), r.recipe.c_str(),
                                    portioner_summary({c}).c_str());
                }
                expect_near(std::format("{} counts the recipes it flags", m.brand), a.portioner_flagged, flagged, 0.01);
            }
        }

        // Station times: which of the active menus' ingredients and sauces have a measured
        // dwell under one of their production spellings.
        {
            TaktData takt;
            std::string why_takt;
            expect_true("the dispense times load", takt.load_dispense_csv(assets + "/data/dispense_times.csv", &why_takt));
            expect_true("the station transit loads", takt.load_transit_csv(assets + "/data/station_transit.csv", &why_takt));
            const StationLayout layout;
            std::vector<std::string> unmatched;
            for (const Menu &m : current.menus) {
                std::vector<std::string> names;
                for (Kind k : {Kind::Base, Kind::Protein, Kind::Topping})
                    for (const std::string &n : m.names_of(k)) names.push_back(n);
                for (const std::string &n : m.sauces) names.push_back(n);
                for (const std::string &n : names) {
                    const std::vector<std::string> spellings = production_names(m, n);
                    if (!takt.best(spellings, layout.robots, 1))
                        unmatched.push_back(std::format("{} / {} [{}]", m.brand, n, join(spellings, " | ")));
                }
            }
            for (const std::string &u : unmatched) std::printf("  unmatched %s\n", u.c_str());
            std::vector<std::string> unused;
            for (const DispenseTime &d : takt.dispense()) {
                bool used = d.ingredient == "Bowl" || d.ingredient == "Lid" || d.ingredient == "Bowl mover"
                            || d.ingredient == "Alignment check";
                for (const Menu &m : current.menus)
                    for (const MenuName &mn : m.names)
                        if (iequals(mn.raw, d.ingredient)) used = true;
                if (!used) append_unique(unused, d.ingredient);
            }
            for (const std::string &u : unused) std::printf("  unused %s\n", u.c_str());

            // K119's conveyor, bowl dispenser to bowl mover, from its own measured legs.
            const BowlTime empty = ideal_bowl_time({}, {}, {}, {}, takt, layout, PortionerSettings{});
            std::printf("  note K119 conveyor 1 -> 21: %.1f s over %zu legs, %d positions default\n",
                        empty.transit_s, empty.legs.size(), empty.positions_default);
            expect_true("K119's conveyor is measured end to end", empty.positions_default == 0);
            expect_true("and takes a plausible time", empty.transit_s > 20 && empty.transit_s < 90);
            for (const Menu &m : current.menus) {
                const BrandAudit a = audit_brand(m, curves, ls);
                for (const RecipeAudit &r : a.rows) {
                    if (!r.complete_bowl || r.volume.sim.items.empty()) continue;
                    std::vector<std::vector<std::string>> sp;
                    for (const BowlItem &it : r.volume.sim.items) sp.push_back(production_names(m, it.name));
                    const BowlTime t = ideal_bowl_time(r.volume.sim.items, {}, sp, {}, takt, layout, PortionerSettings{});
                    std::printf("  note %s / %s: %.0f s (%.0f stations, %.0f conveyor)\n", m.brand.c_str(),
                                r.recipe.c_str(), t.total_s, t.station_s, t.transit_s);
                    break;
                }
            }
        }

        // What lab37's compiled curves are generated from: every active brand found, and
        // a usable curve or a cup for everything the menus dispense.
        const VolumeFillExport ex = export_volume_fill(current.menus, curves, SimSettings{}, VolumeFillSettings{}, active);
        expect_eq("the export finds every active brand", join(ex.missing, ", "), "");
        expect_eq("and leaves none out", join(ex.skipped, ", "), "");
        std::vector<std::string> unusable;
        for (const VolumeFillRow &row : ex.rows)
            if (row.kind != "Sauce" && !(row.ml_at_1_g > 0 && row.volume_exponent > 0)) unusable.push_back(row.ingredient_name);
        expect_eq("every dispensed ingredient has a usable curve", join(unusable, ", "), "");
        for (const std::string &c : ex.conflicts) std::printf("  note %s\n", c.c_str());
    }

    std::printf("\nVolume Fill API: JSON in, dispense targets out\n");
    {
        // The overfull bowl above (500 g base, 150 g protein, 200 g topping, 1 oz per 25 g),
        // sent as JSON: the API must give the same targets as volume_fill() itself.
        PlanContext ctx;
        ctx.defaults.bowl_sizes = compiled_bowl_sizes();
        ctx.defaults.bowl_size = "Bowl32Oz";
        ctx.defaults.settings.geometry.enabled = false;
        ctx.defaults.volume_fill = VolumeFillSettings{};
        const double rate = CurveSet::kMlPerFlOz / 25.0;   // 1 oz per 25 g, in ml per g
        const std::string bowl = std::format(
            R"({{"sauce_cups": 0, "fit_share": 1, "min_share": 0.7, "ingredients": [
                {{"name": "Rice", "kind": "base", "grams": 500, "step_g": 5, "max_g": 600, "ml_at_1_g": {0}}},
                {{"name": "Beef", "kind": "protein", "grams": 150, "step_g": 0.5, "max_g": 160, "ml_at_1_g": {0}}},
                {{"name": "Slaw", "kind": "Toppings", "grams": 200, "step_g": 5, "max_g": 250, "ml_at_1_g": {0}}},
                {{"name": "Crema", "kind": "sauce"}}]}})",
            rate);
        const PlanReply one = plan_volume_fill_json(bowl, ctx);
        expect_true("a bowl is planned", one.ok);
        expect_true("stepped down, as volume_fill() does",
                    one.body.find(R"("status": "SteppedDown")") != std::string::npos);
        expect_true("the base comes down to 475 g", one.body.find(R"("target_g": 475.0)") != std::string::npos);
        expect_true("the protein keeps its 150 g", one.body.find(R"("target_g": 150.0)") != std::string::npos);
        expect_true("sauce_cups overrides the sauces listed",
                    one.body.find(R"("sauce_cups": 0)") != std::string::npos);
        expect_true("an unknown ingredient is warned about",
                    one.body.find("is not on any loaded menu") != std::string::npos);
        const PlanReply two = plan_volume_fill_json("[" + bowl + "," + bowl + "]", ctx);
        expect_true("an array of bowls is answered as an array", two.ok && two.body.front() == '[');

        auto refused = [&](const char *what, const std::string &request, const char *why) {
            const PlanReply r = plan_volume_fill_json(request, ctx);
            expect_true(what, !r.ok && r.body.find(why) != std::string::npos);
        };
        refused("bad JSON is refused", "{", "not valid JSON");
        refused("a bowl needs ingredients", "{}", "ingredients must be a non-empty array");
        refused("an unknown bowl size is refused",
                R"({"bowl_size": "Bowl40Oz", "ingredients": [{"name": "a", "grams": 1}]})", "Bowl32Oz, Bowl44Oz");
        refused("grams are required", R"({"ingredients": [{"name": "a"}]})", "grams is required");
        refused("a share out of range is refused",
                R"({"min_share": 2, "ingredients": [{"name": "a", "grams": 1}]})", "min_share is 2");
        refused("a kind must be one lab37 knows",
                R"({"ingredients": [{"name": "a", "grams": 1, "kind": "dessert"}]})", "is not base");
        refused("the error says which bowl", "[" + bowl + R"(, {"ingredients": []}])", "bowl 1:");
    }

    std::printf("\n%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
