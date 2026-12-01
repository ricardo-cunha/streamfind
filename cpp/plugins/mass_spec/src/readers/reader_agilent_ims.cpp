#include "readers/reader_agilent.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <numeric>
#include <stdexcept>
#include <utility>

namespace mass_spec::reader::agilent
{
namespace detail_ims_reader
{
std::vector<int> normalize(std::vector<int> indices, const std::size_t count)
{
  if (indices.empty())
  {
    indices.resize(count);
    std::iota(indices.begin(), indices.end(), 0);
  }
  for (const auto index : indices)
    if (index < 0 || static_cast<std::size_t>(index) >= count)
      throw std::out_of_range("Agilent IMS spectrum index is out of range: " + std::to_string(index));
  return indices;
}
}

class AgilentImsReader final : public MASS_SPEC_READER
{
public:
  explicit AgilentImsReader(const std::string &path) : MASS_SPEC_READER(path), frames_(read_ims_frame_records(path)), calibrations_(read_ims_mass_calibrations(path, frames_)), records_(read_ims_scan_records(path, frames_)), chromatograms_(read_dad_chromatograms(path)) {}
  int get_number_spectra() override { return static_cast<int>(records_.size()); }
  int get_number_chromatograms() override { return static_cast<int>(chromatograms_.size()); }
  int get_number_spectra_binary_arrays() override { return get_number_spectra() * 2; }
  std::string get_format() override { return "AgilentMassHunterD"; }
  std::string get_type() override { return "MS"; }
  std::string get_time_stamp() override { return read_acquisition_timestamp(file_); }
  std::vector<int> get_polarity() override { std::vector<int> result; result.reserve(records_.size()); for (const auto &record : records_) result.push_back(record.polarity); return result; }
  std::vector<int> get_mode() override { return std::vector<int>(records_.size(), 0); }
  std::vector<int> get_level() override { std::vector<int> result; result.reserve(records_.size()); for (const auto &record : records_) result.push_back(record.ms_level); return result; }
  std::vector<int> get_configuration() override { return std::vector<int>(records_.size(), 0); }
  float get_min_mz() override { float result = std::numeric_limits<float>::infinity(); for (const auto &calibration : calibrations_) result = std::min(result, calibration.axis_low_mz); return std::isfinite(result) ? result : std::numeric_limits<float>::quiet_NaN(); }
  float get_max_mz() override { float result = -std::numeric_limits<float>::infinity(); for (const auto &calibration : calibrations_) result = std::max(result, calibration.axis_high_mz); return std::isfinite(result) ? result : std::numeric_limits<float>::quiet_NaN(); }
  float get_start_rt() override { return records_.empty() ? 0.0f : static_cast<float>(records_.front().scan_time_minutes * 60.0); }
  float get_end_rt() override { return records_.empty() ? 0.0f : static_cast<float>(records_.back().scan_time_minutes * 60.0); }
  bool has_ion_mobility() override { return true; }
  MASS_SPEC_SUMMARY get_summary() override
  {
    MASS_SPEC_SUMMARY summary{};
    const std::filesystem::path source(file_);
    summary.file_name = source.filename().string();
    summary.file_path = file_;
    summary.file_dir = source.parent_path().string();
    summary.file_extension = source.extension().string();
    summary.number_spectra = get_number_spectra();
    summary.number_chromatograms = get_number_chromatograms();
    summary.number_spectra_binary_arrays = get_number_spectra_binary_arrays();
    summary.format = get_format();
    summary.time_stamp = get_time_stamp();
    summary.polarity = get_polarity();
    summary.mode = get_mode();
    summary.level = get_level();
    summary.configuration = get_configuration();
    summary.type = get_type();
    summary.min_mz = get_min_mz();
    summary.max_mz = get_max_mz();
    summary.start_rt = get_start_rt();
    summary.end_rt = get_end_rt();
    summary.has_ion_mobility = has_ion_mobility();
    return summary;
  }
  std::vector<int> get_spectra_index(std::vector<int> indices = {}) override { return detail_ims_reader::normalize(std::move(indices), records_.size()); }
  std::vector<int> get_spectra_scan_number(std::vector<int> indices = {}) override { const auto selected = detail_ims_reader::normalize(std::move(indices), records_.size()); std::vector<int> result; for (const auto index : selected) result.push_back(static_cast<int>(records_[index].scan_id)); return result; }
  std::vector<int> get_spectra_array_length(std::vector<int> indices = {}) override { const auto selected = detail_ims_reader::normalize(std::move(indices), records_.size()); std::vector<int> result; for (const auto index : selected) result.push_back(static_cast<int>(records_[index].profile_point_count)); return result; }
  std::vector<int> get_spectra_level(std::vector<int> indices = {}) override { const auto selected = detail_ims_reader::normalize(std::move(indices), records_.size()); std::vector<int> result; result.reserve(selected.size()); for (const auto index : selected) result.push_back(records_[index].ms_level); return result; }
  std::vector<int> get_spectra_configuration(std::vector<int> indices = {}) override { return std::vector<int>(detail_ims_reader::normalize(std::move(indices), records_.size()).size(), 0); }
  std::vector<int> get_spectra_mode(std::vector<int> indices = {}) override { return std::vector<int>(detail_ims_reader::normalize(std::move(indices), records_.size()).size(), 0); }
  std::vector<int> get_spectra_polarity(std::vector<int> indices = {}) override { const auto selected = detail_ims_reader::normalize(std::move(indices), records_.size()); std::vector<int> result; result.reserve(selected.size()); for (const auto index : selected) result.push_back(records_[index].polarity); return result; }
  std::vector<float> get_spectra_lowmz(std::vector<int> indices = {}) override { const auto selected = detail_ims_reader::normalize(std::move(indices), records_.size()); std::vector<float> result; result.reserve(selected.size()); for (const auto index : selected) result.push_back(calibrations_.at(records_[index].calibration_index).axis_low_mz); return result; }
  std::vector<float> get_spectra_highmz(std::vector<int> indices = {}) override { const auto selected = detail_ims_reader::normalize(std::move(indices), records_.size()); std::vector<float> result; result.reserve(selected.size()); for (const auto index : selected) result.push_back(calibrations_.at(records_[index].calibration_index).axis_high_mz); return result; }
  std::vector<float> get_spectra_bpmz(std::vector<int> indices = {}) override { const auto selected = detail_ims_reader::normalize(std::move(indices), records_.size()); std::vector<float> result; for (const auto index : selected) result.push_back(static_cast<float>(records_[index].base_peak_mz)); return result; }
  std::vector<float> get_spectra_bpint(std::vector<int> indices = {}) override { const auto selected = detail_ims_reader::normalize(std::move(indices), records_.size()); std::vector<float> result; for (const auto index : selected) result.push_back(static_cast<float>(records_[index].base_peak_abundance)); return result; }
  std::vector<float> get_spectra_tic(std::vector<int> indices = {}) override { const auto selected = detail_ims_reader::normalize(std::move(indices), records_.size()); std::vector<float> result; for (const auto index : selected) result.push_back(static_cast<float>(records_[index].tic)); return result; }
  std::vector<float> get_spectra_rt(std::vector<int> indices = {}) override { const auto selected = detail_ims_reader::normalize(std::move(indices), records_.size()); std::vector<float> result; for (const auto index : selected) result.push_back(static_cast<float>(records_[index].scan_time_minutes * 60.0)); return result; }
  std::vector<float> get_spectra_mobility(std::vector<int> indices = {}) override { const auto selected = detail_ims_reader::normalize(std::move(indices), records_.size()); std::vector<float> result; for (const auto index : selected) result.push_back(static_cast<float>(records_[index].mobility)); return result; }
  std::vector<int> get_spectra_precursor_scan(std::vector<int> indices = {}) override { return std::vector<int>(detail_ims_reader::normalize(std::move(indices), records_.size()).size(), MASS_SPEC_MISSING_SCAN_NUMBER); }
  std::vector<float> get_spectra_precursor_mz(std::vector<int> indices = {}) override { const auto selected = detail_ims_reader::normalize(std::move(indices), records_.size()); std::vector<float> result; result.reserve(selected.size()); for (const auto index : selected) result.push_back(static_cast<float>(records_[index].precursor_mz)); return result; }
  std::vector<float> get_spectra_precursor_window_mz(std::vector<int> indices = {}) override { const auto selected = detail_ims_reader::normalize(std::move(indices), records_.size()); std::vector<float> result; result.reserve(selected.size()); for (const auto index : selected) result.push_back(static_cast<float>(records_[index].window_mz)); return result; }
  std::vector<float> get_spectra_precursor_window_mzlow(std::vector<int> indices = {}) override { const auto selected = detail_ims_reader::normalize(std::move(indices), records_.size()); std::vector<float> result; result.reserve(selected.size()); for (const auto index : selected) result.push_back(static_cast<float>(records_[index].window_mzlow)); return result; }
  std::vector<float> get_spectra_precursor_window_mzhigh(std::vector<int> indices = {}) override { const auto selected = detail_ims_reader::normalize(std::move(indices), records_.size()); std::vector<float> result; result.reserve(selected.size()); for (const auto index : selected) result.push_back(static_cast<float>(records_[index].window_mzhigh)); return result; }
  std::vector<float> get_spectra_collision_energy(std::vector<int> indices = {}) override { const auto selected = detail_ims_reader::normalize(std::move(indices), records_.size()); std::vector<float> result; result.reserve(selected.size()); for (const auto index : selected) result.push_back(static_cast<float>(records_[index].collision_energy)); return result; }
  MASS_SPEC_SPECTRA_HEADERS get_spectra_headers(std::vector<int> indices = {}, bool = false) override
  {
    const auto selected = detail_ims_reader::normalize(std::move(indices), records_.size()); MASS_SPEC_SPECTRA_HEADERS result; result.resize_all(selected.size());
    for (std::size_t output = 0; output < selected.size(); ++output) { const auto &record = records_[selected[output]]; const auto &calibration = calibrations_.at(record.calibration_index); result.index[output] = static_cast<int>(selected[output]); result.scan[output] = static_cast<int>(record.scan_id); result.array_length[output] = static_cast<int>(record.profile_point_count); result.level[output] = record.ms_level; result.polarity[output] = record.polarity; result.lowmz[output] = calibration.axis_low_mz; result.highmz[output] = calibration.axis_high_mz; result.rt[output] = static_cast<float>(record.scan_time_minutes * 60.0); result.mobility[output] = static_cast<float>(record.mobility); result.tic[output] = static_cast<float>(record.tic); result.bpint[output] = static_cast<float>(record.base_peak_abundance); result.bpmz[output] = static_cast<float>(record.base_peak_mz); result.precursor_mz[output] = static_cast<float>(record.precursor_mz); result.precursor_intensity[output] = static_cast<float>(record.precursor_intensity); result.window_mz[output] = static_cast<float>(record.window_mz); result.window_mzlow[output] = static_cast<float>(record.window_mzlow); result.window_mzhigh[output] = static_cast<float>(record.window_mzhigh); result.activation_ce[output] = static_cast<float>(record.collision_energy); }
    return result;
  }
  MASS_SPEC_CHROMATOGRAMS_HEADERS get_chromatograms_headers(std::vector<int> indices = {}) override
  {
    if (indices.empty()) { indices.resize(chromatograms_.size()); std::iota(indices.begin(), indices.end(), 0); }
    MASS_SPEC_CHROMATOGRAMS_HEADERS out; out.resize_all(indices.size());
    for (std::size_t output = 0; output < indices.size(); ++output) { const auto &chromatogram = chromatograms_.at(static_cast<std::size_t>(indices[output])); out.index[output] = indices[output]; out.chromatogram_id[output] = chromatogram.id; out.array_length[output] = static_cast<int>(chromatogram.time.size()); out.signal_type[output] = chromatogram.signal_type; out.chromatogram_type[output] = chromatogram.chromatogram_type; out.detector[output] = chromatogram.detector; out.channel[output] = chromatogram.channel; out.units[output] = chromatogram.units; out.wavelength_nm[output] = chromatogram.wavelength_nm; out.interval_ms[output] = chromatogram.interval_ms; if (!chromatogram.time.empty()) { out.start_time[output] = chromatogram.time.front(); out.end_time[output] = chromatogram.time.back(); } }
    return out;
  }
  std::vector<std::vector<std::vector<float>>> get_spectra(std::vector<int> indices = {}) override { std::vector<std::vector<std::vector<float>>> result; for (const auto index : detail_ims_reader::normalize(std::move(indices), records_.size())) result.push_back(get_spectrum(static_cast<int>(index)).binary_data); return result; }
  std::vector<std::vector<std::vector<float>>> get_chromatograms(std::vector<int> indices = {}) override { if (indices.empty()) { indices.resize(chromatograms_.size()); std::iota(indices.begin(), indices.end(), 0); } std::vector<std::vector<std::vector<float>>> result; for (const auto index : indices) { const auto &chromatogram = chromatograms_.at(static_cast<std::size_t>(index)); result.push_back({chromatogram.time, chromatogram.intensity}); } return result; }
  std::vector<std::vector<std::string>> get_software() override { return {}; }
  std::vector<std::vector<std::string>> get_hardware() override { return {}; }
  MASS_SPEC_SPECTRUM get_spectrum(const int &index) override
  {
    trace_spectrum_decode(index);
    if (index < 0 || static_cast<std::size_t>(index) >= records_.size()) return {};
    const auto &record = records_[static_cast<std::size_t>(index)]; const auto profile = read_ims_profile_spectrum(file_, record, calibrations_.at(record.calibration_index)); MASS_SPEC_SPECTRUM result{}; result.index = index; result.scan = static_cast<int>(record.scan_id); result.array_length = static_cast<int>(profile.mz.size()); result.level = record.ms_level; result.polarity = record.polarity; result.rt = static_cast<float>(record.scan_time_minutes * 60.0); result.mobility = static_cast<float>(record.mobility); result.precursor_mz = static_cast<float>(record.precursor_mz); result.precursor_intensity = static_cast<float>(record.precursor_intensity); result.window_mz = static_cast<float>(record.window_mz); result.window_mzlow = static_cast<float>(record.window_mzlow); result.window_mzhigh = static_cast<float>(record.window_mzhigh); result.activation_ce = static_cast<float>(record.collision_energy); result.binary_arrays_count = 2; result.binary_names = {"m/z", "intensity"}; result.binary_data = {profile.mz, profile.intensity}; result.lowmz = profile.mz.empty() ? std::numeric_limits<float>::quiet_NaN() : profile.mz.front(); result.highmz = profile.mz.empty() ? std::numeric_limits<float>::quiet_NaN() : profile.mz.back(); result.tic = std::accumulate(profile.intensity.begin(), profile.intensity.end(), 0.0f); auto peak = std::max_element(profile.intensity.begin(), profile.intensity.end()); if (peak != profile.intensity.end()) { result.bpint = *peak; result.bpmz = profile.mz[static_cast<std::size_t>(std::distance(profile.intensity.begin(), peak))]; } return result;
  }
private:
  std::vector<ImsFrameRecord> frames_;
  std::vector<ImsMassCalibration> calibrations_;
  std::vector<ImsScanRecord> records_;
  std::vector<Chromatogram> chromatograms_;
};

std::unique_ptr<MASS_SPEC_READER> create_ims_reader(const std::string &path)
{
  return std::make_unique<AgilentImsReader>(path);
}
}
