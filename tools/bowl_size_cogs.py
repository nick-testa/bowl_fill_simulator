#!/usr/bin/env python3
"""Run bowl compositions through Crystal Bowl (Volume Fill) under several bowl size / fill scenarios."""
import argparse, csv, json, os, subprocess, sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
SIMULATOR = REPO / "build" / "bowl-fill-simulator"
BRAND = "The Hungry Cowgirl"
# scenario label -> (Crystal Bowl bowl_size, fit_share). Add a line here to simulate another scenario.
SCENARIOS = {
    "32oz_85": ("Bowl32Oz", 0.85),
    "44oz_85": ("Bowl44Oz", 0.85),
    "44oz_75": ("Bowl44Oz", 0.75),
}

# column_key -> ingredient name as the robot spells it. Must match Step 3 in Hex.
INGREDIENTS = {
    "mexican_rice":   "Mexican Rice [Retherm]",
    "jasmine_rice":   "White Jasmine Rice retherm v11",
    "romaine":        "Romaine Chop",
    "chicken":        "Guajillo  Cumin Chicken cooked",
    "suadero":        "Suadero Beef [Cooked]",
    "corn_salad":     "Corn Salad Make 11",
    "pico":           "Pico de Gallo",
    "cheese":         "CHEESE CHEDDAR MONTEREY JACK BLEND SHREDDED",
    "salsa_roja":     "Cantina Salsa Roja portioned",
    "cilantro_crema": "Cilantro Crema Portion",
    "sour_cream":     "Sour Cream portion",
    "guacachile":     "Guacachile Salsa [portion]",
}
RICE_KEYS = {"mexican_rice", "jasmine_rice"}   # these get the --rice-max-g override


def read_compositions(path):
    """Read compositions.csv into a list of {comp_id, bowls, grams: {column_key: g}}."""
    with open(path, newline="") as f:
        rows = list(csv.DictReader(f))
    unknown = [c for c in rows[0] if c.endswith("_g") and c[:-2] not in INGREDIENTS]
    if unknown:
        sys.exit(f"compositions.csv has columns this script doesn't know: {unknown}. "
                 "Add them to INGREDIENTS (and to Step 3 in Hex).")
    compositions = []
    for row in rows:
        grams = {key: float(row[f"{key}_g"]) for key in INGREDIENTS if float(row.get(f"{key}_g") or 0) > 0}
        compositions.append({"comp_id": int(row["comp_id"]), "bowls": int(row["bowls"]), "grams": grams})
    return compositions


def build_request(composition, bowl_size, fit_share, rice_max_g):
    """One Crystal Bowl request: the bowl's ingredients at their Melwood target grams."""
    ingredients = []
    for key, grams in composition["grams"].items():
        ingredient = {"name": INGREDIENTS[key], "grams": grams}
        if key in RICE_KEYS:
            ingredient["max_g"] = rice_max_g
        ingredients.append(ingredient)
    return {"brand": BRAND, "bowl_size": bowl_size, "fit_share": fit_share, "ingredients": ingredients}


def run_simulator(requests):
    """Send a JSON array of requests to `bowl-fill-simulator --plan -`; return its array of replies."""
    env = dict(os.environ, QT_QPA_PLATFORM="offscreen")   # no window needed
    done = subprocess.run([str(SIMULATOR), "--plan", "-"], input=json.dumps(requests),
                          capture_output=True, text=True, env=env, check=True)
    replies = json.loads(done.stdout)
    return replies if isinstance(replies, list) else [replies]


def simulator_version():
    """Git commit of the simulator, and whether tracked files had uncommitted changes."""
    def git(*args):
        return subprocess.run(["git", "-C", str(REPO), *args], capture_output=True, text=True).stdout.strip()
    return {"commit": git("rev-parse", "HEAD"), "uncommitted_changes": bool(git("status", "--porcelain", "--untracked-files=no"))}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("compositions_csv")
    parser.add_argument("results_csv")
    parser.add_argument("--rice-max-g", type=float, default=425)
    args = parser.parse_args()

    compositions = read_compositions(args.compositions_csv)
    out_columns = ["comp_id", "bowls", "scenario", "cb_status"] + [f"{k}_g" for k in INGREDIENTS]
    out_rows = []

    for scenario, (bowl_size, fit_share) in SCENARIOS.items():
        requests = [build_request(c, bowl_size, fit_share, args.rice_max_g) for c in compositions]
        replies = run_simulator(requests)
        for composition, reply in zip(compositions, replies):
            if "error" in reply:
                sys.exit(f"comp_id {composition['comp_id']} in {scenario}: {reply['error']}")
            # Crystal Bowl returns dispensed ingredients with target_g (5 g steps).
            # Sauces are cups: not changed, so they keep their input grams.
            planned = {i["name"]: i["target_g"] for i in reply["ingredients"]}
            row = {"comp_id": composition["comp_id"], "bowls": composition["bowls"],
                   "scenario": scenario, "cb_status": reply["status"]}
            for key, name in INGREDIENTS.items():
                row[f"{key}_g"] = planned.get(name, composition["grams"].get(key, 0))
            out_rows.append(row)

    with open(args.results_csv, "w", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=out_columns)
        writer.writeheader()
        writer.writerows(out_rows)

    info = {"simulator": simulator_version(), "brand": BRAND, "scenarios": SCENARIOS,
            "rice_max_g": args.rice_max_g, "compositions": len(compositions),
            "bowls": sum(c["bowls"] for c in compositions)}
    Path(args.results_csv).with_name("run_info.json").write_text(json.dumps(info, indent=2))
    print(f"Wrote {len(out_rows)} rows to {args.results_csv}")
    print(json.dumps(info, indent=2))


if __name__ == "__main__":
    main()
