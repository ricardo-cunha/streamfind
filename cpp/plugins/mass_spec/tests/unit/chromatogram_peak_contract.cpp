#include "utils/chromatograms.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

int main()
{
    using namespace streamfind::mass_spec::chromatograms::utils;

    // The peak bases are deliberately much larger than the surrounding
    // baseline. Noise must come from the regions outside the boundaries.
    std::vector<double> signal(32, 100.0);
    for (std::size_t index = 0; index < 8; ++index)
        signal[index] += index % 2 == 0 ? 2.0 : -2.0;
    for (std::size_t index = 22; index < signal.size(); ++index)
        signal[index] += index % 2 == 0 ? 2.0 : -2.0;
    signal[10] = 1000.0;
    signal[11] = 1500.0;
    signal[12] = 1000.0;
    signal[18] = 1000.0;
    signal[19] = 1500.0;
    signal[20] = 1000.0;

    const double noise = calculate_noise(signal, 10, 20);
    if (!(noise > 100.0 && noise < 120.0))
        throw std::runtime_error("robust local noise estimate was outside the background range.");

    const auto &point_columns = streamfind::mass_spec::chromatograms::utils::point_columns();
    for (const auto *column : {"chromatogram_id", "precursor_mz", "product_mz", "signal_type", "channel"})
        if (std::find(point_columns.begin(), point_columns.end(), column) == point_columns.end())
            throw std::runtime_error("chromatogram point metadata is not part of the table contract.");

    const std::vector<std::string> expected_peak_columns = {
        "analysis", "chromatogram_index", "peak_id", "chromatogram_id", "polarity", "precursor_mz",
        "product_mz", "activation_ce", "signal_type", "chromatogram_type", "detector", "channel",
        "wavelength_nm", "units", "rt", "rt_start", "rt_end", "height", "raw_height", "area",
        "raw_area", "baseline_area", "width", "fwhm", "noise", "snr", "asymmetry", "sharpness",
        "plates", "number_points", "eic_size", "eic_rt", "eic_intensity", "eic_raw_intensity",
        "eic_baseline", "integration_algorithm", "integration_status", "manual_override"};
    if (peak_columns() != expected_peak_columns)
        throw std::runtime_error("chromatogram peak columns do not match their declared result schema.");

    const double snr = calculate_snr(signal, 10, 20, 1500.0);
    if (!(snr > 10.0))
        throw std::runtime_error("flank-based S/N was not calculated from persisted noise.");

    if (normalize_mz(254.100006) != 254.1 || normalize_mz(258.108002) != 258.11 || normalize_mz(96.099998) != 96.1)
        throw std::runtime_error("chromatogram m/z metadata was not normalized to the shared precision.");

    ChromatogramData gaussian;
    gaussian.chromatogram_index = 7;
    for (int index = 0; index <= 1000; ++index) {
        const double time = static_cast<double>(index) * 0.1;
        const double distance = (time - 50.0) / 0.8;
        const double value = 1000.0 * std::exp(-0.5 * distance * distance);
        gaussian.rt.push_back(time);
        gaussian.raw_intensity.push_back(value);
        gaussian.baseline.push_back(0.0);
        gaussian.intensity.push_back(value);
    }
    const auto detected = find_peaks(gaussian, false, 45.0, 0.0, 1.0, 1.0, 20.0, -1.0);
    if (detected.size() != 1)
        throw std::runtime_error("a single isolated chromatographic peak was not detected exactly once.");
    if (detected.front().rt_start < 46.0 || detected.front().rt_end > 54.0 ||
        detected.front().rt_start >= detected.front().rt || detected.front().rt_end <= detected.front().rt)
        throw std::runtime_error("peak integration boundaries extended beyond the isolated peak flanks.");
    if (detected.front().peak_id != 1 || detected.front().area <= 0.0 ||
        detected.front().raw_height != detected.front().height ||
        detected.front().raw_area <= detected.front().area || detected.front().baseline_area != 0.0)
        throw std::runtime_error("isolated-peak reporting did not preserve distinct net/raw metrics or a valid peak number.");

    ChromatogramData baseline_metrics;
    baseline_metrics.chromatogram_index = 18;
    for (int index = 0; index <= 1000; ++index) {
        const double time = static_cast<double>(index) * 0.1;
        const double distance = (time - 50.0) / 0.8;
        const double signal_value = 1000.0 * std::exp(-0.5 * distance * distance);
        baseline_metrics.rt.push_back(time);
        baseline_metrics.raw_intensity.push_back(500.0 + signal_value);
        baseline_metrics.baseline.push_back(500.0);
        baseline_metrics.intensity.push_back(signal_value);
    }
    const auto baseline_metric_peaks = find_peaks(
        baseline_metrics, false, 45.0, 0.0, 1.0, 1.0, 20.0, -1.0);
    if (baseline_metric_peaks.size() != 1)
        throw std::runtime_error("the source-baseline reporting fixture did not produce one peak.");
    const auto &baseline_metric_peak = baseline_metric_peaks.front();
    const auto start = static_cast<std::size_t>(std::distance(
        baseline_metrics.rt.begin(), std::lower_bound(
            baseline_metrics.rt.begin(), baseline_metrics.rt.end(), baseline_metric_peak.rt_start)));
    const auto end = static_cast<std::size_t>(std::distance(
        baseline_metrics.rt.begin(), std::lower_bound(
            baseline_metrics.rt.begin(), baseline_metrics.rt.end(), baseline_metric_peak.rt_end)));
    double expected_raw_area = 0.0;
    double expected_baseline_area = 0.0;
    for (std::size_t index = start + 1; index <= end; ++index) {
        const double dt = baseline_metrics.rt[index] - baseline_metrics.rt[index - 1];
        expected_raw_area += dt * (baseline_metrics.raw_intensity[index - 1] +
            baseline_metrics.raw_intensity[index]) * 0.5;
        expected_baseline_area += dt * 500.0;
    }
    if (baseline_metric_peak.raw_height <= baseline_metric_peak.height ||
        std::abs(baseline_metric_peak.raw_area - expected_raw_area) > 1e-6 * expected_raw_area ||
        std::abs(baseline_metric_peak.baseline_area - expected_baseline_area) > 1e-6 * expected_baseline_area ||
        !(baseline_metric_peak.raw_area > baseline_metric_peak.baseline_area))
        throw std::runtime_error("raw height, raw area, and baseline area do not describe the source traces.");

    ChromatogramData elevated_baseline;
    elevated_baseline.chromatogram_index = 8;
    for (int index = 0; index <= 1000; ++index) {
        const double time = static_cast<double>(index) * 0.1;
        const double main_distance = (time - 50.0) / 0.8;
        const double noise_distance = (time - 75.0) / 0.8;
        const double value = 10000.0 + 100000.0 * std::exp(-0.5 * main_distance * main_distance) +
            8000.0 * std::exp(-0.5 * noise_distance * noise_distance);
        elevated_baseline.rt.push_back(time);
        elevated_baseline.raw_intensity.push_back(value);
        elevated_baseline.baseline.push_back(10000.0);
        elevated_baseline.intensity.push_back(value);
    }
    const auto separate_peaks = find_peaks(elevated_baseline, true, 45.0, 0.0, 1.0, 1.0, 120.0, -1.0);
    if (separate_peaks.empty())
        throw std::runtime_error("the main chromatographic peak was lost on an elevated baseline.");
    const auto main_peak = std::max_element(separate_peaks.begin(), separate_peaks.end(),
        [](const Peak &left, const Peak &right) { return left.height < right.height; });
    if (main_peak->width > 8.0)
        throw std::runtime_error("the main peak integration window absorbed a distant baseline fluctuation.");

    ChromatogramData tailed_peak;
    tailed_peak.chromatogram_index = 9;
    for (int index = 0; index <= 210; ++index) {
        const double time = 110.0 + static_cast<double>(index) * 0.85;
        const double peak_width = time < 143.7 ? 0.75 : 1.2;
        const double distance = (time - 143.7) / peak_width;
        double value = 1000.0 + 2'100'000.0 * std::exp(-0.5 * distance * distance);
        // Isolated sub-2% fluctuations on the peak shoulders used to pull
        // the dominant integration window into the surrounding baseline.
        if (index == 36) value += 14'000.0;
        if (index == 45) value += 9'000.0;
        tailed_peak.rt.push_back(time);
        tailed_peak.raw_intensity.push_back(value);
        tailed_peak.baseline.push_back(0.0);
        tailed_peak.intensity.push_back(value);
    }
    const auto tailed_peaks = find_peaks(tailed_peak, true, 5.0, 0.0, 0.0, 0.0, 120.0, -1.0);
    if (tailed_peaks.empty())
        throw std::runtime_error("the main peak was lost among low tail maxima.");
    const auto main_tailed_peak = std::max_element(tailed_peaks.begin(), tailed_peaks.end(),
        [](const Peak &left, const Peak &right) { return left.height < right.height; });
    if (main_tailed_peak->width > 10.0 || main_tailed_peak->rt_end > 151.0)
    {
        std::string details;
        for (const auto &peak : tailed_peaks)
            details += " [" + std::to_string(peak.rt_start) + "," + std::to_string(peak.rt_end) +
                "; apex=" + std::to_string(peak.rt) + "; height=" + std::to_string(peak.height) + "]";
        throw std::runtime_error("sub-boundary tail maxima extended the dominant peak integration window: " +
            std::to_string(main_tailed_peak->rt_start) + "-" + std::to_string(main_tailed_peak->rt_end) +
            " apex=" + std::to_string(main_tailed_peak->rt) + " height=" + std::to_string(main_tailed_peak->height) + details);
    }

    // Regression trace from the low-level Etoposide SRM chromatogram. Small
    // baseline maxima precede the analyte peak; they must not chain-merge into
    // the analyte's integration interval.
    ChromatogramData etoposide_trace;
    etoposide_trace.chromatogram_index = 10;
    const std::vector<double> etoposide_intensity{
        800, 375, 1725, 1250, 700, 438, 275, 650, 288, 363, 463, 738,
        800, 1213, 963, 2488, 1163, 963, 700, 2038, 1763, 4513, 2400,
        850, 700, 838, 1025, 1563, 1388, 825, 1175, 625, 1275, 850,
        925, 1850, 713, 1263, 51208, 116801, 106524, 57633, 20683,
        5175, 2300, 1475, 1400, 763};
    for (std::size_t index = 0; index < etoposide_intensity.size(); ++index)
    {
        etoposide_trace.rt.push_back(110.522 + static_cast<double>(index) * 0.85);
        etoposide_trace.raw_intensity.push_back(etoposide_intensity[index]);
        etoposide_trace.baseline.push_back(0.0);
        etoposide_trace.intensity.push_back(etoposide_intensity[index]);
    }
    const auto etoposide_peaks = find_peaks(etoposide_trace, true, 5.0, 0.0, 0.0, 0.0, 120.0, -1.0);
    const auto etoposide_peak = std::max_element(etoposide_peaks.begin(), etoposide_peaks.end(),
        [](const Peak &left, const Peak &right) { return left.height < right.height; });
    if (etoposide_peak == etoposide_peaks.end() || etoposide_peak->width > 10.5 ||
        etoposide_peak->rt_start < 141.0 || etoposide_peak->rt_end < 149.5 ||
        etoposide_peak->rt_end > 150.5)
    {
        std::string details;
        for (const auto &peak : etoposide_peaks)
            details += " [" + std::to_string(peak.rt_start) + "," + std::to_string(peak.rt_end) +
                "; apex=" + std::to_string(peak.rt) + "; height=" + std::to_string(peak.height) + "]";
        throw std::runtime_error(etoposide_peak == etoposide_peaks.end()
            ? "no Etoposide integration peak was returned."
            : "the Etoposide trailing signal was not integrated to the available trace base: " +
                std::to_string(etoposide_peak->rt_start) + "-" +
                std::to_string(etoposide_peak->rt_end) + "; apex=" +
                std::to_string(etoposide_peak->rt) + "; width=" +
                std::to_string(etoposide_peak->width) + details);
    }

    // A tall neighboring peak must not inflate the first peak's local flank
    // background. Distinct peaks share the actual low point even when each
    // threshold walk would otherwise stop before reaching it.
    ChromatogramData separated_neighbors;
    separated_neighbors.chromatogram_index = 11;
    for (int index = 0; index <= 400; ++index)
    {
        const double time = 130.0 + static_cast<double>(index) * 0.1;
        const double left_distance = (time - 142.0) / 0.7;
        const double right_distance = (time - 146.5) / 0.7;
        const double value = 100.0 + 32000.0 * std::exp(-0.5 * left_distance * left_distance) +
            63000.0 * std::exp(-0.5 * right_distance * right_distance);
        separated_neighbors.rt.push_back(time);
        separated_neighbors.raw_intensity.push_back(value);
        separated_neighbors.baseline.push_back(0.0);
        separated_neighbors.intensity.push_back(value);
    }
    const auto separated_neighbor_peaks = find_peaks(
        separated_neighbors, true, 5.0, 0.0, 1.0, 0.2, 20.0, -1.0);
    if (separated_neighbor_peaks.size() != 2)
        throw std::runtime_error("clearly separated nearby peaks were incorrectly merged or duplicated.");
    for (std::size_t index = 0; index < separated_neighbor_peaks.size(); ++index)
        if (separated_neighbor_peaks[index].peak_id != static_cast<int>(index + 1))
            throw std::runtime_error("accepted peak numbers are not contiguous after candidate filtering.");
    const auto &left_neighbor_peak = separated_neighbor_peaks[0];
    const auto &right_neighbor_peak = separated_neighbor_peaks[1];
    if (std::abs(left_neighbor_peak.rt_end - right_neighbor_peak.rt_start) > 1e-9)
        throw std::runtime_error("distinct neighboring peaks did not share an integration boundary: left=" +
            std::to_string(left_neighbor_peak.rt_end) + "; right=" +
            std::to_string(right_neighbor_peak.rt_start));
    const auto valley_begin = static_cast<std::size_t>(std::distance(
        separated_neighbors.rt.begin(), std::lower_bound(
            separated_neighbors.rt.begin(), separated_neighbors.rt.end(), left_neighbor_peak.rt)));
    const auto valley_end = static_cast<std::size_t>(std::distance(
        separated_neighbors.rt.begin(), std::lower_bound(
            separated_neighbors.rt.begin(), separated_neighbors.rt.end(), right_neighbor_peak.rt)));
    const auto valley = std::min_element(
        separated_neighbors.intensity.begin() + static_cast<std::ptrdiff_t>(valley_begin),
        separated_neighbors.intensity.begin() + static_cast<std::ptrdiff_t>(valley_end));
    if (valley_begin >= valley_end || valley == separated_neighbors.intensity.begin() +
        static_cast<std::ptrdiff_t>(valley_end) || std::abs(left_neighbor_peak.rt_end -
        separated_neighbors.rt[static_cast<std::size_t>(std::distance(separated_neighbors.intensity.begin(), valley))]) > 0.11)
        throw std::runtime_error("neighboring peak boundaries did not reach their inter-apex trough.");

    // A broad interval from an earlier peak must not make a distant later
    // peak inherit the global minimum between them as its integration start.
    ChromatogramData distant_and_close_peaks;
    distant_and_close_peaks.chromatogram_index = 13;
    for (int index = 0; index <= 600; ++index)
    {
        const double time = 100.0 + static_cast<double>(index) * 0.1;
        const double distant_distance = (time - 114.0) / 1.0;
        const double left_distance = (time - 141.978) / 0.7;
        const double right_distance = (time - 147.929) / 0.7;
        const double value = 100.0 + 128000.0 * std::exp(-0.5 * distant_distance * distant_distance) +
            32000.0 * std::exp(-0.5 * left_distance * left_distance) +
            63000.0 * std::exp(-0.5 * right_distance * right_distance);
        distant_and_close_peaks.rt.push_back(time);
        distant_and_close_peaks.raw_intensity.push_back(value);
        distant_and_close_peaks.baseline.push_back(0.0);
        distant_and_close_peaks.intensity.push_back(value);
    }
    const auto distant_and_close_detected = find_peaks(
        distant_and_close_peaks, true, 5.0, 10000.0, 0.0, 0.0, 120.0, -1.0);
    const auto middle_peak = std::find_if(distant_and_close_detected.begin(), distant_and_close_detected.end(),
        [](const Peak &peak) { return std::abs(peak.rt - 141.978) < 0.3; });
    if (middle_peak == distant_and_close_detected.end() || middle_peak->rt_start < 138.0)
        throw std::runtime_error("a distant earlier peak pulled the later peak boundary across the baseline.");

    // Regression trace from the saved CP Matrix/pH3 EICs. These two narrow
    // peaks are only seven scans apart; a fixed 11-scan smoother erased the
    // smaller apex and produced a zero-width right-hand integration.
    const std::vector<std::vector<double>> close_mrm_signals{
        {1013, 1850, 1038, 875, 1688, 31092, 22959, 8064, 3138, 963, 100, 5138,
         59550, 31330, 4925, 488, 363, 438, 175, 625, 350, 575, 800, 213},
        {438, 1875, 913, 1025, 1138, 32531, 28539, 6963, 3063, 663, 700, 3700,
         58472, 41906, 7714, 1213, 600, 525, 213, 250, 250, 63, 63, 238},
    };
    for (const auto &signal : close_mrm_signals)
    {
        ChromatogramData close_mrm_trace;
        close_mrm_trace.chromatogram_index = 14;
        for (std::size_t index = 0; index < signal.size(); ++index)
        {
            close_mrm_trace.rt.push_back(137.727 + static_cast<double>(index) * 0.85);
            close_mrm_trace.raw_intensity.push_back(signal[index]);
            close_mrm_trace.baseline.push_back(0.0);
            close_mrm_trace.intensity.push_back(signal[index]);
        }
        const auto close_mrm_peaks = find_peaks(close_mrm_trace, true, 5.0, 0.0, 0.0, 0.0, 120.0, 3.0);
        const auto first_close_peak = std::find_if(close_mrm_peaks.begin(), close_mrm_peaks.end(),
            [](const Peak &peak) { return std::abs(peak.rt - 141.977) < 0.5; });
        const auto second_close_peak = std::find_if(close_mrm_peaks.begin(), close_mrm_peaks.end(),
            [](const Peak &peak) { return std::abs(peak.rt - 147.928) < 0.5; });
        if (first_close_peak == close_mrm_peaks.end() || second_close_peak == close_mrm_peaks.end() ||
            first_close_peak->area <= 0.0 || second_close_peak->area <= 0.0 ||
            first_close_peak->rt_end <= first_close_peak->rt ||
            second_close_peak->rt_end <= second_close_peak->rt)
        {
            std::string details;
            for (const auto &peak : close_mrm_peaks)
                details += " [" + std::to_string(peak.rt_start) + "," + std::to_string(peak.rt_end) +
                    "; apex=" + std::to_string(peak.rt) + "; area=" + std::to_string(peak.area) + "]";
            throw std::runtime_error("the CP close-peak trace lost an apex or returned a collapsed boundary:" + details);
        }
        if (std::abs(first_close_peak->rt_end - second_close_peak->rt_start) > 1e-9 ||
            std::abs(first_close_peak->rt_end - 146.227) > 0.9)
            throw std::runtime_error("the CP close peaks did not share the low inter-peak trough.");
    }

    // The full acquisition context matters: the local 24-scan fixture passes,
    // but earlier baseline fluctuations in the real trace can shift a broad
    // apex-refinement window across the inter-peak trough.
    ChromatogramData full_close_mrm_trace;
    full_close_mrm_trace.chromatogram_index = 15;
    const std::vector<double> full_close_mrm_signal{
        0, 113, 63, 25, 0, 0, 125, 0, 0, 25, 25, 0, 50, 188, 113, 25, 413, 88, 100, 475,
        275, 63, 100, 1088, 1113, 400, 550, 1513, 875, 588, 1013, 18731, 27839, 10377, 5863,
        3938, 1838, 1438, 788, 800, 213, 63, 875, 313, 325, 300, 625, 563, 263, 488, 138,
        363, 400, 513, 588, 738, 738, 850, 700, 175, 213, 200, 988, 388, 163, 213, 188, 438,
        250, 913, 663, 450, 813, 425, 700, 1100, 250, 38, 900, 700, 750, 113, 113, 325, 950,
        325, 250, 0, 525, 763, 100, 313, 288, 425, 25, 300, 800, 188, 125, 488, 1088, 138,
        600, 688, 213, 425, 188, 238, 200, 13, 438, 325, 663, 188, 300, 325, 113, 125, 425,
        538, 213, 288, 163, 413, 238, 150, 513, 25, 475, 713, 588, 475, 638, 350, 1863, 2825,
        763, 138, 238, 300, 500, 388, 300, 150, 113, 1025, 550, 275, 163, 125, 313, 263, 488,
        363, 500, 638, 238, 225, 1013, 463, 813, 450, 1013, 1850, 1038, 875, 1688, 31092,
        22959, 8064, 3138, 963, 100, 5138, 59550, 31330, 4925, 488, 363, 438, 175, 625, 350,
        575, 800, 213, 25, 463, 1475, 788, 200, 288, 213, 138, 113, 550, 788, 125, 38, 525,
        400, 388, 163, 25, 275, 313, 300, 125, 225, 75, 438, 625};
    for (std::size_t index = 0; index < full_close_mrm_signal.size(); ++index)
    {
        const double time = static_cast<double>(index) * 0.85;
        const double value = full_close_mrm_signal[index];
        full_close_mrm_trace.rt.push_back(time);
        full_close_mrm_trace.raw_intensity.push_back(value);
        full_close_mrm_trace.baseline.push_back(0.0);
        full_close_mrm_trace.intensity.push_back(value);
    }
    const auto full_close_mrm_peaks = find_peaks(
        full_close_mrm_trace, true, 5.0, 0.0, 0.0, 0.0, 120.0, 3.0);
    const auto full_first_close_peak = std::find_if(full_close_mrm_peaks.begin(), full_close_mrm_peaks.end(),
        [](const Peak &peak) { return std::abs(peak.rt - 141.977) < 0.5; });
    const auto full_second_close_peak = std::find_if(full_close_mrm_peaks.begin(), full_close_mrm_peaks.end(),
        [](const Peak &peak) { return std::abs(peak.rt - 147.927) < 0.5; });
    if (full_first_close_peak == full_close_mrm_peaks.end() ||
        full_second_close_peak == full_close_mrm_peaks.end() ||
        full_first_close_peak->area <= 0.0 || full_second_close_peak->area <= 0.0 ||
        full_first_close_peak->rt_end <= full_first_close_peak->rt ||
        full_second_close_peak->rt_end <= full_second_close_peak->rt)
    {
        std::string details;
        for (const auto &peak : full_close_mrm_peaks)
            details += " [" + std::to_string(peak.rt_start) + "," + std::to_string(peak.rt_end) +
                "; apex=" + std::to_string(peak.rt) + "; area=" + std::to_string(peak.area) + "]";
        throw std::runtime_error("the full CP trace lost a close apex or returned a collapsed boundary:" + details);
    }

    // Merge remains useful for genuinely unresolved close peaks: only the
    // shallow-valley pair collapses to the stronger apex when enabled.
    ChromatogramData unresolved_neighbors;
    unresolved_neighbors.chromatogram_index = 12;
    for (int index = 0; index <= 1000; ++index)
    {
        const double time = static_cast<double>(index) * 0.1;
        const double left_distance = (time - 48.0) / 1.7;
        const double right_distance = (time - 53.3) / 1.7;
        const double value = 100.0 + 5000.0 * std::exp(-0.5 * left_distance * left_distance) +
            4500.0 * std::exp(-0.5 * right_distance * right_distance);
        unresolved_neighbors.rt.push_back(time);
        unresolved_neighbors.raw_intensity.push_back(value);
        unresolved_neighbors.baseline.push_back(0.0);
        unresolved_neighbors.intensity.push_back(value);
    }
    const auto unresolved_kept_candidates = find_peaks(
        unresolved_neighbors, false, 6.0, 0.0, -1.0, 0.0, 120.0, -1.0);
    const auto unresolved_merged_candidates = find_peaks(
        unresolved_neighbors, true, 6.0, 0.0, -1.0, 0.0, 120.0, -1.0);
    const auto is_substantial_unresolved_peak = [](const Peak &peak) {
        return peak.height >= 500.0 && peak.area > 0.0;
    };
    std::vector<Peak> unresolved_kept;
    std::copy_if(unresolved_kept_candidates.begin(), unresolved_kept_candidates.end(),
        std::back_inserter(unresolved_kept), is_substantial_unresolved_peak);
    std::vector<Peak> unresolved_merged;
    std::copy_if(unresolved_merged_candidates.begin(), unresolved_merged_candidates.end(),
        std::back_inserter(unresolved_merged), is_substantial_unresolved_peak);
    if (unresolved_kept.size() != 2 || unresolved_merged.size() != 1)
    {
        std::string details;
        for (const auto &peak : unresolved_kept)
            details += " [apex=" + std::to_string(peak.rt) + "; height=" + std::to_string(peak.height) + "]";
        std::string merged_details;
        for (const auto &peak : unresolved_merged)
            merged_details += " [apex=" + std::to_string(peak.rt) + "; height=" + std::to_string(peak.height) + "]";
        std::string candidate_details;
        for (const auto &peak : unresolved_kept_candidates)
            candidate_details += " [apex=" + std::to_string(peak.rt) + "; start=" +
                std::to_string(peak.rt_start) + "; end=" + std::to_string(peak.rt_end) +
                "; height=" + std::to_string(peak.height) + "; area=" + std::to_string(peak.area) + "]";
        throw std::runtime_error("Merge peaks did not preserve the toggle for a shallow-valley pair: kept=" +
            std::to_string(unresolved_kept.size()) + ", merged=" + std::to_string(unresolved_merged.size()) + details +
            " merged peaks:" + merged_details + " candidates:" + candidate_details);
    }
    const auto beyond_merge_distance = find_peaks(
        unresolved_neighbors, true, 4.0, 0.0, -1.0, 0.0, 120.0, -1.0);
    std::vector<Peak> substantial_beyond_distance;
    std::copy_if(beyond_merge_distance.begin(), beyond_merge_distance.end(),
        std::back_inserter(substantial_beyond_distance), is_substantial_unresolved_peak);
    if (substantial_beyond_distance.size() != 2)
        throw std::runtime_error("a shallow valley merged despite the strict apex merge-distance limit.");

    // Gemcitabine Q3=112 EIC from the 0.1 ng/mL calibration. The 30.606 s
    // shoulder is only 25.5% of the main apex and the intervening valley is
    // 74% of that shoulder, so the pair is unresolved and should merge. Its
    // long tail remains above the early boundary through approximately 38 s.
    ChromatogramData gemcitabine_tail_trace;
    gemcitabine_tail_trace.chromatogram_index = 17;
    const std::vector<double> gemcitabine_tail_signal{
        1100, 2038, 1413, 1138, 4288, 5651, 8839, 77067, 100427, 47577, 27476,
        18981, 20808, 23998, 25599, 16405, 11777, 9602, 8564, 5726, 7176, 5376,
        4250, 1638, 3988, 3188, 3088, 3238, 2163, 1888, 1125};
    for (std::size_t index = 0; index < gemcitabine_tail_signal.size(); ++index)
    {
        const double value = gemcitabine_tail_signal[index];
        gemcitabine_tail_trace.rt.push_back(18.704 + static_cast<double>(index) * 0.85);
        gemcitabine_tail_trace.raw_intensity.push_back(value);
        gemcitabine_tail_trace.baseline.push_back(0.0);
        gemcitabine_tail_trace.intensity.push_back(value);
    }
    const auto gemcitabine_tail_peaks = find_peaks(
        gemcitabine_tail_trace, true, 6.0, 0.0, 0.0, 0.0, 120.0, 3.0);
    const auto gemcitabine_unmerged_peaks = find_peaks(
        gemcitabine_tail_trace, false, 5.0, 0.0, 0.0, 0.0, 120.0, 3.0);
    const auto gemcitabine_main_peak = std::find_if(gemcitabine_tail_peaks.begin(), gemcitabine_tail_peaks.end(),
        [](const Peak &peak) { return std::abs(peak.rt - 25.504) < 0.1; });
    const bool retained_gemcitabine_shoulder = std::any_of(
        gemcitabine_tail_peaks.begin(), gemcitabine_tail_peaks.end(),
        [](const Peak &peak) { return std::abs(peak.rt - 30.606) < 0.1; });
    if (gemcitabine_main_peak == gemcitabine_tail_peaks.end() ||
        gemcitabine_main_peak->area <= 0.0 || gemcitabine_main_peak->rt_end < 38.0 ||
        retained_gemcitabine_shoulder)
    {
        std::string details;
        for (const auto &peak : gemcitabine_tail_peaks)
            details += " [apex=" + std::to_string(peak.rt) + "; start=" + std::to_string(peak.rt_start) +
                "; end=" + std::to_string(peak.rt_end) + "; area=" + std::to_string(peak.area) + "]";
        details += " unmerged:";
        for (const auto &peak : gemcitabine_unmerged_peaks)
            details += " [apex=" + std::to_string(peak.rt) + "; start=" + std::to_string(peak.rt_start) +
                "; end=" + std::to_string(peak.rt_end) + "; height=" + std::to_string(peak.height) + "]";
        throw std::runtime_error("Gemcitabine shallow shoulder or tail boundary regressed:" + details);
    }

    // Gemcitabine Q3=95 EIC from the same 0.1 ng/mL analysis. Its broad,
    // shallow tail should remain with the main peak, but the distinct small
    // response after the 39.108 s trough must not chain the main boundary
    // through baseline noise to the end of the chromatogram.
    ChromatogramData gemcitabine_qualifier_trace;
    gemcitabine_qualifier_trace.chromatogram_index = 18;
    const std::vector<double> gemcitabine_qualifier_signal{
        375, 75, 575, 575, 113, 450, 1675, 1188, 2038, 6038, 3988, 15167,
        20720, 9089, 6838, 4438, 5125, 4138, 4525, 5288, 3450, 4013, 4988,
        4775, 2338, 2800, 3025, 2188, 988, 2150, 1400, 888, 1188, 1275,
        1050, 1650, 1675, 1425, 663, 700, 963};
    for (std::size_t index = 0; index < gemcitabine_qualifier_signal.size(); ++index)
    {
        const double value = gemcitabine_qualifier_signal[index];
        gemcitabine_qualifier_trace.rt.push_back(15.303 + static_cast<double>(index) * 0.85);
        gemcitabine_qualifier_trace.raw_intensity.push_back(value);
        gemcitabine_qualifier_trace.baseline.push_back(0.0);
        gemcitabine_qualifier_trace.intensity.push_back(value);
    }
    const auto gemcitabine_qualifier_peaks = find_peaks(
        gemcitabine_qualifier_trace, true, 6.0, 0.0, 0.0, 0.0, 120.0, 3.0);
    const auto gemcitabine_qualifier_unmerged = find_peaks(
        gemcitabine_qualifier_trace, false, 6.0, 0.0, 0.0, 0.0, 120.0, 3.0);
    const auto gemcitabine_qualifier_main = std::find_if(
        gemcitabine_qualifier_peaks.begin(), gemcitabine_qualifier_peaks.end(),
        [](const Peak &peak) { return std::abs(peak.rt - 25.504) < 0.1; });
    if (gemcitabine_qualifier_main == gemcitabine_qualifier_peaks.end() ||
        gemcitabine_qualifier_main->area <= 0.0 ||
        gemcitabine_qualifier_main->rt_end < 38.2 ||
        gemcitabine_qualifier_main->rt_end > 39.2)
    {
        std::string details;
        for (const auto &peak : gemcitabine_qualifier_peaks)
            details += " [apex=" + std::to_string(peak.rt) + "; start=" + std::to_string(peak.rt_start) +
                "; end=" + std::to_string(peak.rt_end) + "; area=" + std::to_string(peak.area) + "]";
        details += " unmerged:";
        for (const auto &peak : gemcitabine_qualifier_unmerged)
            details += " [apex=" + std::to_string(peak.rt) + "; start=" + std::to_string(peak.rt_start) +
                "; end=" + std::to_string(peak.rt_end) + "; height=" + std::to_string(peak.height) + "]";
        throw std::runtime_error("Gemcitabine qualifier boundary missed its trailing valley:" + details);
    }

    // The 10 ng/mL 808.19 → 527.2 MRM trace has two close maxima followed by
    // a valley at about 49% of the smaller apex. That is not deep enough to
    // establish resolved peaks, so merge them into one integrated peak.
    ChromatogramData shallow_mrm_valley;
    shallow_mrm_valley.chromatogram_index = 24;
    const std::vector<double> shallow_mrm_signal{
        38, 38, 50, 63, 63, 488, 125, 475, 6601, 44798, 108544, 174131,
        390876, 219039, 304608, 385795, 186848, 176822, 161720, 77392,
        156743, 38639, 31730, 28264, 17255, 8926, 4075, 3838, 1625, 1125,
        1325, 1238, 363, 313, 1075, 913, 413, 763};
    for (std::size_t index = 0; index < shallow_mrm_signal.size(); ++index)
    {
        const double value = shallow_mrm_signal[index];
        shallow_mrm_valley.rt.push_back(195.199 + static_cast<double>(index) * 0.34);
        shallow_mrm_valley.raw_intensity.push_back(value);
        shallow_mrm_valley.baseline.push_back(0.0);
        shallow_mrm_valley.intensity.push_back(value);
    }
    const auto shallow_mrm_peaks = find_peaks(
        shallow_mrm_valley, true, 5.0, 0.0, 0.0, 0.0, 120.0, 3.0);
    const auto calibrant_primary = std::find_if(
        shallow_mrm_peaks.begin(), shallow_mrm_peaks.end(),
        [](const Peak &peak) { return peak.rt >= 198.0 && peak.rt <= 204.0; });
    const auto calibrant_primary_count = std::count_if(
        shallow_mrm_peaks.begin(), shallow_mrm_peaks.end(),
        [](const Peak &peak) { return peak.rt >= 198.0 && peak.rt <= 204.0; });
    if (calibrant_primary == shallow_mrm_peaks.end() || calibrant_primary_count != 1 ||
        calibrant_primary->area <= 0.0 || calibrant_primary->rt_end < 204.0)
    {
        std::string details;
        for (const auto &peak : shallow_mrm_peaks)
            details += " [apex=" + std::to_string(peak.rt) + "; start=" + std::to_string(peak.rt_start) +
                "; end=" + std::to_string(peak.rt_end) + "; height=" + std::to_string(peak.height) +
                "; area=" + std::to_string(peak.area) + "]";
        throw std::runtime_error("shallow 808.19 calibrant peaks were not merged:" + details);
    }

    // At the 10 ng/mL level the Q3=112 trace falls continuously after its
    // 25.505 s apex. Small derivative wiggles on that tail must not be emitted
    // as additional peaks merely because coarse scan spacing puts them just
    // beyond the nominal merge-distance window.
    ChromatogramData gemcitabine_monotone_tail;
    gemcitabine_monotone_tail.chromatogram_index = 19;
    const std::vector<double> gemcitabine_monotone_signal{
        100, 0, 100, 50, 63, 175, 0, 0, 450, 350, 138, 38, 25, 113, 75, 350,
        275, 638, 738, 388, 775, 850, 1138, 1600, 1800, 2238, 1725, 4038,
        151137, 2933024, 3461281, 1657040, 791319, 485986, 326878, 312315,
        244987, 174596, 119714, 80463, 59174, 51071, 39052, 28602, 26325,
        21220, 19757, 22947, 15529, 9939, 8239, 6576, 5651, 8551, 6901,
        5601, 6413, 5476, 5451, 5426, 4888, 4538, 4338, 4075, 3175, 2663,
        3250, 1713, 2200, 1713, 1513, 2313, 1613, 1000, 2475, 2188, 1775,
        1263, 1263, 1463, 1288, 2238, 1000, 1250, 2325, 1225, 1638, 1325,
        2925, 1388, 2075, 1650, 1775, 1238, 1325, 1288, 1863, 2350, 1038,
        3138, 1438, 1663, 2300, 2388, 1238, 2138, 2538, 1275, 1563, 963,
        338, 1325, 325, 1200, 763, 325, 463, 413, 1213, 1575, 1325, 588,
        325, 925, 163, 300, 675, 775, 1650, 675, 500, 975, 4513, 3850,
        4500, 3663, 1775, 1513, 663, 1588, 650, 575, 1275, 6788, 5876,
        5613, 1588, 988, 325, 450, 750, 400, 1313, 850, 763, 263, 1050,
        1163, 1500, 2663, 1913, 1825, 1000, 925, 975, 1950, 1000, 438,
        1163, 425, 500, 888, 975, 1050, 1788, 675, 1250, 988, 688, 625,
        1213, 388, 588, 450, 1213, 938, 950, 713, 338, 225, 650, 850,
        613, 450, 1350, 900, 663, 463, 250, 1288, 425, 1300, 363, 763,
        713, 288, 663, 625, 813, 1088, 1313, 475};
    for (std::size_t index = 0; index < gemcitabine_monotone_signal.size(); ++index)
    {
        const double value = gemcitabine_monotone_signal[index];
        gemcitabine_monotone_tail.rt.push_back(static_cast<double>(index) * 0.85017);
        gemcitabine_monotone_tail.raw_intensity.push_back(value);
        gemcitabine_monotone_tail.baseline.push_back(0.0);
        gemcitabine_monotone_tail.intensity.push_back(value);
    }
    const auto gemcitabine_monotone_peaks = find_peaks(
        gemcitabine_monotone_tail, true, 5.0, 0.0, 0.0, 0.0, 120.0, 3.0);
    const auto gemcitabine_monotone_main = std::find_if(
        gemcitabine_monotone_peaks.begin(), gemcitabine_monotone_peaks.end(),
        [](const Peak &peak) { return std::abs(peak.rt - 25.504) < 0.1; });
    const bool emitted_tail_shoulder = std::any_of(
        gemcitabine_monotone_peaks.begin(), gemcitabine_monotone_peaks.end(),
        [](const Peak &peak) { return peak.rt >= 31.0 && peak.rt <= 35.0; });
    if (gemcitabine_monotone_main == gemcitabine_monotone_peaks.end() ||
        gemcitabine_monotone_main->area <= 0.0 || emitted_tail_shoulder)
    {
        std::string details;
        for (const auto &peak : gemcitabine_monotone_peaks)
            details += " [apex=" + std::to_string(peak.rt) + "; start=" + std::to_string(peak.rt_start) +
                "; end=" + std::to_string(peak.rt_end) + "; height=" + std::to_string(peak.height) +
                "; area=" + std::to_string(peak.area) + "]";
        throw std::runtime_error("Gemcitabine monotone tail emitted a duplicate peak:" + details);
    }

    // Regression trace from the Matrix Q3=139.9 result. The second apex is at
    // 55.261 s; a smoothed shoulder candidate at 56.111 s used to survive with
    // its left boundary at the apex, producing a zero-area row.
    ChromatogramData zero_area_mrm_trace;
    zero_area_mrm_trace.chromatogram_index = 16;
    const std::vector<double> zero_area_mrm_signal{
        713, 488, 213, 375, 450, 263, 50, 188, 238, 800, 925, 88, 613, 1350, 600, 838, 1313,
        1088, 1238, 1375, 2713, 3488, 4300, 5626, 7201, 6001, 5288, 5701, 5676, 3225, 6776,
        4700, 2388, 2825, 3388, 2413, 1538, 1813, 1313, 825, 1050, 1775, 1063, 1475, 1650,
        825, 975, 1363, 1200, 1838, 3013, 19357, 26950, 18268, 8026, 3988, 4713, 3275, 3388,
        2200, 863, 538, 1025, 1650, 11365, 24223, 16655, 9914, 4938, 2838, 1475, 1550, 2113,
        1975, 2000, 1125, 1263, 500, 1125, 1400, 538, 713, 738, 725, 638, 925, 938, 1063, 613,
        1600, 1813, 388, 925, 788, 850, 1850, 1500, 875, 713, 1150, 1025, 763, 1213, 575, 1413,
        613, 1463, 1588, 313, 1400, 1513, 463, 1175, 1213, 825, 1600, 1688, 950, 1338, 813,
        938, 1125, 1038, 838, 1188, 1175, 825, 1138, 750, 588, 563, 1238, 850, 1013, 4263, 3963,
        1425, 1438, 375, 513, 763, 1425, 788, 625, 1175, 225, 813, 438, 600, 300, 413, 1100,
        1350, 1525, 1475, 750, 200, 775, 1075, 1450, 700, 388, 400, 425, 725, 463, 275, 638,
        250, 188, 975, 138, 575, 263, 375, 163, 675, 550, 75, 538, 475, 850, 663, 1163, 463,
        300, 925, 400, 438, 263, 575, 550, 300, 375, 1038, 363, 800, 588, 413, 813, 588, 650,
        163, 1413, 538, 225, 225, 588, 500, 138, 788, 413};
    for (std::size_t index = 0; index < zero_area_mrm_signal.size(); ++index)
    {
        const double value = zero_area_mrm_signal[index];
        zero_area_mrm_trace.rt.push_back(static_cast<double>(index) * 0.85);
        zero_area_mrm_trace.raw_intensity.push_back(value);
        zero_area_mrm_trace.baseline.push_back(0.0);
        zero_area_mrm_trace.intensity.push_back(value);
    }
    const auto zero_area_mrm_peaks = find_peaks(
        zero_area_mrm_trace, true, 5.0, 0.0, 0.0, 0.0, 120.0, 3.0);
    const auto actual_second_apex = std::find_if(zero_area_mrm_peaks.begin(), zero_area_mrm_peaks.end(),
        [](const Peak &peak) { return std::abs(peak.rt - 55.261) < 0.1; });
    const bool has_spurious_shoulder = std::any_of(zero_area_mrm_peaks.begin(), zero_area_mrm_peaks.end(),
        [](const Peak &peak) { return std::abs(peak.rt - 56.111) < 0.1 || peak.area <= 0.0; });
    if (actual_second_apex == zero_area_mrm_peaks.end() || actual_second_apex->area <= 0.0 || has_spurious_shoulder)
    {
        std::string details;
        for (const auto &peak : zero_area_mrm_peaks)
            details += " [apex=" + std::to_string(peak.rt) + "; start=" + std::to_string(peak.rt_start) +
                "; end=" + std::to_string(peak.rt_end) + "; area=" + std::to_string(peak.area) + "]";
        throw std::runtime_error("the Matrix shoulder was not anchored to its positive-area apex:" + details);
    }

    for (const auto &peaks : {gemcitabine_monotone_peaks, zero_area_mrm_peaks})
        for (const auto &peak : peaks)
            if (!(peak.rt_start < peak.rt && peak.rt < peak.rt_end))
                throw std::runtime_error("A reported apex lies outside its integration boundaries.");

    return 0;
}
