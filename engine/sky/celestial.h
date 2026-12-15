// Where the sun, the moon and the stars are, for a date, a clock time and a place on Earth (Lumina's time of day).
//
// World frame: +Y up, north = -Z, east = +X (so south = +Z), turned about +Y by `north_deg` (the compass bearing of the world's
// -Z axis: 90 puts north on +X). Directions point from the observer towards the body.
//
// Accuracy: the sun is the NOAA solar position algorithm (better than 0.02 degrees over 1800..2200); the moon uses the main terms of
// Meeus' lunar theory (about 0.5 degrees, no parallax), good enough for a sky. Refraction is ignored.
#pragma once
#include <cstdint>

namespace ignis::sky {

struct CivilTime {
  int32_t year = 2026;
  uint32_t month = 6;     // 1..12
  uint32_t day = 21;      // 1..31
  double hours = 12.0;    // local clock time, 0..24 (any value works: it rolls into the neighbouring days)
  float utc_offset = 0.f; // hours ahead of UTC (the time zone)
};

struct Place {
  float latitude = 45.f;   // degrees, north positive
  float longitude = 0.f;   // degrees, east positive
  float north_deg = 0.f;   // world orientation, see above
};

struct Celestial {
  float sun_dir[3] = {0, 1, 0};
  float moon_dir[3] = {0, -1, 0};
  float sun_elevation = 0.f, sun_azimuth = 0.f;    // degrees; azimuth from north through east
  float moon_elevation = 0.f, moon_azimuth = 0.f;
  float moon_illuminated = 0.f;  // lit fraction of the disc, 0 (new) .. 1 (full)
  float moon_phase = 0.f;        // 0 = new, 0.25 = first quarter, 0.5 = full, 0.75 = last quarter
  // Equatorial (x = RA 0h, y = RA 6h, z = north celestial pole) to world: world = star_rotation * eq, column-major 3x3.
  float star_rotation[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  double julian_day = 0.0;       // of the instant (UT)
};

double julian_day(const CivilTime& t);  // the instant's Julian day (UT)
// Back from a Julian day to the local calendar date and clock time in the given zone.
CivilTime civil_from_julian(double jd, float utc_offset);
Celestial compute_celestial(const CivilTime& t, const Place& p);

// Equatorial coordinates (degrees) to a world direction for the instant / place: used by compute_celestial and the tests.
void equatorial_to_world(double ra_deg, double dec_deg, double jd, const Place& p, float out[3], float* elevation = nullptr, float* azimuth = nullptr);

}  // namespace ignis::sky
