#include "sim_types.hpp"
#include <chrono>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <vector>

#if defined(__APPLE__) || defined(__linux__)
#include <sys/resource.h>
#endif

namespace {
void print_peak_rss() {
#if defined(__APPLE__) || defined(__linux__)
    struct rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
#if defined(__APPLE__)
        const double peak_rss_mb = usage.ru_maxrss / (1024.0 * 1024.0);
#else
        const double peak_rss_mb = usage.ru_maxrss / 1024.0;
#endif
        std::cout << "Peak resident memory  : " << peak_rss_mb << " MB\n";
        return;
    }
#endif
    std::cout << "Peak resident memory  : unavailable\n";
}
} // namespace

int main() {
    const auto total_start = std::chrono::steady_clock::now();

    // 1. Однократная загрузка входного сигнала АЦП в оперативную память
    std::ifstream in_file("bin/gps_if_signal.bin",
                          std::ios::binary | std::ios::ate);
    if (!in_file.is_open()) {
        std::cerr << "Error: Cannot open bin/gps_if_signal.bin\n";
        return 1;
    }

    const auto load_start = std::chrono::steady_clock::now();
    const std::streamsize file_size = in_file.tellg();
    in_file.seekg(0, std::ios::beg);

    std::vector<uint8_t> adc_data(file_size);
    if (!in_file.read(reinterpret_cast<char *>(adc_data.data()), file_size)) {
        std::cerr << "Error: Failed to read bin/gps_if_signal.bin\n";
        return 1;
    }
    in_file.close();
    const auto load_end = std::chrono::steady_clock::now();

    std::cout << "Loaded " << file_size << " ADC samples.\n";

    // 2. Первичный поиск (Coarse Acquisition)
    const AcqResult acq = run_coarse_acquisition(adc_data);
    if (!acq.detected) {
        std::cout << "Signal not detected. Stopping.\n";
        return 0;
    }

    // 3. Слежение (Tracking) — передача параметров напрямую через ОЗУ
    const std::vector<TrackingRecord> track_log = run_tracking(adc_data, acq);

    // 4. Временная запись результатов слежения для графиков
    std::ofstream bin_file("bin/tracking_results.bin", std::ios::binary);
    if (!bin_file.is_open()) {
        std::cerr << "Error: Cannot create bin/tracking_results.bin\n";
        return 1;
    }
    bin_file.write(reinterpret_cast<const char *>(track_log.data()),
                   track_log.size() * sizeof(TrackingRecord));
    bin_file.close();

    const auto total_end = std::chrono::steady_clock::now();
    const double load_seconds =
        std::chrono::duration<double>(load_end - load_start).count();
    const double total_seconds =
        std::chrono::duration<double>(total_end - total_start).count();

    std::cout << std::fixed << std::setprecision(3);
    std::cout << "\n=== Total Pipeline Summary ===\n"
              << "Signal load time      : " << load_seconds << " s\n"
              << "Total pipeline time   : " << total_seconds << " s\n";
    print_peak_rss();

    return 0;
}
