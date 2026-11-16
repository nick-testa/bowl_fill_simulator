#pragma once

#include "core/simulator.hh"
#include "ui/qt_text.hh"

#include <QSettings>
#include <QString>

///
/// Where the window keeps each bowl size's measurements: bowls/<BowlSize>/<field>, the field
/// named as in the Catalog's volume_settings/bowls entry. The 32 oz bowl falls back to the
/// bowl/… and lid/… keys saved before there was more than one size.
///
namespace bowlfill::bowl_prefs {

inline const char *kSelectedKey = "bowl/size";

inline QString key(const BowlSize &size, const char *field)
{
    return QString("bowls/%1/%2").arg(qs(size.name), field);
}

/// The key an older build saved this value under, or empty.
inline QString legacy_key(const BowlSize &size, const char *field)
{
    if (size.name != compiled_bowl_sizes().front().name) return {};
    const QString f = field;
    if (f == "depth_mm") return "bowl/depth_mm";
    if (f == "rim_diameter_mm") return "bowl/top_diameter_mm";
    if (f == "floor_diameter_mm") return "bowl/bottom_diameter_mm";
    if (f == "lid_rise_mm") return "lid/headroom_mm";
    if (f == "lid_plateau_diameter_mm") return "lid/plateau_diameter_mm";
    return {};
}

/// The saved value, else the older build's, else the compiled default.
inline double value(const QSettings &prefs, const BowlSize &size, const char *field, double def)
{
    const QString legacy = legacy_key(size, field);
    const QVariant fallback = legacy.isEmpty() ? QVariant(def) : prefs.value(legacy, def);
    return prefs.value(key(size, field), fallback).toDouble();
}

/// `compiled` with whatever the window saved for it.
inline BowlSize saved(const BowlSize &compiled)
{
    const QSettings prefs;
    BowlSize s = compiled;
    s.capacity_oz = value(prefs, s, "capacity_oz", s.capacity_oz);
    s.depth_mm = value(prefs, s, "depth_mm", s.depth_mm);
    s.rim_diameter_mm = value(prefs, s, "rim_diameter_mm", s.rim_diameter_mm);
    s.floor_diameter_mm = value(prefs, s, "floor_diameter_mm", s.floor_diameter_mm);
    s.lid_rise_mm = value(prefs, s, "lid_rise_mm", s.lid_rise_mm);
    s.lid_plateau_diameter_mm = value(prefs, s, "lid_plateau_diameter_mm", s.lid_plateau_diameter_mm);
    return s;
}

/// The bowl size picked in the window, by its BowlSize name.
inline QString selected_name()
{
    return QSettings().value(kSelectedKey, qs(compiled_bowl_sizes().front().name)).toString();
}

}  // namespace bowlfill::bowl_prefs
