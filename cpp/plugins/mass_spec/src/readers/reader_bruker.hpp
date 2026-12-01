#ifndef STREAMFIND_MASS_SPEC_READER_BRUKER_HPP
#define STREAMFIND_MASS_SPEC_READER_BRUKER_HPP

#include "readers/reader.hpp"

#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace mass_spec::reader::bruker
{
enum class Family
{
  Baf,
  Tsf,
  Unknown
};

struct TsfFrame
{
  std::int64_t id = 0;
  double retention_time = 0.0;
  std::string polarity;
  std::int32_t scan_mode = 0;
  std::int32_t msms_type = 0;
  std::int64_t tims_id = 0;
  double max_intensity = 0.0;
  double summed_intensities = 0.0;
  std::int32_t num_peaks = 0;
  std::int32_t mz_calibration = 0;
  double t1 = 0.0;
  double t2 = 0.0;
  std::int32_t property_group = 0;
};

struct TsfMsMsInfo
{
  std::int64_t frame = 0;
  std::int64_t parent = 0;
  double trigger_mass = 0.0;
  double isolation_width = 0.0;
  std::int32_t precursor_charge = MASS_SPEC_MISSING_PRECURSOR_CHARGE;
  double collision_energy = 0.0;
};

struct TsfLineSpectrum
{
  std::vector<double> tof;
  std::vector<double> intensity;
};

struct TsfCalibration
{
  std::int32_t id = 0;
  std::int32_t state_id = 0;
  std::int32_t model_type = 0;
  double digitizer_timebase = 0.0;
  double digitizer_delay = 0.0;
  double t1 = 0.0;
  double t2 = 0.0;
  double dc1 = 0.0;
  double dc2 = 0.0;
  double c0 = 0.0;
  double c1 = 0.0;
  double c2 = 0.0;
  double c3 = 0.0;
  double c4 = 0.0;
  double mz_min = 0.0;
  double mz_max = 0.0;
  std::uint32_t tof_max = 0;
  bool otof_control = false;
  bool data_analysis_recalibration = false;
};

struct BafLineSpectrum
{
  std::vector<double> coordinate;
  std::vector<double> intensity;
  std::vector<double> width;
};

struct BafProfileSpectrum
{
  std::vector<std::uint32_t> intensity;
};

struct BafCalibration
{
  double digitizer_delay = 0.0;
  double digitizer_timebase = 0.0;
  double c0 = 0.0;
  double c1 = 0.0;
  double c2 = 0.0;
  double c3 = 0.0;
  double c4 = 0.0;
  bool valid = false;
};

struct BafCalibrantError
{
  double reference_mz = 0.0;
  double error_ppm = 0.0;
  double weight = 0.0;
};

struct BafMassCorrection
{
  bool applied = false;
  int degree = -1;
  double mz_min = 0.0;
  double mz_max = 0.0;
  double mz_center = 0.0;
  double mz_scale = 1.0;
  double coefficients[3] = {0.0, 0.0, 0.0};
  double rms_before_ppm = 0.0;
  double rms_after_ppm = 0.0;
  double loo_rms_ppm = 0.0;
  std::size_t reference_count = 0;
  std::size_t scan_count = 0;
};

struct BafSpectrumMetadata
{
  std::int64_t id = 0;
  double retention_time = 0.0;
  std::int32_t acquisition_key = 0;
  std::int64_t parent = 0;
  std::int32_t mz_lower = 0;
  std::int32_t mz_upper = 0;
  double summed_intensity = 0.0;
  double maximum_intensity = 0.0;
  std::int32_t transformator_id = 0;
  std::uint64_t profile_mz_id = 0;
  std::uint64_t profile_intensity_id = 0;
  std::uint64_t line_mz_id = 0;
  std::uint64_t line_intensity_id = 0;
  std::int32_t polarity = 0;
  std::int32_t scan_mode = 0;
  std::int32_t acquisition_mode = 0;
  std::int32_t ms_level = 0;
  double precursor_mz = std::numeric_limits<double>::quiet_NaN();
  double isolation_width = std::numeric_limits<double>::quiet_NaN();
  double activation_ce = std::numeric_limits<double>::quiet_NaN();
  std::int32_t precursor_charge = MASS_SPEC_MISSING_PRECURSOR_CHARGE;
  BafCalibration calibration;
};

struct BrukerChromatogram
{
  std::int32_t source_id = 0;
  std::string description;
  std::string instrument;
  std::string instrument_id;
  std::string channel;
  std::string signal_type;
  std::string chromatogram_type;
  std::string detector;
  std::string units;
  float wavelength_nm = 0.0f;
  std::vector<float> time;
  std::vector<float> intensity;
};

Family detect_family(const std::string &path);
std::vector<TsfFrame> read_tsf_frames(const std::string &path);
std::vector<TsfMsMsInfo> read_tsf_msms_info(const std::string &path);
TsfLineSpectrum read_tsf_line_spectrum(const std::string &path, const TsfFrame &frame);
TsfCalibration read_tsf_calibration(const std::string &path, const TsfFrame &frame);
std::vector<TsfCalibration> read_tsf_calibrations(const std::string &path, const std::vector<TsfFrame> &frames);
std::vector<double> tsf_tof_to_mz(
    const TsfCalibration &calibration,
    double frame_t1,
    double frame_t2,
    const std::vector<double> &tof);
BafCalibration parse_baf_calibration(const std::string &hex_blob);
double baf_index_to_mz(const BafCalibration &calibration, double index);
BafMassCorrection fit_baf_mass_correction(const std::vector<BafCalibrantError> &calibrants);
double apply_baf_mass_correction(const BafMassCorrection &correction, double mz);
BafLineSpectrum read_baf_line_spectrum(const std::string &path, std::uint64_t line_array_id);
BafProfileSpectrum read_baf_profile_spectrum(const std::string &path, std::uint64_t profile_array_id);
std::vector<BafSpectrumMetadata> read_baf_spectra_metadata(const std::string &path);
std::vector<BrukerChromatogram> read_chromatograms(const std::string &path);
std::unique_ptr<MASS_SPEC_READER> create_tsf_reader(const std::string &path);
std::unique_ptr<MASS_SPEC_READER> create_baf_reader(const std::string &path);
}

#endif
