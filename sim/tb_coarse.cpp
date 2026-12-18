#include "Vtop_acqu.h"
#include "detector_cfar.hpp"
#include <chrono>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <vector>
#include <verilated.h>

#if defined(__APPLE__) || defined(__linux__)
#include <sys/resource.h>
#endif

namespace {
constexpr int DOPPLER_MIN_HZ = -50000;
constexpr int DOPPLER_MAX_HZ = 50000;
constexpr int DOPPLER_STEP_HZ = 500;
constexpr size_t FFT_SIZE = 4096;
constexpr size_t DOPPLER_HYPOTHESES =
    (DOPPLER_MAX_HZ - DOPPLER_MIN_HZ) / DOPPLER_STEP_HZ + 1;
constexpr double ADC_SAMPLE_RATE_HZ = 38192000.0;

void reset_dut(Vtop_acqu *top) {
    top->clk = 0;
    top->rst = 1;
    top->adc_input = 0;
    top->phase_step = 0x40000000;
    top->start_capture = 0;
    top->doppler_step = 0;
    top->fft_gold_code_re = 0;
    top->fft_gold_code_im = 0;
    top->eval();
    for (int cycle = 0; cycle < 10; ++cycle) {
        top->clk = 0;
        top->eval();
        top->clk = 1;
        top->eval();
    }
    top->clk = 0;
    top->rst = 0;
    top->eval();
}

void print_peak_rss() {
#if defined(__APPLE__) || defined(__linux__)
    struct rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
#if defined(__APPLE__)
        const double peak_rss_mb = usage.ru_maxrss / (1024.0 * 1024.0);
#else
        const double peak_rss_mb = usage.ru_maxrss / 1024.0;
#endif
        std::cout << "Peak resident memory : " << peak_rss_mb << " MB\n";
        return;
    }
#endif
    std::cout << "Peak resident memory : unavailable\n";
}
} // namespace

inline int sign_ext_28(uint32_t v) {
    return (v & 0x08000000) ? (v | 0xF0000000) : v;
}
inline int sign_ext_18(uint32_t v) {
    return (v & 0x00020000) ? (v | 0xFFFC0000) : v;
}

int32_t calc_doppler_step(int hz) {
    return static_cast<int32_t>(hz * 4294967296.0 / 3819200.0);
}

int main(int argc, char **argv) {
    const auto total_start = std::chrono::steady_clock::now();
    Verilated::commandArgs(argc, argv);
    Vtop_acqu *top = new Vtop_acqu;

    std::ifstream in_file("bin/gps_if_signal.bin",
                          std::ios::binary | std::ios::ate);
    if (!in_file.is_open()) {
        std::cerr << "Error: Cannot open gps_if_signal.bin." << std::endl;
        return 1;
    }

    const auto load_start = std::chrono::steady_clock::now();
    std::streamsize file_size = in_file.tellg();

    in_file.seekg(0, std::ios::beg);

    std::vector<uint8_t> adc_data(file_size);
    std::cout << "Loading binary ADC data into memory..." << std::endl;

    if (in_file.read(reinterpret_cast<char *>(adc_data.data()), file_size)) {
        std::cout << "Loaded " << file_size << " samples successfully."
                  << std::endl;
    } else {
        std::cerr << "Error: Failed to read the binary file." << std::endl;
        return 1;
    }
    in_file.close();
    const auto load_end = std::chrono::steady_clock::now();

    std::vector<int32_t> fft_re, fft_im, mix_re, mix_im;
    std::vector<uint64_t> power_2d;

    fft_re.reserve(FFT_SIZE);
    fft_im.reserve(FFT_SIZE);
    mix_re.reserve(FFT_SIZE);
    mix_im.reserve(FFT_SIZE);
    power_2d.reserve(DOPPLER_HYPOTHESES * FFT_SIZE);

    std::vector<int> dopplers;
    dopplers.reserve(DOPPLER_HYPOTHESES);
    for (int d = DOPPLER_MIN_HZ; d <= DOPPLER_MAX_HZ; d += DOPPLER_STEP_HZ) {
        dopplers.push_back(d);
    }

    std::cout << "Starting 2D Doppler Search: -50 kHz to +50 kHz ("
              << dopplers.size() << " hypotheses)..." << std::endl;

    bool global_signal_found = false;
    int best_doppler = 0;
    uint32_t best_shift = 0;
    uint64_t best_power = 0;
    double best_snr = 0.0;
    uint64_t best_threshold = 0;
    uint64_t processed_samples = 0;

    const auto search_start = std::chrono::steady_clock::now();
    const std::clock_t cpu_start = std::clock();
    for (int doppler_hz : dopplers) {
        reset_dut(top);
        top->doppler_step = calc_doppler_step(doppler_hz);

        size_t adc_idx = 0;
        int points_collected = 0;
        top->start_capture = 1;
        top->clk = 0;
        top->eval();
        top->clk = 1;
        top->eval();
        top->start_capture = 0;

        while (!Verilated::gotFinish() && points_collected < FFT_SIZE) {
            top->clk = 0;
            top->adc_input =
                (adc_idx < adc_data.size()) ? adc_data[adc_idx++] : 0;
            top->eval();
            top->clk = 1;
            top->eval();

            if (doppler_hz == 0) {
                if (top->fft_ready && fft_re.size() < FFT_SIZE) {
                    fft_re.push_back(sign_ext_28(top->fft_out_re));
                    fft_im.push_back(sign_ext_28(top->fft_out_im));
                }
                if (top->mix_out_valid && mix_re.size() < FFT_SIZE) {
                    mix_re.push_back(sign_ext_18(top->mix_out_re));
                    mix_im.push_back(sign_ext_18(top->mix_out_im));
                }
            }

            if (top->peak_ready) {
                power_2d.push_back(top->power_out);
                points_collected++;
            }
        }

        processed_samples += adc_idx;
        std::vector<uint64_t> current_frame(power_2d.end() - FFT_SIZE,
                                            power_2d.end());
        DetectionResult det = apply_neyman_pearson(current_frame, 1e-5);

        std::cout << "  Doppler " << doppler_hz << " Hz -> Done." << std::endl;

        if (det.signal_found && det.max_power > best_power) {
            best_power = det.max_power;
            best_doppler = doppler_hz;
            best_shift = det.peak_index;
            best_snr = det.snr_db;
            best_threshold = det.threshold;
            global_signal_found = true;
        }
    }
    std::cout << "\n=======================================================\n";
    if (global_signal_found) {
        std::cout << ">>> СИГНАЛ ОБНАРУЖЕН (Критерий Неймана-Пирсона) <<<\n";
        std::cout << " Найденный Доплер : " << best_doppler << " Гц\n";
        std::cout << " Сдвиг кода       : " << best_shift << " отсчетов\n";
        std::cout << " Мощность пика    : " << best_power << "\n";
        std::cout << " Порог CFAR       : " << best_threshold << "\n";
        std::cout << " Оценка SNR       : " << best_snr << " dB\n";
    } else {
        std::cout << ">>> РЕЗУЛЬТАТЫ ПОИСКА <<<\n";
        std::cout
            << " Сигнал НЕ обнаружен в эфире (максимумы не пробили порог).\n";
    }
    std::cout << "=======================================================\n\n";

    std::cout << "Saving raw binary data..." << std::endl;

    std::ofstream p_file("bin/power_2d.bin", std::ios::binary);
    p_file.write(reinterpret_cast<const char *>(power_2d.data()),
                 power_2d.size() * sizeof(uint64_t));
    p_file.close();

    std::ofstream s_file("bin/spectra.bin", std::ios::binary);
    s_file.write(reinterpret_cast<const char *>(fft_re.data()),
                 fft_re.size() * sizeof(int32_t));
    s_file.write(reinterpret_cast<const char *>(fft_im.data()),
                 fft_im.size() * sizeof(int32_t));
    s_file.write(reinterpret_cast<const char *>(mix_re.data()),
                 mix_re.size() * sizeof(int32_t));
    s_file.write(reinterpret_cast<const char *>(mix_im.data()),
                 mix_im.size() * sizeof(int32_t));
    s_file.close();

    const std::clock_t cpu_end = std::clock();
    const auto search_end = std::chrono::steady_clock::now();
    delete top;

    const auto total_end = std::chrono::steady_clock::now();
    const double load_seconds =
        std::chrono::duration<double>(load_end - load_start).count();
    const double search_seconds =
        std::chrono::duration<double>(search_end - search_start).count();
    const double total_seconds =
        std::chrono::duration<double>(total_end - total_start).count();
    const double simulated_seconds = processed_samples / ADC_SAMPLE_RATE_HZ;
    const double samples_per_second =
        search_seconds > 0.0 ? processed_samples / search_seconds : 0.0;
    const uint64_t output_bytes =
        power_2d.size() * sizeof(uint64_t) +
        (fft_re.size() + fft_im.size() + mix_re.size() + mix_im.size()) *
            sizeof(int32_t);

    std::cout << std::fixed << std::setprecision(3);
    std::cout << "\n=== Coarse Acquisition Performance ===\n"
              << "Doppler hypotheses    : " << dopplers.size() << "\n"
              << "ADC samples processed : " << processed_samples << "\n"
              << "Simulated duration    : " << simulated_seconds << " s\n"
              << "Signal load time      : " << load_seconds << " s\n"
              << "Search time           : " << search_seconds << " s\n"
              << "Time per hypothesis   : "
              << (dopplers.empty() ? 0.0
                                   : search_seconds * 1000.0 / dopplers.size())
              << " ms\n"
              << "Total process time    : " << total_seconds << " s\n"
              << "Processing throughput : " << samples_per_second / 1e6
              << " MSamples/s\n"
              << "Real-time factor      : "
              << (search_seconds > 0.0 ? simulated_seconds / search_seconds
                                       : 0.0)
              << "x\n"
              << "Output data            : " << output_bytes << " bytes\n";
    if (cpu_start != static_cast<std::clock_t>(-1) &&
        cpu_end != static_cast<std::clock_t>(-1)) {
        std::cout << "CPU time              : "
                  << static_cast<double>(cpu_end - cpu_start) / CLOCKS_PER_SEC
                  << " s\n";
    }
    print_peak_rss();
    std::cout << "Simulation finished successfully!" << std::endl;
    return 0;
}
