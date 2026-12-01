#include "readers/reader_bruker.hpp"

#include <duckdb.h>

#include <filesystem>
#include <algorithm>
#include <initializer_list>
#include <fstream>
#include <limits>
#include <cstring>
#include <cmath>
#include <numeric>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <zstd.h>

namespace mass_spec::reader::bruker
{
namespace detail
{
std::string value_string(duckdb_result &result, idx_t column, idx_t row);

class SqliteScan
{
public:
  explicit SqliteScan(const std::string &database_path)
  {
    if (duckdb_open(nullptr, &database_) != DuckDBSuccess)
      throw std::runtime_error("Unable to open DuckDB for Bruker SQLite metadata.");
    if (duckdb_connect(database_, &connection_) != DuckDBSuccess)
    {
      duckdb_close(&database_);
      throw std::runtime_error("Unable to connect DuckDB for Bruker SQLite metadata.");
    }
    query("LOAD sqlite");
    database_path_ = database_path;
  }

  ~SqliteScan()
  {
    duckdb_disconnect(&connection_);
    duckdb_close(&database_);
  }

  duckdb_result query(const std::string &sql)
  {
    duckdb_result result{};
    if (duckdb_query(connection_, sql.c_str(), &result) != DuckDBSuccess)
    {
      const std::string error = duckdb_result_error(&result) ? duckdb_result_error(&result) : "unknown DuckDB error";
      duckdb_destroy_result(&result);
      throw std::runtime_error(error);
    }
    return result;
  }

  std::string scan(const std::string &table) const
  {
    std::string quoted;
    quoted.reserve(database_path_.size() + 2);
    for (const char value : database_path_)
    {
      if (value == '\'') quoted.push_back('\'');
      quoted.push_back(value);
    }
    return "sqlite_scan('" + quoted + "','" + table + "')";
  }

  void require_tables(std::initializer_list<const char *> required)
  {
    auto result = query("SELECT name FROM " + scan("sqlite_master") + " WHERE type='table'");
    std::unordered_set<std::string> available;
    for (idx_t row = 0; row < duckdb_row_count(&result); ++row)
      available.emplace(value_string(result, 0, row));
    duckdb_destroy_result(&result);

    std::string missing;
    for (const auto *table : required)
    {
      if (available.find(table) != available.end())
        continue;
      if (!missing.empty())
        missing += ", ";
      missing += table;
    }
    if (!missing.empty())
      throw std::runtime_error("Bruker SQLite database is missing required table(s): " + missing);
  }

private:
  duckdb_database database_ = nullptr;
  duckdb_connection connection_ = nullptr;
  std::string database_path_;
};

std::string value_string(duckdb_result &result, idx_t column, idx_t row)
{
  char *value = duckdb_value_varchar(&result, column, row);
  if (!value) return {};
  std::string output(value);
  duckdb_free(value);
  return output;
}

std::vector<std::uint8_t> value_blob(duckdb_result &result, const idx_t column, const idx_t row)
{
  const auto blob = duckdb_value_blob(&result, column, row);
  if (blob.size > 0 && blob.data == nullptr)
    throw std::runtime_error("Unable to read Bruker chromatogram blob.");
  std::vector<std::uint8_t> bytes(blob.size);
  if (blob.size > 0)
    std::memcpy(bytes.data(), blob.data, blob.size);
  if (blob.data != nullptr)
    duckdb_free(blob.data);
  return bytes;
}

std::string bruker_chromatogram_channel(const std::string &description)
{
  const auto prefix = description.find("DAD: ");
  if (prefix != std::string::npos)
  {
    const auto begin = prefix + 5;
    const auto end = description.find(',', begin);
    return description.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
  }
  const auto unit = description.find(" - [");
  return unit == std::string::npos ? description : description.substr(0, unit);
}

float bruker_chromatogram_wavelength(const std::string &description)
{
  const auto nm = description.find(" nm");
  if (nm == std::string::npos)
    return std::numeric_limits<float>::quiet_NaN();
  const auto comma = description.rfind(',', nm);
  if (comma == std::string::npos)
    return std::numeric_limits<float>::quiet_NaN();
  const auto begin = description.find_first_of("0123456789.", comma);
  if (begin == std::string::npos || begin >= nm)
    return std::numeric_limits<float>::quiet_NaN();
  try
  {
    return std::stof(description.substr(begin, nm - begin));
  }
  catch (const std::exception &)
  {
    return std::numeric_limits<float>::quiet_NaN();
  }
}

std::string bruker_chromatogram_units(const std::string &description)
{
  const auto begin = description.find('[');
  const auto end = begin == std::string::npos ? std::string::npos : description.find(']', begin + 1);
  if (begin != std::string::npos && end != std::string::npos && end > begin + 1)
    return description.substr(begin + 1, end - begin - 1);
  if (description.rfind("BPC", 0) == 0)
    return "counts";
  return {};
}

void classify_bruker_chromatogram(BrukerChromatogram &chromatogram)
{
  if (chromatogram.description.rfind("DAD:", 0) == 0)
  {
    chromatogram.signal_type = "UV";
    chromatogram.chromatogram_type = "UV Trace";
    chromatogram.detector = "DAD";
  }
  else if (chromatogram.description.rfind("BPC", 0) == 0)
  {
    chromatogram.signal_type = "MS";
    chromatogram.chromatogram_type = "BPC";
    chromatogram.detector = chromatogram.instrument;
  }
  else
  {
    chromatogram.signal_type = "Analog";
    chromatogram.chromatogram_type = "Analog Trace";
    chromatogram.detector = chromatogram.instrument;
  }
  chromatogram.units = bruker_chromatogram_units(chromatogram.description);
}

}

Family detect_family(const std::string &path)
{
  const std::filesystem::path root(path);
  if (!std::filesystem::is_directory(root)) return Family::Unknown;
  const auto tsf = std::filesystem::is_regular_file(root / "analysis.tsf") &&
                   std::filesystem::is_regular_file(root / "analysis.tsf_bin");
  const auto baf = std::filesystem::is_regular_file(root / "analysis.baf") &&
                   std::filesystem::is_regular_file(root / "analysis.baf_idx") &&
                   std::filesystem::is_regular_file(root / "analysis.sqlite");
  if (tsf && baf)
    throw std::runtime_error("Ambiguous Bruker directory contains both TSF and BAF containers: " + path);
  if (tsf) return Family::Tsf;
  if (baf) return Family::Baf;
  return Family::Unknown;
}

TsfLineSpectrum read_tsf_line_spectrum(const std::string &path, const TsfFrame &frame)
{
  if (detect_family(path) != Family::Tsf)
    throw std::runtime_error("Not a Bruker TSF directory: " + path);
  if (frame.tims_id < 0 || frame.num_peaks < 0)
    throw std::runtime_error("Invalid TSF frame locator or peak count.");

  const auto binary_path = std::filesystem::path(path) / "analysis.tsf_bin";
  std::ifstream input(binary_path, std::ios::binary);
  if (!input) throw std::runtime_error("Unable to open TSF binary payload: " + binary_path.string());
  input.seekg(0, std::ios::end);
  const auto file_size = input.tellg();
  const auto offset = static_cast<std::uint64_t>(frame.tims_id);
  if (file_size < 0 || offset > static_cast<std::uint64_t>(file_size) ||
      static_cast<std::uint64_t>(file_size) - offset < 8)
    throw std::runtime_error("TSF frame offset is outside analysis.tsf_bin.");
  input.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
  std::uint32_t block_size = 0, compressed_size = 0;
  input.read(reinterpret_cast<char *>(&block_size), sizeof(block_size));
  input.read(reinterpret_cast<char *>(&compressed_size), sizeof(compressed_size));
  if (!input || block_size < 8 || compressed_size > block_size - 8)
    throw std::runtime_error("Invalid TSF frame block header.");
  if (offset + 8ull + compressed_size > static_cast<std::uint64_t>(file_size))
    throw std::runtime_error("TSF compressed frame exceeds analysis.tsf_bin.");

  std::vector<std::uint8_t> compressed(compressed_size);
  input.read(reinterpret_cast<char *>(compressed.data()), static_cast<std::streamsize>(compressed.size()));
  const auto expected = static_cast<std::uint64_t>(frame.num_peaks) * 16ull;
  if (expected > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max()))
    throw std::runtime_error("TSF frame is too large.");
  const auto content_size = ZSTD_getFrameContentSize(compressed.data(), compressed.size());
  if (content_size != expected)
    throw std::runtime_error("Unexpected TSF type-3 decompressed size.");
  std::vector<std::uint8_t> decoded(static_cast<std::size_t>(expected));
  const auto result = ZSTD_decompress(decoded.data(), decoded.size(), compressed.data(), compressed.size());
  if (ZSTD_isError(result) || result != decoded.size())
    throw std::runtime_error(std::string("TSF Zstandard decompression failed: ") + ZSTD_getErrorName(result));

  TsfLineSpectrum spectrum;
  spectrum.tof.resize(static_cast<std::size_t>(frame.num_peaks));
  spectrum.intensity.resize(static_cast<std::size_t>(frame.num_peaks));
  std::memcpy(spectrum.tof.data(), decoded.data(), spectrum.tof.size() * sizeof(double));
  const auto intensity_offset = spectrum.tof.size() * sizeof(double);
  for (std::size_t index = 0; index < spectrum.intensity.size(); ++index)
  {
    float intensity = 0.0f;
    std::memcpy(&intensity, decoded.data() + intensity_offset + index * sizeof(float), sizeof(float));
    spectrum.intensity[index] = intensity;
  }
  return spectrum;
}

std::vector<TsfCalibration> read_tsf_calibrations(const std::string &path, const std::vector<TsfFrame> &frames)
{
  if (detect_family(path) != Family::Tsf)
    throw std::runtime_error("Not a Bruker TSF directory: " + path);
  if (frames.empty())
    return {};

  detail::SqliteScan acquisition((std::filesystem::path(path) / "analysis.tsf").string());
  acquisition.require_tables({"MzCalibration", "GlobalMetadata"});
  std::unordered_map<std::int32_t, TsfCalibration> acquisition_calibrations;
  auto calibration_result = acquisition.query(
      "SELECT CAST(Id AS VARCHAR),CAST(ModelType AS VARCHAR),CAST(DigitizerTimebase AS VARCHAR),"
      "CAST(DigitizerDelay AS VARCHAR),CAST(T1 AS VARCHAR),CAST(T2 AS VARCHAR),CAST(dC1 AS VARCHAR),"
      "CAST(dC2 AS VARCHAR),CAST(C0 AS VARCHAR),CAST(C1 AS VARCHAR),CAST(C2 AS VARCHAR),"
      "CAST(C3 AS VARCHAR),CAST(C4 AS VARCHAR) FROM " + acquisition.scan("MzCalibration"));
  for (idx_t row = 0; row < duckdb_row_count(&calibration_result); ++row)
  {
    TsfCalibration calibration;
    calibration.id = static_cast<std::int32_t>(std::stoi(detail::value_string(calibration_result, 0, row)));
    calibration.model_type = static_cast<std::int32_t>(std::stoi(detail::value_string(calibration_result, 1, row)));
    calibration.digitizer_timebase = std::stod(detail::value_string(calibration_result, 2, row));
    calibration.digitizer_delay = std::stod(detail::value_string(calibration_result, 3, row));
    calibration.t1 = std::stod(detail::value_string(calibration_result, 4, row));
    calibration.t2 = std::stod(detail::value_string(calibration_result, 5, row));
    calibration.dc1 = std::stod(detail::value_string(calibration_result, 6, row));
    calibration.dc2 = std::stod(detail::value_string(calibration_result, 7, row));
    calibration.c0 = std::stod(detail::value_string(calibration_result, 8, row));
    calibration.c1 = std::stod(detail::value_string(calibration_result, 9, row));
    calibration.c2 = std::stod(detail::value_string(calibration_result, 10, row));
    calibration.c3 = std::stod(detail::value_string(calibration_result, 11, row));
    calibration.c4 = std::stod(detail::value_string(calibration_result, 12, row));
    acquisition_calibrations.emplace(calibration.id, calibration);
  }
  duckdb_destroy_result(&calibration_result);

  TsfCalibration metadata;
  auto metadata_result = acquisition.query(
      "SELECT Key,Value FROM " + acquisition.scan("GlobalMetadata") +
      " WHERE Key IN ('MzAcqRangeLower','MzAcqRangeUpper','DigitizerNumSamples','AcquisitionSoftware')");
  for (idx_t row = 0; row < duckdb_row_count(&metadata_result); ++row)
  {
    const auto key = detail::value_string(metadata_result, 0, row);
    const auto value = detail::value_string(metadata_result, 1, row);
    if (key == "MzAcqRangeLower") metadata.mz_min = std::stod(value);
    else if (key == "MzAcqRangeUpper") metadata.mz_max = std::stod(value);
    else if (key == "DigitizerNumSamples") metadata.tof_max = static_cast<std::uint32_t>(std::stoul(value));
    else if (key == "AcquisitionSoftware") metadata.otof_control = value == "Bruker otofControl";
  }
  duckdb_destroy_result(&metadata_result);
  if (!(metadata.mz_min > 0.0 && metadata.mz_max > metadata.mz_min && metadata.tof_max > 0))
    throw std::runtime_error("Incomplete TSF calibration metadata.");

  std::unordered_map<std::int64_t, TsfCalibration> recalibrated;
  std::unordered_map<std::int64_t, std::int32_t> frame_calibration_ids;
  frame_calibration_ids.reserve(frames.size());
  for (const auto &frame : frames)
    frame_calibration_ids.emplace(frame.id, frame.mz_calibration);
  const auto recalibration_path = std::filesystem::path(path) / "calibration.sqlite";
  if (std::filesystem::is_regular_file(recalibration_path))
  {
    try
    {
      detail::SqliteScan recalibration(recalibration_path.string());
      auto tables = recalibration.query("SELECT name FROM " + recalibration.scan("sqlite_master") +
                                        " WHERE type='table'");
      std::unordered_map<std::string, bool> available_tables;
      for (idx_t row = 0; row < duckdb_row_count(&tables); ++row)
        available_tables.emplace(detail::value_string(tables, 0, row), true);
      duckdb_destroy_result(&tables);
      if (available_tables.find("CalibrationState") == available_tables.end())
        return [&]() {
          std::vector<TsfCalibration> acquisition_only;
          acquisition_only.reserve(frames.size());
          for (const auto &frame : frames)
          {
            const auto found = acquisition_calibrations.find(frame.mz_calibration);
            if (found == acquisition_calibrations.end())
              throw std::runtime_error("Missing TSF MzCalibration row for frame " +
                                       std::to_string(frame.id) + ".");
            auto calibration = found->second;
            calibration.mz_min = metadata.mz_min;
            calibration.mz_max = metadata.mz_max;
            calibration.tof_max = metadata.tof_max;
            calibration.otof_control = metadata.otof_control;
            acquisition_only.push_back(calibration);
          }
          return acquisition_only;
        }();
      for (const auto *required : {"FrameMzCalibrationMapping", "FrameMzCalibration"})
        if (available_tables.find(required) == available_tables.end())
          throw std::runtime_error(std::string("DataAnalysis calibration database is incomplete: missing table ") +
                                   required);
      const auto recalibration_query =
          "SELECT CAST(m.FrameId AS VARCHAR),CAST(c.CalibrationState AS VARCHAR),CAST(c.Id AS VARCHAR),"
          "CAST(c.ModelType AS VARCHAR),CAST(c.C0 AS VARCHAR),CAST(c.C1 AS VARCHAR),CAST(c.C2 AS VARCHAR),"
          "CAST(c.C3 AS VARCHAR),CAST(c.C4 AS VARCHAR) "
          "FROM " + recalibration.scan("FrameMzCalibrationMapping") + " AS m JOIN " +
          recalibration.scan("FrameMzCalibration") + " AS c ON c.CalibrationState=m.CalibrationState "
          "AND c.Id=m.FrameMzCalibrationId JOIN " + recalibration.scan("CalibrationState") +
          " AS s ON s.Id=m.CalibrationState WHERE s.HasFrameCalibrators=1 AND "
          "m.CalibrationState=(SELECT MAX(Id) FROM " + recalibration.scan("CalibrationState") +
          " WHERE HasFrameCalibrators=1)";
      auto result = recalibration.query(recalibration_query);
      for (idx_t row = 0; row < duckdb_row_count(&result); ++row)
      {
        TsfCalibration calibration;
        calibration.state_id = static_cast<std::int32_t>(std::stoi(detail::value_string(result, 1, row)));
        calibration.id = static_cast<std::int32_t>(std::stoi(detail::value_string(result, 2, row)));
        calibration.model_type = static_cast<std::int32_t>(std::stoi(detail::value_string(result, 3, row)));
        const auto frame_id = std::stoll(detail::value_string(result, 0, row));
        const auto frame_calibration_it = frame_calibration_ids.find(frame_id);
        if (frame_calibration_it == frame_calibration_ids.end())
          throw std::runtime_error("DataAnalysis calibration references unknown frame " +
                                   std::to_string(frame_id) + ".");
        const auto acquisition_it = acquisition_calibrations.find(frame_calibration_it->second);
        if (acquisition_it == acquisition_calibrations.end())
          throw std::runtime_error("Missing acquisition digitizer metadata for TSF frame " +
                                   std::to_string(frame_id) + ".");
        calibration.digitizer_timebase = acquisition_it->second.digitizer_timebase;
        calibration.digitizer_delay = acquisition_it->second.digitizer_delay;
        calibration.c0 = std::stod(detail::value_string(result, 4, row));
        calibration.c1 = std::stod(detail::value_string(result, 5, row));
        calibration.c2 = std::stod(detail::value_string(result, 6, row));
        calibration.c3 = std::stod(detail::value_string(result, 7, row));
        calibration.c4 = std::stod(detail::value_string(result, 8, row));
        calibration.data_analysis_recalibration = true;
        if (calibration.model_type != 1 || !(calibration.digitizer_timebase > 0.0) ||
            !(calibration.c1 > 0.0) || !std::isfinite(calibration.digitizer_delay) ||
            !std::isfinite(calibration.c0) || !std::isfinite(calibration.c1) ||
            !std::isfinite(calibration.c2) || !std::isfinite(calibration.c3) ||
            !std::isfinite(calibration.c4))
          throw std::runtime_error("Unsupported or invalid DataAnalysis frame calibration for frame " +
                                   std::to_string(frame_id) + ".");
        recalibrated[frame_id] = calibration;
      }
      duckdb_destroy_result(&result);
    }
    catch (const std::exception &error)
    {
      throw std::runtime_error("Unable to load Bruker DataAnalysis recalibration from " +
                               recalibration_path.string() + ": " + error.what());
    }
  }

  std::vector<TsfCalibration> output;
  output.reserve(frames.size());
  for (const auto &frame : frames)
  {
    const auto acquisition_it = acquisition_calibrations.find(frame.mz_calibration);
    if (acquisition_it == acquisition_calibrations.end())
      throw std::runtime_error("Missing TSF MzCalibration row for frame " + std::to_string(frame.id) + ".");
    auto calibration = acquisition_it->second;
    calibration.mz_min = metadata.mz_min;
    calibration.mz_max = metadata.mz_max;
    calibration.tof_max = metadata.tof_max;
    calibration.otof_control = metadata.otof_control;
    const auto recalibrated_it = recalibrated.find(frame.id);
    if (recalibrated_it != recalibrated.end())
    {
      auto recalibrated_calibration = recalibrated_it->second;
      recalibrated_calibration.mz_min = metadata.mz_min;
      recalibrated_calibration.mz_max = metadata.mz_max;
      recalibrated_calibration.tof_max = metadata.tof_max;
      recalibrated_calibration.otof_control = metadata.otof_control;
      calibration = recalibrated_calibration;
    }
    output.push_back(calibration);
  }
  return output;
}

TsfCalibration read_tsf_calibration(const std::string &path, const TsfFrame &frame)
{
  const auto calibrations = read_tsf_calibrations(path, {frame});
  return calibrations.front();
}

std::vector<TsfFrame> read_tsf_frames(const std::string &path)
{
  if (detect_family(path) != Family::Tsf)
    throw std::runtime_error("Not a Bruker TSF directory: " + path);
  detail::SqliteScan database((std::filesystem::path(path) / "analysis.tsf").string());
  database.require_tables({"Frames"});
  auto result = database.query("SELECT Id,Time,Polarity,ScanMode,MsMsType,TimsId,MaxIntensity,SummedIntensities,NumPeaks,MzCalibration,T1,T2,PropertyGroup FROM " + database.scan("Frames") + " ORDER BY Id");
  std::vector<TsfFrame> frames;
  frames.reserve(duckdb_row_count(&result));
  for (idx_t row = 0; row < duckdb_row_count(&result); ++row)
  {
    TsfFrame frame;
    frame.id = duckdb_value_int64(&result, 0, row);
    // TSF Frames.Time is already stored in seconds; the public reader contract is seconds.
    frame.retention_time = duckdb_value_double(&result, 1, row);
    frame.polarity = detail::value_string(result, 2, row);
    frame.scan_mode = static_cast<std::int32_t>(duckdb_value_int64(&result, 3, row));
    frame.msms_type = static_cast<std::int32_t>(duckdb_value_int64(&result, 4, row));
    frame.tims_id = duckdb_value_int64(&result, 5, row);
    frame.max_intensity = duckdb_value_double(&result, 6, row);
    frame.summed_intensities = duckdb_value_double(&result, 7, row);
    frame.num_peaks = static_cast<std::int32_t>(duckdb_value_int64(&result, 8, row));
    frame.mz_calibration = static_cast<std::int32_t>(duckdb_value_int64(&result, 9, row));
    frame.t1 = duckdb_value_double(&result, 10, row);
    frame.t2 = duckdb_value_double(&result, 11, row);
    frame.property_group = static_cast<std::int32_t>(duckdb_value_int64(&result, 12, row));
    frames.push_back(std::move(frame));
  }
  duckdb_destroy_result(&result);
  return frames;
}

std::vector<TsfMsMsInfo> read_tsf_msms_info(const std::string &path)
{
  if (detect_family(path) != Family::Tsf)
    throw std::runtime_error("Not a Bruker TSF directory: " + path);
  detail::SqliteScan database((std::filesystem::path(path) / "analysis.tsf").string());
  database.require_tables({"FrameMsMsInfo"});
  auto result = database.query("SELECT Frame,Parent,TriggerMass,IsolationWidth,PrecursorCharge,CollisionEnergy FROM " + database.scan("FrameMsMsInfo") + " ORDER BY Frame");
  std::vector<TsfMsMsInfo> infos;
  infos.reserve(duckdb_row_count(&result));
  for (idx_t row = 0; row < duckdb_row_count(&result); ++row)
  {
    const auto raw_charge = duckdb_value_is_null(&result, 4, row)
        ? MASS_SPEC_MISSING_PRECURSOR_CHARGE
        : static_cast<std::int32_t>(duckdb_value_int64(&result, 4, row));
    const auto precursor_charge = raw_charge == 0
        ? MASS_SPEC_MISSING_PRECURSOR_CHARGE
        : raw_charge;
    infos.push_back({duckdb_value_int64(&result, 0, row), duckdb_value_int64(&result, 1, row),
                     duckdb_value_double(&result, 2, row), duckdb_value_double(&result, 3, row),
                     precursor_charge,
                     duckdb_value_double(&result, 5, row)});
  }
  duckdb_destroy_result(&result);
  return infos;
}

BafLineSpectrum read_baf_line_spectrum(const std::string &path, std::uint64_t line_array_id)
{
  if (detect_family(path) != Family::Baf)
    throw std::runtime_error("Not a Bruker BAF directory: " + path);
  const auto type = static_cast<std::uint8_t>(line_array_id >> 56);
  if (type != 0x11 && type != 0x16)
    throw std::runtime_error("BAF array ID is not a line-spectrum array.");
  const auto offset = line_array_id & 0x00FFFFFFFFFFFFFFull;
  const auto binary_path = std::filesystem::path(path) / "analysis.baf";
  std::ifstream input(binary_path, std::ios::binary);
  if (!input) throw std::runtime_error("Unable to open BAF payload: " + binary_path.string());
  input.seekg(0, std::ios::end);
  const auto file_size = input.tellg();
  if (file_size < 0 || offset > static_cast<std::uint64_t>(file_size) || static_cast<std::uint64_t>(file_size) - offset < 92)
    throw std::runtime_error("BAF line-array offset is outside analysis.baf.");
  input.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
  std::uint32_t block_size = 0, block_type = 0;
  input.read(reinterpret_cast<char *>(&block_size), sizeof(block_size));
  input.read(reinterpret_cast<char *>(&block_type), sizeof(block_type));
  if (!input || block_type != 0xBFA01002u || block_size < 92 || offset + block_size > static_cast<std::uint64_t>(file_size))
    throw std::runtime_error("Invalid BAF LineSpectrumBlock.");
  input.seekg(static_cast<std::streamoff>(offset + 24), std::ios::beg);
  std::uint32_t count = 0;
  input.read(reinterpret_cast<char *>(&count), sizeof(count));
  const auto expected = 92ull + static_cast<std::uint64_t>(count) * 16ull;
  if (!input || expected != block_size)
    throw std::runtime_error("BAF line block size/count mismatch.");
  std::vector<std::uint8_t> payload(static_cast<std::size_t>(expected - 92ull));
  input.seekg(static_cast<std::streamoff>(offset + 92), std::ios::beg);
  input.read(reinterpret_cast<char *>(payload.data()), static_cast<std::streamsize>(payload.size()));
  if (!input) throw std::runtime_error("Truncated BAF line block.");
  BafLineSpectrum spectrum;
  spectrum.coordinate.resize(count); spectrum.intensity.resize(count); spectrum.width.resize(count);
  std::memcpy(spectrum.coordinate.data(), payload.data(), count * sizeof(double));
  for (std::size_t i = 0; i < count; ++i)
  {
    float value = 0.0f;
    std::memcpy(&value, payload.data() + count * 8ull + i * 4ull, sizeof(value)); spectrum.intensity[i] = value;
    std::memcpy(&value, payload.data() + count * 12ull + i * 4ull, sizeof(value)); spectrum.width[i] = value;
  }
  return spectrum;
}

std::vector<BafSpectrumMetadata> read_baf_spectra_metadata(const std::string &path)
{
  if (detect_family(path) != Family::Baf)
    throw std::runtime_error("Not a Bruker BAF directory: " + path);
  detail::SqliteScan database((std::filesystem::path(path) / "analysis.sqlite").string());
  database.require_tables({"Spectra", "AcquisitionKeys", "Transformators", "PerSpectrumVariables"});
  const auto query = "SELECT s.Id,s.Rt,s.AcquisitionKey,COALESCE(s.Parent,0),s.MzAcqRangeLower,s.MzAcqRangeUpper,s.SumIntensity,s.MaxIntensity,s.TransformatorId,s.ProfileMzId,s.ProfileIntensityId,s.LineMzId,s.LineIntensityId,COALESCE(a.Polarity,0),COALESCE(a.ScanMode,0),COALESCE(a.AcquisitionMode,0),COALESCE(a.MsLevel,0),"
                     "(SELECT TRY_CAST(CAST(v.Value AS VARCHAR) AS DOUBLE) FROM " + database.scan("PerSpectrumVariables") + " v WHERE v.Spectrum=s.Id AND v.Variable=7),"
                     "(SELECT TRY_CAST(CAST(v.Value AS VARCHAR) AS DOUBLE) FROM " + database.scan("PerSpectrumVariables") + " v WHERE v.Spectrum=s.Id AND v.Variable=8),"
                     "(SELECT TRY_CAST(CAST(v.Value AS VARCHAR) AS DOUBLE) FROM " + database.scan("PerSpectrumVariables") + " v WHERE v.Spectrum=s.Id AND v.Variable=5),"
                     "(SELECT TRY_CAST(CAST(v.Value AS VARCHAR) AS INTEGER) FROM " + database.scan("PerSpectrumVariables") + " v WHERE v.Spectrum=s.Id AND v.Variable=6),"
                     "hex(t.Blob) FROM " + database.scan("Spectra") + " s LEFT JOIN " + database.scan("AcquisitionKeys") +
                     " a ON a.Id=s.AcquisitionKey LEFT JOIN " + database.scan("Transformators") + " t ON t.Id=s.TransformatorId ORDER BY s.Id";
  auto result = database.query(query);
  std::vector<BafSpectrumMetadata> spectra;
  spectra.reserve(duckdb_row_count(&result));
  for (idx_t row = 0; row < duckdb_row_count(&result); ++row)
  {
    BafSpectrumMetadata spectrum;
    spectrum.id = duckdb_value_int64(&result, 0, row);
    spectrum.retention_time = duckdb_value_double(&result, 1, row);
    spectrum.acquisition_key = static_cast<std::int32_t>(duckdb_value_int64(&result, 2, row));
    spectrum.parent = duckdb_value_int64(&result, 3, row);
    spectrum.mz_lower = static_cast<std::int32_t>(duckdb_value_int64(&result, 4, row));
    spectrum.mz_upper = static_cast<std::int32_t>(duckdb_value_int64(&result, 5, row));
    spectrum.summed_intensity = duckdb_value_double(&result, 6, row);
    spectrum.maximum_intensity = duckdb_value_double(&result, 7, row);
    spectrum.transformator_id = static_cast<std::int32_t>(duckdb_value_int64(&result, 8, row));
    spectrum.profile_mz_id = std::stoull(detail::value_string(result, 9, row));
    spectrum.profile_intensity_id = std::stoull(detail::value_string(result, 10, row));
    spectrum.line_mz_id = std::stoull(detail::value_string(result, 11, row));
    spectrum.line_intensity_id = std::stoull(detail::value_string(result, 12, row));
    const auto native_polarity = static_cast<std::int32_t>(duckdb_value_int64(&result, 13, row));
    spectrum.polarity = native_polarity == 0 ? 1 : native_polarity;
    spectrum.scan_mode = static_cast<std::int32_t>(duckdb_value_int64(&result, 14, row));
    spectrum.acquisition_mode = static_cast<std::int32_t>(duckdb_value_int64(&result, 15, row));
    spectrum.ms_level = static_cast<std::int32_t>(duckdb_value_int64(&result, 16, row));
    const auto missing_real = std::numeric_limits<double>::quiet_NaN();
    spectrum.precursor_mz = duckdb_value_is_null(&result, 17, row) ? missing_real : duckdb_value_double(&result, 17, row);
    spectrum.isolation_width = duckdb_value_is_null(&result, 18, row) ? missing_real : duckdb_value_double(&result, 18, row);
    spectrum.activation_ce = duckdb_value_is_null(&result, 19, row) ? missing_real : duckdb_value_double(&result, 19, row);
    const auto precursor_charge = duckdb_value_is_null(&result, 20, row)
        ? MASS_SPEC_MISSING_PRECURSOR_CHARGE
        : static_cast<std::int32_t>(duckdb_value_int64(&result, 20, row));
    spectrum.precursor_charge = precursor_charge == 0
        ? MASS_SPEC_MISSING_PRECURSOR_CHARGE
        : precursor_charge;
    const auto transformator_blob = detail::value_string(result, 21, row);
    if (transformator_blob.empty()) throw std::runtime_error("Missing Bruker transformator calibration.");
    try
    {
      spectrum.calibration = parse_baf_calibration(transformator_blob);
    }
    catch (const std::exception &error)
    {
      throw std::runtime_error("Invalid Bruker BAF transformator calibration for spectrum " +
                               std::to_string(spectrum.id) + " (transformator " +
                               std::to_string(spectrum.transformator_id) + "): " + error.what());
    }
    spectra.push_back(std::move(spectrum));
  }
  duckdb_destroy_result(&result);
  return spectra;
}

std::vector<BrukerChromatogram> read_chromatograms(const std::string &path)
{
  const auto database_path = std::filesystem::path(path) / "chromatography-data.sqlite";
  if (!std::filesystem::is_regular_file(database_path))
    return {};

  detail::SqliteScan database(database_path.string());
  database.require_tables({"TraceSources", "TraceChunks"});
  auto sources = database.query("SELECT Id,Description,Instrument,InstrumentId FROM " +
                                database.scan("TraceSources") +
                                " ORDER BY Id");
  std::vector<BrukerChromatogram> chromatograms;
  chromatograms.reserve(duckdb_row_count(&sources));
  for (idx_t row = 0; row < duckdb_row_count(&sources); ++row)
  {
    BrukerChromatogram chromatogram;
    chromatogram.source_id = static_cast<std::int32_t>(duckdb_value_int64(&sources, 0, row));
    chromatogram.description = detail::value_string(sources, 1, row);
    chromatogram.instrument = detail::value_string(sources, 2, row);
    chromatogram.instrument_id = detail::value_string(sources, 3, row);
    chromatogram.channel = detail::bruker_chromatogram_channel(chromatogram.description);
    chromatogram.wavelength_nm = detail::bruker_chromatogram_wavelength(chromatogram.description);
    detail::classify_bruker_chromatogram(chromatogram);

    // sqlite_scan exposes only declared SQLite columns.  SQLite's implicit
    // rowid is not part of the relation exposed to DuckDB, so ordering by it
    // makes DuckDB reject otherwise valid Bruker datasets.  TraceChunks has
    // no declared chunk ordinal; sqlite_scan returns the chunks in the source
    // table order, which is the order used by the Bruker export.
    auto chunks = database.query("SELECT Times,Intensities FROM " + database.scan("TraceChunks") +
                                 " WHERE Trace=" + std::to_string(chromatogram.source_id));
    for (idx_t chunk = 0; chunk < duckdb_row_count(&chunks); ++chunk)
    {
      const auto times = detail::value_blob(chunks, 0, chunk);
      const auto intensities = detail::value_blob(chunks, 1, chunk);
      if (times.size() % sizeof(double) != 0 || intensities.size() % sizeof(float) != 0 ||
          times.size() / sizeof(double) != intensities.size() / sizeof(float))
      {
        duckdb_destroy_result(&chunks);
        duckdb_destroy_result(&sources);
        throw std::runtime_error("Mismatched Bruker chromatogram time and intensity arrays.");
      }
      const auto point_count = times.size() / sizeof(double);
      for (std::size_t point = 0; point < point_count; ++point)
      {
        double time = 0.0;
        float intensity = 0.0f;
        std::memcpy(&time, times.data() + point * sizeof(double), sizeof(time));
        std::memcpy(&intensity, intensities.data() + point * sizeof(float), sizeof(intensity));
        if (!std::isfinite(time) || !std::isfinite(intensity))
        {
          duckdb_destroy_result(&chunks);
          duckdb_destroy_result(&sources);
          throw std::runtime_error("Non-finite Bruker chromatogram point.");
        }
        chromatogram.time.push_back(static_cast<float>(time));
        chromatogram.intensity.push_back(intensity);
      }
    }
    duckdb_destroy_result(&chunks);
    chromatograms.push_back(std::move(chromatogram));
  }
  duckdb_destroy_result(&sources);
  return chromatograms;
}

namespace detail
{
class BafBitReader
{
public:
  BafBitReader(const std::vector<std::uint8_t> &bytes, std::size_t position)
      : bytes_(bytes), position_(position) {}

  std::uint32_t read(const unsigned count)
  {
    if (count == 0 || count > 32)
      throw std::runtime_error("Invalid BAF profile bit count.");
    std::uint32_t value = 0;
    unsigned remaining = count;
    while (remaining != 0)
    {
      if (bits_ == 0)
      {
        if (position_ + 4 > bytes_.size())
          throw std::runtime_error("BAF profile bitstream ended during refill.");
        buffer_ = (static_cast<std::uint32_t>(bytes_[position_]) << 24) |
                  (static_cast<std::uint32_t>(bytes_[position_ + 1]) << 16) |
                  (static_cast<std::uint32_t>(bytes_[position_ + 2]) << 8) |
                  static_cast<std::uint32_t>(bytes_[position_ + 3]);
        position_ += 4;
        bits_ = 32;
      }
      const auto take = std::min<unsigned>(remaining, bits_);
      value = (value << take) | (buffer_ >> (32 - take));
      buffer_ <<= take;
      bits_ -= take;
      remaining -= take;
    }
    return value;
  }

private:
  const std::vector<std::uint8_t> &bytes_;
  std::size_t position_ = 0;
  std::uint32_t buffer_ = 0;
  unsigned bits_ = 0;
};

std::uint32_t read_be32(const std::vector<std::uint8_t> &bytes, const std::size_t offset)
{
  if (offset + 4 > bytes.size())
    throw std::runtime_error("BAF profile preamble is truncated.");
  return (static_cast<std::uint32_t>(bytes[offset]) << 24) |
         (static_cast<std::uint32_t>(bytes[offset + 1]) << 16) |
         (static_cast<std::uint32_t>(bytes[offset + 2]) << 8) |
         static_cast<std::uint32_t>(bytes[offset + 3]);
}

std::uint32_t read_le32(const std::vector<std::uint8_t> &bytes, const std::size_t offset)
{
  if (offset + 4 > bytes.size())
    throw std::runtime_error("BAF profile block header is truncated.");
  return static_cast<std::uint32_t>(bytes[offset]) |
         (static_cast<std::uint32_t>(bytes[offset + 1]) << 8) |
         (static_cast<std::uint32_t>(bytes[offset + 2]) << 16) |
         (static_cast<std::uint32_t>(bytes[offset + 3]) << 24);
}
}

BafProfileSpectrum read_baf_profile_spectrum_variant(const std::string &path, const std::uint64_t profile_array_id, const bool base_inside_sign)
{
  if (detect_family(path) != Family::Baf)
    throw std::runtime_error("Not a Bruker BAF directory: " + path);
  if (static_cast<std::uint8_t>(profile_array_id >> 56) != 0x42)
    throw std::runtime_error("BAF array ID is not a ProfileIntensityId.");
  const auto offset = profile_array_id & 0x00FFFFFFFFFFFFFFull;
  std::ifstream input(std::filesystem::path(path) / "analysis.baf", std::ios::binary);
  if (!input)
    throw std::runtime_error("Unable to open BAF payload: " + path);
  input.seekg(0, std::ios::end);
  const auto file_size = input.tellg();
  if (file_size < 0 || offset > static_cast<std::uint64_t>(file_size) ||
      static_cast<std::uint64_t>(file_size) - offset < 0x34)
    throw std::runtime_error("BAF profile-array offset is outside analysis.baf.");
  input.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
  std::uint32_t block_size = 0, block_type = 0;
  input.read(reinterpret_cast<char *>(&block_size), sizeof(block_size));
  input.read(reinterpret_cast<char *>(&block_type), sizeof(block_type));
  if (!input || block_type != 0xBFA01001u || block_size < 0x52 ||
      offset + block_size > static_cast<std::uint64_t>(file_size))
    throw std::runtime_error("Invalid BAF DataVectorBlock.");
  std::vector<std::uint8_t> block(block_size);
  input.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
  input.read(reinterpret_cast<char *>(block.data()), static_cast<std::streamsize>(block.size()));
  if (!input || detail::read_le32(block, 0x2c) != 0xEE77u)
    throw std::runtime_error("Invalid BAF profile decoder header.");
  const auto count = static_cast<std::size_t>(detail::read_le32(block, 0x30));
  const auto table_size = static_cast<std::size_t>(detail::read_be32(block, 0x34));
  if (table_size != 0x1a || 0x38 + table_size > block.size())
    throw std::runtime_error("Unsupported BAF profile decoder table header.");
  const std::vector<std::uint8_t> table(block.begin() + 0x38, block.begin() + 0x38 + table_size);
  const std::vector<std::uint32_t> widths{0, 4, 5, 6, 7, 9, 10, 11, 32};
  const std::vector<std::uint32_t> bases{0, 1, 0x11, 0x31, 0x71, 0xf1, 0x2f1, 0x6f1, 0};
  const std::vector<std::uint32_t> slots{0, 0, 1, 2, 3, 4, 5, 6, 7, 8};
  if (!std::equal(widths.begin(), widths.end(), table.begin()) || table.back() != 10)
    throw std::runtime_error("Unsupported BAF profile decoder table values.");
  detail::BafBitReader reader(block, 0x34 + 4 + table_size);
  BafProfileSpectrum spectrum;
  spectrum.intensity.assign(count, 0);
  std::size_t position = 0;
  std::uint32_t previous = 0;
  while (position < count)
  {
    unsigned control = 0;
    bool emitted = false;
    while (!emitted)
    {
      const auto marker = reader.read(1);
      ++control;
      if (marker == 0)
        continue;
      if (control == 16)
        throw std::runtime_error("Invalid BAF profile control terminator.");
      if (control == 10)
      {
        const auto run = reader.read(32);
        if (run == 0)
          continue;
        if (run > count - position)
          throw std::runtime_error("BAF profile zero run exceeds output length.");
        position += run;
        emitted = true;
        continue;
      }
      if (control >= slots.size())
        throw std::runtime_error("BAF profile control index is outside decoder tables.");
      const auto slot = slots[control];
      const auto width = widths[slot];
      if (width == 0)
      {
        spectrum.intensity[position++] = previous;
      }
      else if (width < 32)
      {
        const auto raw = reader.read(width + 1);
        const auto magnitude = (raw >> 1) + bases[slot];
        const auto delta = base_inside_sign
                               ? ((raw & 1u) == 0 ? static_cast<std::int64_t>(magnitude) : -static_cast<std::int64_t>(magnitude))
                               : ((raw & 1u) == 0 ? static_cast<std::int64_t>(raw >> 1) : -static_cast<std::int64_t>(raw >> 1)) + static_cast<std::int64_t>(bases[slot]);
        const auto value = static_cast<std::int64_t>(previous) + delta;
        if (value < 0 || value > std::numeric_limits<std::uint32_t>::max())
          throw std::runtime_error("BAF profile delta exceeds uint32 range.");
        previous = static_cast<std::uint32_t>(value);
        spectrum.intensity[position++] = previous;
      }
      else
      {
        const auto raw = reader.read(32);
        const auto delta = static_cast<std::int32_t>(raw);
        const auto value = static_cast<std::int64_t>(previous) + delta;
        if (value < 0 || value > std::numeric_limits<std::uint32_t>::max())
          throw std::runtime_error("BAF full-width profile delta exceeds uint32 range.");
        previous = static_cast<std::uint32_t>(value);
        spectrum.intensity[position++] = previous;
      }
      emitted = true;
    }
  }
  return spectrum;
}

BafProfileSpectrum read_baf_profile_spectrum(const std::string &path, const std::uint64_t profile_array_id)
{
  try
  {
    return read_baf_profile_spectrum_variant(path, profile_array_id, true);
  }
  catch (const std::runtime_error &first)
  {
    try
    {
      return read_baf_profile_spectrum_variant(path, profile_array_id, false);
    }
    catch (const std::runtime_error &second)
    {
      throw std::runtime_error(std::string("BAF profile decode failed with both native delta encodings: ") + first.what() + "; alternate: " + second.what());
    }
  }
}

namespace detail
{
std::vector<int> normalize_chromatogram_indices(const std::vector<BrukerChromatogram> &chromatograms,
                                                std::vector<int> indices)
{
  if (indices.empty())
  {
    indices.resize(chromatograms.size());
    std::iota(indices.begin(), indices.end(), 0);
  }
  return indices;
}

MASS_SPEC_CHROMATOGRAMS_HEADERS make_chromatogram_headers(const std::vector<BrukerChromatogram> &chromatograms,
                                                          std::vector<int> indices)
{
  indices = normalize_chromatogram_indices(chromatograms, std::move(indices));
  MASS_SPEC_CHROMATOGRAMS_HEADERS headers;
  headers.resize_all(static_cast<int>(indices.size()));
  for (std::size_t output = 0; output < indices.size(); ++output)
  {
    const auto index = indices[output];
    if (index < 0 || static_cast<std::size_t>(index) >= chromatograms.size())
      throw std::out_of_range("Bruker chromatogram index is outside the available traces.");
    const auto &chromatogram = chromatograms[static_cast<std::size_t>(index)];
    headers.index[output] = index;
    headers.chromatogram_id[output] = chromatogram.description;
    headers.array_length[output] = static_cast<int>(std::min(chromatogram.time.size(), chromatogram.intensity.size()));
    headers.signal_type[output] = chromatogram.signal_type;
    headers.chromatogram_type[output] = chromatogram.chromatogram_type;
    headers.detector[output] = chromatogram.detector;
    headers.channel[output] = chromatogram.channel;
    headers.units[output] = chromatogram.units;
    headers.wavelength_nm[output] = chromatogram.wavelength_nm;
    if (headers.array_length[output] > 1)
      headers.interval_ms[output] = (chromatogram.time[1] - chromatogram.time[0]) * 1000.0f;
    if (headers.array_length[output] > 0)
    {
      headers.start_time[output] = chromatogram.time.front();
      headers.end_time[output] = chromatogram.time[static_cast<std::size_t>(headers.array_length[output] - 1)];
    }
  }
  return headers;
}

std::vector<std::vector<std::vector<float>>> make_chromatogram_arrays(const std::vector<BrukerChromatogram> &chromatograms,
                                                                       std::vector<int> indices)
{
  indices = normalize_chromatogram_indices(chromatograms, std::move(indices));
  std::vector<std::vector<std::vector<float>>> arrays;
  arrays.reserve(indices.size());
  for (const auto index : indices)
  {
    if (index < 0 || static_cast<std::size_t>(index) >= chromatograms.size())
      throw std::out_of_range("Bruker chromatogram index is outside the available traces.");
    const auto &chromatogram = chromatograms[static_cast<std::size_t>(index)];
    arrays.push_back({chromatogram.time, chromatogram.intensity});
  }
  return arrays;
}
}

class TsfReader final : public MASS_SPEC_READER
{
public:
  explicit TsfReader(const std::string &file)
      : MASS_SPEC_READER(file),
        frames_(read_tsf_frames(file)),
        calibrations_(read_tsf_calibrations(file, frames_)),
        msms_(read_tsf_msms_info(file)),
        chromatograms_(read_chromatograms(file)) {}
  int get_number_spectra() override { return static_cast<int>(frames_.size()); }
  int get_number_chromatograms() override { return static_cast<int>(chromatograms_.size()); }
  int get_number_spectra_binary_arrays() override { return static_cast<int>(frames_.size() * 2); }
  std::string get_format() override { return "BrukerTSF"; }
  std::string get_type() override { return "MS"; }
  std::string get_time_stamp() override { return {}; }
  std::string get_calibration_provenance() override
  {
    std::unordered_map<std::int32_t, std::size_t> states;
    std::size_t acquisition_frames = 0;
    for (const auto &calibration : calibrations_)
    {
      if (calibration.data_analysis_recalibration)
        ++states[calibration.state_id];
      else
        ++acquisition_frames;
    }
    if (states.empty())
      return "TSF acquisition calibration; no supported DataAnalysis frame recalibration was present.";
    std::string provenance = "TSF DataAnalysis frame calibration state";
    if (states.size() != 1) provenance += "s";
    provenance += " ";
    bool first = true;
    for (const auto &[state, count] : states)
    {
      if (!first) provenance += ", ";
      provenance += std::to_string(state) + " (" + std::to_string(count) + " frames)";
      first = false;
    }
    if (acquisition_frames > 0)
      provenance += "; acquisition calibration used for " + std::to_string(acquisition_frames) + " frames";
    return provenance;
  }
  std::vector<int> get_polarity() override { return metadata_int([](const TsfFrame &f) { return f.polarity == "+" ? 1 : f.polarity == "-" ? -1 : 0; }); }
  std::vector<int> get_mode() override { return std::vector<int>(frames_.size(), 1); }
  std::vector<int> get_level() override { return metadata_int([](const TsfFrame &f) { return f.msms_type == 0 ? 1 : 2; }); }
  std::vector<int> get_configuration() override { return std::vector<int>(frames_.size(), 0); }
  float get_min_mz() override { return 95.0f; }
  float get_max_mz() override { return 2505.0f; }
  float get_start_rt() override { return frames_.empty() ? 0.0f : static_cast<float>(frames_.front().retention_time); }
  float get_end_rt() override { return frames_.empty() ? 0.0f : static_cast<float>(frames_.back().retention_time); }
  bool has_ion_mobility() override { return false; }
  MASS_SPEC_SUMMARY get_summary() override
  {
    MASS_SPEC_SUMMARY s{}; const std::filesystem::path source(file_);
    s.file_name = source.filename().string(); s.file_path = file_; s.file_dir = source.parent_path().string(); s.file_extension = source.extension().string();
    s.number_spectra = get_number_spectra(); s.number_chromatograms = get_number_chromatograms();
    s.number_spectra_binary_arrays = get_number_spectra_binary_arrays(); s.format = get_format(); s.type = get_type();
    s.min_mz = get_min_mz(); s.max_mz = get_max_mz(); s.start_rt = get_start_rt(); s.end_rt = get_end_rt();
    s.has_ion_mobility = false; s.polarity = get_polarity(); s.mode = get_mode(); s.level = get_level(); s.configuration = get_configuration(); return s;
  }
  std::vector<int> get_spectra_index(std::vector<int> indices = {}) override { return normalize(indices); }
  std::vector<int> get_spectra_scan_number(std::vector<int> indices = {}) override { return values(indices, [](const TsfFrame &f) { return static_cast<int>(f.id); }); }
  std::vector<int> get_spectra_array_length(std::vector<int> indices = {}) override { return values(indices, [](const TsfFrame &f) { return f.num_peaks; }); }
  std::vector<int> get_spectra_level(std::vector<int> indices = {}) override { return values(indices, [](const TsfFrame &f) { return f.msms_type == 0 ? 1 : 2; }); }
  std::vector<int> get_spectra_configuration(std::vector<int> indices = {}) override { return std::vector<int>(normalize(std::move(indices)).size(), 0); }
  std::vector<int> get_spectra_mode(std::vector<int> indices = {}) override { return std::vector<int>(normalize(std::move(indices)).size(), 1); }
  std::vector<int> get_spectra_polarity(std::vector<int> indices = {}) override { return values(indices, [](const TsfFrame &f) { return f.polarity == "+" ? 1 : f.polarity == "-" ? -1 : 0; }); }
  std::vector<float> get_spectra_lowmz(std::vector<int> indices = {}) override { return values_float(indices, [](const TsfFrame &) { return 95.0f; }); }
  std::vector<float> get_spectra_highmz(std::vector<int> indices = {}) override { return values_float(indices, [](const TsfFrame &) { return 2505.0f; }); }
  std::vector<float> get_spectra_bpmz(std::vector<int> indices = {}) override { return values_float(indices, [this](const TsfFrame &f) { return base_peak_mz(f); }); }
  std::vector<float> get_spectra_bpint(std::vector<int> indices = {}) override { return values_float(indices, [](const TsfFrame &f) { return static_cast<float>(f.max_intensity); }); }
  std::vector<float> get_spectra_tic(std::vector<int> indices = {}) override { return values_float(indices, [](const TsfFrame &f) { return static_cast<float>(f.summed_intensities); }); }
  std::vector<float> get_spectra_rt(std::vector<int> indices = {}) override { return values_float(indices, [](const TsfFrame &f) { return static_cast<float>(f.retention_time); }); }
  std::vector<float> get_spectra_mobility(std::vector<int> indices = {}) override { return std::vector<float>(normalize(std::move(indices)).size(), 0.0f); }
  std::vector<int> get_spectra_precursor_scan(std::vector<int> indices = {}) override { return values(indices, [this](const TsfFrame &f) { const auto *i = find_msms(f.id); return i && i->parent > 0 ? static_cast<int>(i->parent) : MASS_SPEC_MISSING_SCAN_NUMBER; }); }
  std::vector<float> get_spectra_precursor_mz(std::vector<int> indices = {}) override { return values_float(indices, [this](const TsfFrame &f) { const auto *i = find_msms(f.id); return i ? static_cast<float>(i->trigger_mass) : std::numeric_limits<float>::quiet_NaN(); }); }
  std::vector<float> get_spectra_precursor_window_mz(std::vector<int> indices = {}) override { return get_spectra_precursor_mz(indices); }
  std::vector<float> get_spectra_precursor_window_mzlow(std::vector<int> indices = {}) override { return values_float(indices, [this](const TsfFrame &f) { const auto *i = find_msms(f.id); return i ? static_cast<float>(i->trigger_mass - i->isolation_width / 2.0) : std::numeric_limits<float>::quiet_NaN(); }); }
  std::vector<float> get_spectra_precursor_window_mzhigh(std::vector<int> indices = {}) override { return values_float(indices, [this](const TsfFrame &f) { const auto *i = find_msms(f.id); return i ? static_cast<float>(i->trigger_mass + i->isolation_width / 2.0) : std::numeric_limits<float>::quiet_NaN(); }); }
  std::vector<float> get_spectra_collision_energy(std::vector<int> indices = {}) override { return values_float(indices, [this](const TsfFrame &f) { const auto *i = find_msms(f.id); return i ? static_cast<float>(i->collision_energy) : std::numeric_limits<float>::quiet_NaN(); }); }
  MASS_SPEC_SPECTRA_HEADERS get_spectra_headers(std::vector<int> indices = {}, bool = false) override
  {
    const auto selected = normalize(indices); MASS_SPEC_SPECTRA_HEADERS out; out.resize_all(selected.size());
    const auto missing = std::numeric_limits<float>::quiet_NaN();
    for (std::size_t n = 0; n < selected.size(); ++n) { const auto &f = frames_.at(selected[n]); out.index[n] = static_cast<int>(selected[n]); out.scan[n] = static_cast<int>(f.id); out.array_length[n] = f.num_peaks; out.level[n] = f.msms_type == 0 ? 1 : 2; out.mode[n] = 1; out.polarity[n] = f.polarity == "+" ? 1 : f.polarity == "-" ? -1 : 0; out.lowmz[n] = 95.0f; out.highmz[n] = 2505.0f; out.bpint[n] = static_cast<float>(f.max_intensity); out.tic[n] = static_cast<float>(f.summed_intensities); out.rt[n] = static_cast<float>(f.retention_time); out.precursor_mz[n] = missing; out.precursor_intensity[n] = missing; out.window_mz[n] = missing; out.window_mzlow[n] = missing; out.window_mzhigh[n] = missing; out.activation_ce[n] = missing; out.precursor_charge[n] = MASS_SPEC_MISSING_PRECURSOR_CHARGE; const auto *i = find_msms(f.id); if (i) { out.precursor_mz[n] = static_cast<float>(i->trigger_mass); out.window_mz[n] = static_cast<float>(i->trigger_mass); out.window_mzlow[n] = static_cast<float>(i->trigger_mass - i->isolation_width / 2.0); out.window_mzhigh[n] = static_cast<float>(i->trigger_mass + i->isolation_width / 2.0); out.activation_ce[n] = static_cast<float>(i->collision_energy); out.precursor_charge[n] = i->precursor_charge; } }
    return out;
  }
  MASS_SPEC_CHROMATOGRAMS_HEADERS get_chromatograms_headers(std::vector<int> indices = {}) override { return detail::make_chromatogram_headers(chromatograms_, std::move(indices)); }
  std::vector<std::vector<std::vector<float>>> get_spectra(std::vector<int> indices = {}) override { std::vector<std::vector<std::vector<float>>> out; for (const auto i : normalize(indices)) out.push_back(get_spectrum(i).binary_data); return out; }
  std::vector<std::vector<std::vector<float>>> get_chromatograms(std::vector<int> indices = {}) override { return detail::make_chromatogram_arrays(chromatograms_, std::move(indices)); }
  std::vector<std::vector<std::string>> get_software() override { return {}; }
  std::vector<std::vector<std::string>> get_hardware() override { return {}; }
  MASS_SPEC_SPECTRUM get_spectrum(const int &index) override
  {
    trace_spectrum_decode(index);
    const auto &frame = frames_.at(static_cast<std::size_t>(index)); const auto raw = read_tsf_line_spectrum(file_, frame); const auto &calibration = calibrations_.at(static_cast<std::size_t>(index)); const auto mz = tsf_tof_to_mz(calibration, frame.t1, frame.t2, raw.tof); const auto *info = find_msms(frame.id); MASS_SPEC_SPECTRUM out{}; out.index = index; out.scan = static_cast<int>(frame.id); out.array_length = static_cast<int>(mz.size()); out.level = frame.msms_type == 0 ? 1 : 2; out.mode = 1; out.polarity = frame.polarity == "+" ? 1 : frame.polarity == "-" ? -1 : 0; out.lowmz = 95.0f; out.highmz = 2505.0f; out.bpint = static_cast<float>(frame.max_intensity); out.tic = static_cast<float>(frame.summed_intensities); out.rt = static_cast<float>(frame.retention_time); const auto missing = std::numeric_limits<float>::quiet_NaN(); out.window_mz = missing; out.window_mzlow = missing; out.window_mzhigh = missing; out.precursor_mz = missing; out.precursor_intensity = missing; out.activation_ce = missing; out.precursor_charge = MASS_SPEC_MISSING_PRECURSOR_CHARGE; if (info) { out.window_mz = static_cast<float>(info->trigger_mass); out.window_mzlow = static_cast<float>(info->trigger_mass - info->isolation_width / 2.0); out.window_mzhigh = static_cast<float>(info->trigger_mass + info->isolation_width / 2.0); out.precursor_mz = static_cast<float>(info->trigger_mass); out.precursor_charge = info->precursor_charge; out.activation_ce = static_cast<float>(info->collision_energy); } out.binary_arrays_count = 2; out.binary_names = {"m/z", "intensity"}; out.binary_data.resize(2); out.binary_data[0].reserve(mz.size()); out.binary_data[1].reserve(raw.intensity.size()); for (std::size_t n = 0; n < mz.size(); ++n) { out.binary_data[0].push_back(static_cast<float>(mz[n])); out.binary_data[1].push_back(raw.intensity[n]); } return out;
  }
private:
  std::vector<int> normalize(std::vector<int> indices) const { if (indices.empty()) { indices.resize(frames_.size()); std::iota(indices.begin(), indices.end(), 0); } return indices; }
  template <typename F> std::vector<int> values(const std::vector<int> &indices, F f) const { std::vector<int> out; for (const auto i : normalize(indices)) out.push_back(f(frames_.at(i))); return out; }
  template <typename F> std::vector<float> values_float(const std::vector<int> &indices, F f) const { std::vector<float> out; for (const auto i : normalize(indices)) out.push_back(f(frames_.at(i))); return out; }
  template <typename F> std::vector<int> metadata_int(F f) const { return values({}, f); }
  const TsfMsMsInfo *find_msms(std::int64_t frame) const { for (const auto &i : msms_) if (i.frame == frame) return &i; return nullptr; }
  float base_peak_mz(const TsfFrame &frame) const { const auto raw = read_tsf_line_spectrum(file_, frame); const auto &cal = calibrations_.at(static_cast<std::size_t>(&frame - frames_.data())); const auto mz = tsf_tof_to_mz(cal, frame.t1, frame.t2, raw.tof); const auto it = std::max_element(raw.intensity.begin(), raw.intensity.end()); return it == raw.intensity.end() ? 0.0f : static_cast<float>(mz[static_cast<std::size_t>(std::distance(raw.intensity.begin(), it))]); }
  std::vector<TsfFrame> frames_; std::vector<TsfCalibration> calibrations_; std::vector<TsfMsMsInfo> msms_; std::vector<BrukerChromatogram> chromatograms_;
};

std::unique_ptr<MASS_SPEC_READER> create_tsf_reader(const std::string &path)
{
  return std::make_unique<TsfReader>(path);
}

std::size_t baf_profile_point_count(const std::string &path, const std::uint64_t profile_array_id)
{
  const auto offset = profile_array_id & 0x00FFFFFFFFFFFFFFull;
  std::ifstream input(std::filesystem::path(path) / "analysis.baf", std::ios::binary);
  if (!input)
    throw std::runtime_error("Unable to open BAF payload: " + path);
  input.seekg(static_cast<std::streamoff>(offset + 0x30), std::ios::beg);
  std::uint32_t count = 0;
  input.read(reinterpret_cast<char *>(&count), sizeof(count));
  if (!input)
    throw std::runtime_error("BAF profile-array point count is outside analysis.baf.");
  return static_cast<std::size_t>(count);
}

namespace detail
{
struct BafCalibrantScan
{
  std::vector<double> mz;
  std::vector<double> intensity;
};

bool has_positive_tuning_mix(const std::filesystem::path &path)
{
  const auto method_path = path / "Calibrator.ami";
  std::ifstream input(method_path, std::ios::binary);
  if (!input) return false;
  const std::string bytes((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
  const bool tuning_mix = bytes.find("Tuning Mix") != std::string::npos;
  const bool positive = bytes.find("(pos)") != std::string::npos ||
                        bytes.find("positive") != std::string::npos ||
                        bytes.find("ESI-L") != std::string::npos;
  return tuning_mix && positive;
}

double median_intensity(const std::vector<double> &intensities)
{
  if (intensities.empty()) return 0.0;
  auto values = intensities;
  const auto middle = values.begin() + static_cast<std::ptrdiff_t>(values.size() / 2);
  std::nth_element(values.begin(), middle, values.end());
  if (values.size() % 2 != 0) return *middle;
  const auto lower = *std::max_element(values.begin(), middle);
  return (lower + *middle) * 0.5;
}

std::vector<BafCalibrantError> measure_baf_calibrants(
    const std::vector<BafCalibrantScan> &scans, const std::vector<double> &references)
{
  struct WeightedError { double weighted_error = 0.0; double weight = 0.0; std::size_t scans = 0; };
  std::vector<WeightedError> weighted(references.size());
  for (const auto &scan : scans)
  {
    if (scan.mz.size() != scan.intensity.size()) continue;
    std::vector<double> coarse_errors(references.size(), std::numeric_limits<double>::quiet_NaN());
    for (std::size_t ref = 0; ref < references.size(); ++ref)
    {
      const double lower = references[ref] * (1.0 - 100.0e-6);
      const double upper = references[ref] * (1.0 + 100.0e-6);
      std::size_t strongest = scan.mz.size();
      for (std::size_t peak = 0; peak < scan.mz.size(); ++peak)
        if (scan.mz[peak] >= lower && scan.mz[peak] <= upper &&
            (strongest == scan.mz.size() || scan.intensity[peak] > scan.intensity[strongest]))
          strongest = peak;
      if (strongest != scan.mz.size())
        coarse_errors[ref] = (scan.mz[strongest] - references[ref]) / references[ref] * 1.0e6;
    }
    std::vector<double> finite_errors;
    for (const auto error : coarse_errors)
      if (std::isfinite(error)) finite_errors.push_back(error);
    if (finite_errors.empty()) continue;
    const auto midpoint = finite_errors.begin() + static_cast<std::ptrdiff_t>(finite_errors.size() / 2);
    std::nth_element(finite_errors.begin(), midpoint, finite_errors.end());
    const double shift = *midpoint;
    for (std::size_t ref = 0; ref < references.size(); ++ref)
    {
      const double expected = references[ref] * (1.0 + shift * 1.0e-6);
      const double tolerance = references[ref] * 10.0e-6;
      std::size_t strongest = scan.mz.size();
      for (std::size_t peak = 0; peak < scan.mz.size(); ++peak)
        if (std::abs(scan.mz[peak] - expected) <= tolerance &&
            (strongest == scan.mz.size() || scan.intensity[peak] > scan.intensity[strongest]))
          strongest = peak;
      if (strongest == scan.mz.size()) continue;
      const double error = (scan.mz[strongest] - references[ref]) / references[ref] * 1.0e6;
      const double intensity = std::max(0.0, scan.intensity[strongest]);
      weighted[ref].weighted_error += error * intensity;
      weighted[ref].weight += intensity;
      ++weighted[ref].scans;
    }
  }
  std::vector<BafCalibrantError> result;
  for (std::size_t ref = 0; ref < references.size(); ++ref)
    if (weighted[ref].scans && weighted[ref].weight > 0.0)
      result.push_back({references[ref], weighted[ref].weighted_error / weighted[ref].weight,
                        weighted[ref].weight});
  return result;
}

BafMassCorrection estimate_baf_mass_correction(const std::string &file,
                                               const std::vector<BafSpectrumMetadata> &spectra)
{
  if (!has_positive_tuning_mix(std::filesystem::path(file))) return {};
  static const std::vector<double> references = {
      322.04812, 622.02896, 922.00980, 1221.99064, 1521.97148,
      1821.95231, 2121.93315, 2421.91399, 2721.89483};

  std::vector<BafCalibrantScan> calibrant_scans;
  const auto search_end = std::min<std::size_t>(spectra.size(), 200);
  for (std::size_t index = 0; index < search_end; ++index)
  {
    const auto &spectrum = spectra[index];
    if (spectrum.ms_level != 0 || spectrum.polarity != 1) continue;
    BafLineSpectrum line;
    try
    {
      line = read_baf_line_spectrum(file, spectrum.line_intensity_id);
    }
    catch (const std::exception &)
    {
      continue;
    }
    if (line.coordinate.empty() || line.coordinate.size() != line.intensity.size()) continue;
    std::vector<double> mz;
    mz.reserve(line.coordinate.size());
    for (const auto coordinate : line.coordinate)
      mz.push_back(baf_index_to_mz(spectrum.calibration, coordinate));
    const double intensity_floor = 20.0 * median_intensity(line.intensity);
    std::size_t intense_references = 0;
    for (const auto reference : references)
    {
      std::size_t strongest = mz.size();
      for (std::size_t peak = 0; peak < mz.size(); ++peak)
        if (std::abs(mz[peak] - reference) <= reference * 100.0e-6 &&
            (strongest == mz.size() || line.intensity[peak] > line.intensity[strongest]))
          strongest = peak;
      if (strongest != mz.size() && line.intensity[strongest] > intensity_floor)
        ++intense_references;
    }
    if (intense_references >= std::min<std::size_t>(5, references.size() - 1))
      calibrant_scans.push_back({std::move(mz), std::move(line.intensity)});
  }
  if (calibrant_scans.empty()) return {};
  auto errors = measure_baf_calibrants(calibrant_scans, references);
  if (errors.size() < 3) return {};
  auto correction = fit_baf_mass_correction(errors);
  correction.scan_count = calibrant_scans.size();
  return correction;
}
}

class BafReader final : public MASS_SPEC_READER
{
public:
  explicit BafReader(const std::string &file) : MASS_SPEC_READER(file), spectra_(read_baf_spectra_metadata(file)), chromatograms_(read_chromatograms(file)), correction_(detail::estimate_baf_mass_correction(file, spectra_))
  {
    if (spectra_.empty())
      throw std::runtime_error("Bruker BAF contains no spectra.");
  }
  int get_number_spectra() override { return static_cast<int>(spectra_.size()); }
  int get_number_chromatograms() override { return static_cast<int>(chromatograms_.size()); }
  int get_number_spectra_binary_arrays() override { return static_cast<int>(spectra_.size() * 2); }
  std::string get_format() override { return "BrukerBAF"; }
  std::string get_type() override { return "MS"; }
  std::string get_time_stamp() override { return {}; }
  std::string get_calibration_provenance() override
  {
    const bool recalibration_present = std::filesystem::is_regular_file(std::filesystem::path(file_) / "Calibrator.ami") ||
                                       std::filesystem::is_regular_file(std::filesystem::path(file_) / "calibration.sqlite");
    std::string provenance = correction_.applied
                                 ? "BAF acquisition transformator plus calibrant-fitted polynomial correction."
                                 : "BAF acquisition transformator calibration.";
    if (correction_.reference_count)
    {
      provenance += correction_.applied ? " Applied correction" : " Correction candidate not applied";
      provenance += ": " + std::to_string(correction_.reference_count) + " references across " +
                    std::to_string(correction_.scan_count) + " scans; calibrant RMS " +
                    std::to_string(correction_.rms_before_ppm) + " ppm before and " +
                    std::to_string(correction_.rms_after_ppm) + " ppm after, leave-one-out " +
                    std::to_string(correction_.loo_rms_ppm) + " ppm.";
    }
    if (recalibration_present && !correction_.applied)
      provenance += " DataAnalysis recalibration metadata is present; its proprietary correction state was not applied by the native reader.";
    if (!recalibration_present && !correction_.applied)
      provenance += " No DataAnalysis recalibration metadata or validated calibrant correction was available.";
    return provenance;
  }
  std::vector<int> get_polarity() override { return values([](const auto &s) { return s.polarity; }); }
  std::vector<int> get_mode() override { return values([this](const auto &s) { return has_line_data(s) ? 1 : 0; }); }
  std::vector<int> get_level() override { return values([](const auto &s) { return s.ms_level + 1; }); }
  std::vector<int> get_configuration() override { return values([](const auto &) { return 0; }); }
  float get_min_mz() override { return spectrum_lowmz(spectra_.front()); }
  float get_max_mz() override { return spectrum_highmz(spectra_.front()); }
  float get_start_rt() override { return static_cast<float>(spectra_.front().retention_time); }
  float get_end_rt() override { return static_cast<float>(spectra_.back().retention_time); }
  bool has_ion_mobility() override { return false; }
  MASS_SPEC_SUMMARY get_summary() override
  {
    MASS_SPEC_SUMMARY s{}; const std::filesystem::path source(file_);
    s.file_name = source.filename().string(); s.file_path = file_; s.file_dir = source.parent_path().string(); s.file_extension = source.extension().string();
    s.number_spectra = get_number_spectra(); s.number_chromatograms = get_number_chromatograms();
    s.number_spectra_binary_arrays = get_number_spectra_binary_arrays(); s.format = get_format(); s.type = get_type();
    s.min_mz = get_min_mz(); s.max_mz = get_max_mz(); s.start_rt = get_start_rt(); s.end_rt = get_end_rt();
    s.has_ion_mobility = false; s.polarity = get_polarity(); s.mode = get_mode(); s.level = get_level(); s.configuration = get_configuration(); return s;
  }
  std::vector<int> get_spectra_index(std::vector<int> indices = {}) override { return normalize(indices); }
  std::vector<int> get_spectra_scan_number(std::vector<int> indices = {}) override { return normalize(std::move(indices)); }
  std::vector<int> get_spectra_array_length(std::vector<int> indices = {}) override { return selected(indices, [this](const auto &s) { BafLineSpectrum line; return has_line_data(s, &line) ? static_cast<int>(line.intensity.size()) : static_cast<int>(baf_profile_point_count(file_, s.profile_intensity_id)); }); }
  std::vector<int> get_spectra_level(std::vector<int> indices = {}) override { return selected(indices, [](const auto &s) { return s.ms_level + 1; }); }
  std::vector<int> get_spectra_configuration(std::vector<int> indices = {}) override { return selected(indices, [](const auto &) { return 0; }); }
  std::vector<int> get_spectra_mode(std::vector<int> indices = {}) override { return selected(indices, [this](const auto &s) { return has_line_data(s) ? 1 : 0; }); }
  std::vector<int> get_spectra_polarity(std::vector<int> indices = {}) override { return selected(indices, [](const auto &s) { return s.polarity; }); }
  std::vector<float> get_spectra_lowmz(std::vector<int> indices = {}) override { return selected_float(indices, [this](const auto &s) { return spectrum_lowmz(s); }); }
  std::vector<float> get_spectra_highmz(std::vector<int> indices = {}) override { return selected_float(indices, [this](const auto &s) { return spectrum_highmz(s); }); }
  std::vector<float> get_spectra_bpmz(std::vector<int> indices = {}) override { return selected_float(indices, [this](const auto &s) { return base_peak_mz(s); }); }
  std::vector<float> get_spectra_bpint(std::vector<int> indices = {}) override { return selected_float(indices, [this](const auto &s) { return base_peak_intensity(s); }); }
  std::vector<float> get_spectra_tic(std::vector<int> indices = {}) override { return selected_float(indices, [this](const auto &s) { return total_intensity(s); }); }
  std::vector<float> get_spectra_rt(std::vector<int> indices = {}) override { return selected_float(indices, [](const auto &s) { return static_cast<float>(s.retention_time); }); }
  std::vector<float> get_spectra_mobility(std::vector<int> indices = {}) override { return std::vector<float>(normalize(std::move(indices)).size(), 0.0f); }
  std::vector<int> get_spectra_precursor_scan(std::vector<int> indices = {}) override { return selected(indices, [](const auto &s) { return s.parent > 0 ? static_cast<int>(s.parent) : MASS_SPEC_MISSING_SCAN_NUMBER; }); }
  std::vector<float> get_spectra_precursor_mz(std::vector<int> indices = {}) override { return selected_float(indices, [this](const auto &s) { return s.ms_level > 0 ? static_cast<float>(correct_mass_value(s.precursor_mz)) : std::numeric_limits<float>::quiet_NaN(); }); }
  std::vector<float> get_spectra_precursor_window_mz(std::vector<int> indices = {}) override { return get_spectra_precursor_mz(indices); }
  std::vector<float> get_spectra_precursor_window_mzlow(std::vector<int> indices = {}) override { return selected_float(indices, [this](const auto &s) { return s.ms_level > 0 ? static_cast<float>(correct_mass_value(s.precursor_mz - s.isolation_width / 2.0)) : std::numeric_limits<float>::quiet_NaN(); }); }
  std::vector<float> get_spectra_precursor_window_mzhigh(std::vector<int> indices = {}) override { return selected_float(indices, [this](const auto &s) { return s.ms_level > 0 ? static_cast<float>(correct_mass_value(s.precursor_mz + s.isolation_width / 2.0)) : std::numeric_limits<float>::quiet_NaN(); }); }
  std::vector<float> get_spectra_collision_energy(std::vector<int> indices = {}) override { return selected_float(indices, [](const auto &s) { return s.ms_level > 0 ? static_cast<float>(s.activation_ce) : std::numeric_limits<float>::quiet_NaN(); }); }
  MASS_SPEC_SPECTRA_HEADERS get_spectra_headers(std::vector<int> indices = {}, bool = false) override
  {
    const auto selected_indices = normalize(indices); MASS_SPEC_SPECTRA_HEADERS out; out.resize_all(selected_indices.size());
    for (std::size_t n = 0; n < selected_indices.size(); ++n)
    {
      const auto &s = spectra_.at(selected_indices[n]); BafLineSpectrum line; const auto has_line = has_line_data(s, &line); const auto length = has_line ? static_cast<int>(line.intensity.size()) : static_cast<int>(baf_profile_point_count(file_, s.profile_intensity_id));
      out.index[n] = static_cast<int>(selected_indices[n]); out.scan[n] = static_cast<int>(selected_indices[n]); out.array_length[n] = length;
      out.level[n] = s.ms_level + 1; out.mode[n] = has_line ? 1 : 0; out.polarity[n] = s.polarity; out.configuration[n] = 0;
      out.lowmz[n] = has_line && !line.coordinate.empty() ? static_cast<float>(to_mz(s, line.coordinate.front())) : calibrated_lowmz(s); out.highmz[n] = has_line && !line.coordinate.empty() ? static_cast<float>(to_mz(s, line.coordinate.back())) : calibrated_highmz(s); out.bpmz[n] = base_peak_mz(s); out.bpint[n] = base_peak_intensity(s);
      out.tic[n] = total_intensity(s); out.rt[n] = static_cast<float>(s.retention_time);
      out.precursor_mz[n] = std::numeric_limits<float>::quiet_NaN();
      out.precursor_intensity[n] = std::numeric_limits<float>::quiet_NaN();
      out.precursor_charge[n] = MASS_SPEC_MISSING_PRECURSOR_CHARGE;
      out.window_mz[n] = std::numeric_limits<float>::quiet_NaN();
      out.window_mzlow[n] = std::numeric_limits<float>::quiet_NaN();
      out.window_mzhigh[n] = std::numeric_limits<float>::quiet_NaN();
      out.activation_ce[n] = std::numeric_limits<float>::quiet_NaN();
      if (s.ms_level > 0)
      {
        out.precursor_mz[n] = static_cast<float>(correct_mass_value(s.precursor_mz));
        out.precursor_charge[n] = s.precursor_charge;
        out.window_mz[n] = static_cast<float>(correct_mass_value(s.precursor_mz));
        out.window_mzlow[n] = static_cast<float>(correct_mass_value(s.precursor_mz - s.isolation_width / 2.0));
        out.window_mzhigh[n] = static_cast<float>(correct_mass_value(s.precursor_mz + s.isolation_width / 2.0));
        out.activation_ce[n] = static_cast<float>(s.activation_ce);
      }
    }
    return out;
  }
  MASS_SPEC_CHROMATOGRAMS_HEADERS get_chromatograms_headers(std::vector<int> indices = {}) override { return detail::make_chromatogram_headers(chromatograms_, std::move(indices)); }
  std::vector<std::vector<std::vector<float>>> get_spectra(std::vector<int> indices = {}) override { std::vector<std::vector<std::vector<float>>> out; for (const auto i : normalize(indices)) out.push_back(get_spectrum(static_cast<int>(i)).binary_data); return out; }
  std::vector<std::vector<std::vector<float>>> get_chromatograms(std::vector<int> indices = {}) override { return detail::make_chromatogram_arrays(chromatograms_, std::move(indices)); }
  std::vector<std::vector<std::string>> get_software() override { return {}; }
  std::vector<std::vector<std::string>> get_hardware() override { return {}; }
  MASS_SPEC_SPECTRUM get_spectrum(const int &index) override
  {
    trace_spectrum_decode(index);
    const auto &s = spectra_.at(static_cast<std::size_t>(index)); BafLineSpectrum line; const auto has_line = has_line_data(s, &line);
    const auto profile = has_line ? BafProfileSpectrum{} : read_baf_profile_spectrum(file_, s.profile_intensity_id);
    MASS_SPEC_SPECTRUM out{}; out.index = index; out.scan = index; out.array_length = has_line ? static_cast<int>(line.intensity.size()) : static_cast<int>(profile.intensity.size()); out.level = s.ms_level + 1;
    out.mode = has_line ? 1 : 0; out.polarity = s.polarity; out.lowmz = has_line && !line.coordinate.empty() ? static_cast<float>(to_mz(s, line.coordinate.front())) : calibrated_lowmz(s); out.highmz = has_line && !line.coordinate.empty() ? static_cast<float>(to_mz(s, line.coordinate.back())) : calibrated_highmz(s);
    out.bpint = static_cast<float>(s.maximum_intensity); out.tic = static_cast<float>(s.summed_intensity); out.rt = static_cast<float>(s.retention_time);
    out.precursor_mz = std::numeric_limits<float>::quiet_NaN();
    out.precursor_intensity = std::numeric_limits<float>::quiet_NaN();
    out.precursor_charge = MASS_SPEC_MISSING_PRECURSOR_CHARGE;
    out.window_mz = std::numeric_limits<float>::quiet_NaN();
    out.window_mzlow = std::numeric_limits<float>::quiet_NaN();
    out.window_mzhigh = std::numeric_limits<float>::quiet_NaN();
    out.activation_ce = std::numeric_limits<float>::quiet_NaN();
    if (s.ms_level > 0)
    {
      out.precursor_mz = static_cast<float>(correct_mass_value(s.precursor_mz));
      out.precursor_charge = s.precursor_charge;
      out.window_mz = static_cast<float>(correct_mass_value(s.precursor_mz));
      out.window_mzlow = static_cast<float>(correct_mass_value(s.precursor_mz - s.isolation_width / 2.0));
      out.window_mzhigh = static_cast<float>(correct_mass_value(s.precursor_mz + s.isolation_width / 2.0));
      out.activation_ce = static_cast<float>(s.activation_ce);
    }
    out.binary_arrays_count = 2; out.binary_names = {"m/z", "intensity"}; out.binary_data.resize(2); out.binary_data[0].resize(out.array_length); out.binary_data[1].resize(out.array_length);

    double decoded_tic = 0.0; for (std::size_t n = 0; n < static_cast<std::size_t>(out.array_length); ++n) { const auto coordinate = has_line ? line.coordinate[n] : static_cast<double>(n); const auto intensity = has_line ? line.intensity[n] : static_cast<float>(profile.intensity[n]); out.binary_data[0][n] = static_cast<float>(to_mz(s, coordinate)); out.binary_data[1][n] = intensity; decoded_tic += intensity; } out.tic = has_line ? static_cast<float>(decoded_tic) : static_cast<float>(decoded_tic); return out;
  }
private:
  double to_mz(const BafSpectrumMetadata &s, const double coordinate) const
  {
    return apply_baf_mass_correction(correction_, baf_index_to_mz(s.calibration, coordinate));
  }
  double correct_mass_value(const double mz) const
  {
    if (!(mz > 0.0) || !std::isfinite(mz)) return mz;
    return apply_baf_mass_correction(correction_, mz);
  }
  std::vector<int> normalize(std::vector<int> indices) const { if (indices.empty()) { indices.resize(spectra_.size()); std::iota(indices.begin(), indices.end(), 0); } return indices; }
  template <typename F> std::vector<int> selected(const std::vector<int> &indices, F f) const { std::vector<int> out; for (const auto i : normalize(indices)) out.push_back(f(spectra_.at(static_cast<std::size_t>(i)))); return out; }
  template <typename F> std::vector<float> selected_float(const std::vector<int> &indices, F f) const { std::vector<float> out; for (const auto i : normalize(indices)) out.push_back(f(spectra_.at(static_cast<std::size_t>(i)))); return out; }
  template <typename F> std::vector<int> values(F f) const { return selected({}, f); }
  bool has_line_data(const BafSpectrumMetadata &s, BafLineSpectrum *output = nullptr) const
  {
    try
    {
      auto line = read_baf_line_spectrum(file_, s.line_intensity_id);
      if (line.coordinate.empty() || line.coordinate.size() != line.intensity.size()) return false;
      if (output != nullptr) *output = std::move(line);
      return true;
    }
    catch (const std::exception &)
    {
      return false;
    }
  }
  float spectrum_lowmz(const BafSpectrumMetadata &s) const { BafLineSpectrum line; return has_line_data(s, &line) && !line.coordinate.empty() ? static_cast<float>(to_mz(s, line.coordinate.front())) : calibrated_lowmz(s); }
  float spectrum_highmz(const BafSpectrumMetadata &s) const { BafLineSpectrum line; return has_line_data(s, &line) && !line.coordinate.empty() ? static_cast<float>(to_mz(s, line.coordinate.back())) : calibrated_highmz(s); }
  float base_peak_intensity(const BafSpectrumMetadata &s) const
  {
    BafLineSpectrum line;
    if (has_line_data(s, &line) && !line.intensity.empty()) return *std::max_element(line.intensity.begin(), line.intensity.end());
    return static_cast<float>(s.maximum_intensity);
  }
  float total_intensity(const BafSpectrumMetadata &s) const
  {
    BafLineSpectrum line;
    if (has_line_data(s, &line)) return std::accumulate(line.intensity.begin(), line.intensity.end(), 0.0f);
    return static_cast<float>(s.summed_intensity);
  }
  float calibrated_lowmz(const BafSpectrumMetadata &s) const { return static_cast<float>(to_mz(s, 0.0)); }
  float calibrated_highmz(const BafSpectrumMetadata &s) const { const auto count = baf_profile_point_count(file_, s.profile_intensity_id); return count == 0 ? 0.0f : static_cast<float>(to_mz(s, static_cast<double>(count - 1))); }
  float base_peak_mz(const BafSpectrumMetadata &s) const
  {
    try
    {
      const auto line = read_baf_line_spectrum(file_, s.line_intensity_id);
      const auto it = std::max_element(line.intensity.begin(), line.intensity.end());
      if (it != line.intensity.end())
        return static_cast<float>(to_mz(
            s, line.coordinate[static_cast<std::size_t>(std::distance(line.intensity.begin(), it))]));
    }
    catch (const std::exception &)
    {
      const auto values = read_baf_profile_spectrum(file_, s.profile_intensity_id).intensity;
      const auto profile_it = std::max_element(values.begin(), values.end());
      if (profile_it == values.end()) return 0.0f;
      return static_cast<float>(to_mz(s, static_cast<double>(std::distance(values.begin(), profile_it))));
    }
    return 0.0f;
  }
  std::vector<BafSpectrumMetadata> spectra_; std::vector<BrukerChromatogram> chromatograms_; BafMassCorrection correction_;
};

std::unique_ptr<MASS_SPEC_READER> create_baf_reader(const std::string &path)
{
  return std::make_unique<BafReader>(path);
}
}
