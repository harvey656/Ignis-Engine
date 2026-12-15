#include "sky/celestial.h"

#include <cmath>

namespace ignis::sky {
namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kRad = kPi / 180.0;
double wrap360(double a) {
  a = std::fmod(a, 360.0);
  return a < 0 ? a + 360.0 : a;
}

// Greenwich mean sidereal time (degrees) for a Julian day (UT).
double gmst_deg(double jd) {
  const double T = (jd - 2451545.0) / 36525.0;
  return wrap360(280.46061837 + 360.98564736629 * (jd - 2451545.0) + 0.000387933 * T * T - T * T * T / 38710000.0);
}

double obliquity_deg(double T, double omega_deg) {
  const double e0 = 23.0 + (26.0 + (21.448 - T * (46.815 + T * (0.00059 - T * 0.001813))) / 60.0) / 60.0;
  return e0 + 0.00256 * std::cos(omega_deg * kRad);
}

void ecliptic_to_equatorial(double lambda_deg, double beta_deg, double eps_deg, double* ra_deg, double* dec_deg) {
  const double l = lambda_deg * kRad, b = beta_deg * kRad, e = eps_deg * kRad;
  *ra_deg = wrap360(std::atan2(std::sin(l) * std::cos(e) - std::tan(b) * std::sin(e), std::cos(l)) / kRad);
  *dec_deg = std::asin(std::sin(b) * std::cos(e) + std::cos(b) * std::sin(e) * std::sin(l)) / kRad;
}

void horizontal_to_world(double elev_deg, double az_deg, float north_deg, float out[3]) {
  const double e = elev_deg * kRad, a = (az_deg + north_deg) * kRad;
  // north = -Z, east = +X before the world turn
  out[0] = float(std::sin(a) * std::cos(e));
  out[1] = float(std::sin(e));
  out[2] = float(-std::cos(a) * std::cos(e));
}

// The sun's apparent ecliptic longitude (degrees) and the obliquity for a Julian day.
void sun_ecliptic(double jd, double* lambda, double* eps) {
  const double T = (jd - 2451545.0) / 36525.0;
  const double L0 = wrap360(280.46646 + T * (36000.76983 + T * 0.0003032));
  const double M = 357.52911 + T * (35999.05029 - 0.0001537 * T);
  const double C = std::sin(M * kRad) * (1.914602 - T * (0.004817 + 0.000014 * T)) + std::sin(2 * M * kRad) * (0.019993 - 0.000101 * T) +
                   std::sin(3 * M * kRad) * 0.000289;
  const double omega = 125.04 - 1934.136 * T;
  *lambda = L0 + C - 0.00569 - 0.00478 * std::sin(omega * kRad);
  *eps = obliquity_deg(T, omega);
}

// The moon's geocentric ecliptic longitude and latitude (degrees): the largest terms of Meeus ch. 47.
void moon_ecliptic(double jd, double* lambda, double* beta) {
  const double d = jd - 2451545.0;
  const double L = 218.3164477 + 13.17639648 * d;   // mean longitude
  const double D = 297.8501921 + 12.19074912 * d;   // mean elongation
  const double Ms = 357.5291092 + 0.98560028 * d;   // sun's mean anomaly
  const double M = 134.9633964 + 13.06499295 * d;   // moon's mean anomaly
  const double F = 93.2720950 + 13.22935024 * d;    // argument of latitude
  auto s = [](double deg) { return std::sin(deg * kRad); };
  *lambda = wrap360(L + 6.288774 * s(M) + 1.274027 * s(2 * D - M) + 0.658314 * s(2 * D) + 0.213618 * s(2 * M) - 0.185116 * s(Ms) -
                    0.114332 * s(2 * F) + 0.058793 * s(2 * D - 2 * M) + 0.057066 * s(2 * D - Ms - M) + 0.053322 * s(2 * D + M) +
                    0.045758 * s(2 * D - Ms) - 0.040923 * s(Ms - M) - 0.034720 * s(D) - 0.030383 * s(Ms + M));
  *beta = 5.128122 * s(F) + 0.280602 * s(M + F) + 0.277693 * s(M - F) + 0.173237 * s(2 * D - F) + 0.055413 * s(2 * D - M + F) +
          0.046271 * s(2 * D - M - F) + 0.032573 * s(2 * D + F);
}
}  // namespace

double julian_day(const CivilTime& t) {
  // Fliegel / Meeus for the Gregorian calendar at 0h UT, then the fraction of the day.
  int64_t y = t.year, m = int64_t(t.month < 1 ? 1 : t.month > 12 ? 12 : t.month);
  if (m <= 2) { y -= 1; m += 12; }
  const int64_t A = y / 100 - (y < 0 && y % 100 ? 1 : 0);
  const int64_t B = 2 - A + A / 4;
  const double jd0 = std::floor(365.25 * double(y + 4716)) + std::floor(30.6001 * double(m + 1)) + double(t.day < 1 ? 1 : t.day) + double(B) - 1524.5;
  return jd0 + (t.hours - double(t.utc_offset)) / 24.0;
}

CivilTime civil_from_julian(double jd, float utc_offset) {
  const double local = jd + double(utc_offset) / 24.0 + 0.5;
  const double Z = std::floor(local), F = local - Z;
  double A = Z;
  if (Z >= 2299161.0) {
    const double alpha = std::floor((Z - 1867216.25) / 36524.25);
    A = Z + 1 + alpha - std::floor(alpha / 4);
  }
  const double B = A + 1524, C = std::floor((B - 122.1) / 365.25), D = std::floor(365.25 * C), E = std::floor((B - D) / 30.6001);
  CivilTime t;
  t.day = uint32_t(B - D - std::floor(30.6001 * E));
  t.month = uint32_t(E < 14 ? E - 1 : E - 13);
  t.year = int32_t(t.month > 2 ? C - 4716 : C - 4715);
  t.hours = F * 24.0;
  t.utc_offset = utc_offset;
  return t;
}

void equatorial_to_world(double ra_deg, double dec_deg, double jd, const Place& p, float out[3], float* elevation, float* azimuth) {
  const double H = (gmst_deg(jd) + p.longitude - ra_deg) * kRad;   // local hour angle
  const double phi = p.latitude * kRad, dec = dec_deg * kRad;
  const double sin_alt = std::sin(phi) * std::sin(dec) + std::cos(phi) * std::cos(dec) * std::cos(H);
  const double alt = std::asin(sin_alt < -1 ? -1 : sin_alt > 1 ? 1 : sin_alt);
  const double az = wrap360(std::atan2(-std::sin(H) * std::cos(dec), std::sin(dec) * std::cos(phi) - std::cos(dec) * std::cos(H) * std::sin(phi)) / kRad);
  horizontal_to_world(alt / kRad, az, p.north_deg, out);
  if (elevation) *elevation = float(alt / kRad);
  if (azimuth) *azimuth = float(az);
}

Celestial compute_celestial(const CivilTime& t, const Place& p) {
  Celestial c;
  const double jd = julian_day(t);
  c.julian_day = jd;
  double sun_lambda = 0, eps = 23.44;
  sun_ecliptic(jd, &sun_lambda, &eps);
  double ra = 0, dec = 0;
  ecliptic_to_equatorial(sun_lambda, 0.0, eps, &ra, &dec);
  equatorial_to_world(ra, dec, jd, p, c.sun_dir, &c.sun_elevation, &c.sun_azimuth);

  double ml = 0, mb = 0;
  moon_ecliptic(jd, &ml, &mb);
  ecliptic_to_equatorial(ml, mb, eps, &ra, &dec);
  equatorial_to_world(ra, dec, jd, p, c.moon_dir, &c.moon_elevation, &c.moon_azimuth);
  // elongation from the sun; the phase angle is close to 180 - elongation for the moon
  const double elong = std::acos(std::cos(mb * kRad) * std::cos((ml - sun_lambda) * kRad));
  c.moon_illuminated = float((1.0 - std::cos(elong)) * 0.5);
  c.moon_phase = float(wrap360(ml - sun_lambda) / 360.0);

  // stars: the images of the equatorial axes
  float x[3], y[3], z[3];
  equatorial_to_world(0.0, 0.0, jd, p, x);
  equatorial_to_world(90.0, 0.0, jd, p, y);
  equatorial_to_world(0.0, 90.0, jd, p, z);
  for (int i = 0; i < 3; ++i) { c.star_rotation[i] = x[i]; c.star_rotation[3 + i] = y[i]; c.star_rotation[6 + i] = z[i]; }
  return c;
}

}  // namespace ignis::sky
