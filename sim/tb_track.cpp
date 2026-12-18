#include <chrono>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <iomanip>
#include <iostream>
#include <vector>

#include "Vtracker_channel.h"
#include "verilated.h"

#include "gnss_demodulator.hpp"
#include "gnss_parser.hpp"
#include "gnss_tracking.hpp"
#include "sim_types.hpp"

namespace {
int32_t sign_ext24(uint32_t val) {
    if (val & 0x800000)
        return static_cast<int32_t>(val | 0xFF000000);
    return static_cast<int32_t>(val);
}
} // namespace

std::vector<TrackingRecord> run_tracking(const std::vector<uint8_t> &adc_data,
                                         const AcqResult &acq) {
    VerilatedContext ctx;
    Vtracker_channel dut(&ctx);

    const float coarse_doppler_hz = static_cast<float>(acq.best_doppler_hz);
    uint32_t coarse_shift_bins = acq.best_shift_bins;

    // Компенсируем конвейерную задержку модуля БПФ в Vtop_acqu (~100 тактов)
    if (coarse_shift_bins >= 100) {
        coarse_shift_bins -= 100;
    } else {
        coarse_shift_bins = 0; // Защита от underflow
    }

    // Переводим бины из сетки 4096 (Acquisition) в отсчеты АЦП 38192 (Tracking)
    const int code_shift_adc =
        static_cast<int>(std::round(coarse_shift_bins * (38192.0 / 4096.0)));

    std::cout << "--- Initialization ---\n"
              << "Coarse Doppler      : " << coarse_doppler_hz << " Hz\n"
              << "Compensated FFT bins: " << coarse_shift_bins << "\n"
              << "ADC Start Offset    : " << code_shift_adc << " samples\n";

    const float F_SYS = 38192000.0f;
    const float F_IF = 9548000.0f;

    dut.rst = 1;
    dut.clk = 0;
    dut.eval();
    dut.clk = 1;
    dut.eval();
    dut.rst = 0;

    const double hz_to_nco = 4294967296.0 / F_SYS;
    dut.carrier_phase_step = static_cast<uint32_t>(
        std::round((F_IF + coarse_doppler_hz) * hz_to_nco));
    dut.carrier_phase_adjust = 0;

    dut.code_phase_step = 115043767;
    dut.code_phase_adjust = 0;

    dut.s1 = 2;
    dut.s2 = 6;

    TrackingChannelController controller(F_SYS, 15.0f, 20.0f, 0.001f);
    NavDataDemodulator demodulator;
    NavDataParser parser;

    std::vector<TrackingRecord> records;
    if (adc_data.size() > static_cast<size_t>(code_shift_adc)) {
        records.reserve((adc_data.size() - code_shift_adc) / 38192 + 1);
    }

    uint32_t ms_counter = 0;
    uint64_t processed_samples = 0;

    std::cout << "=== Starting CLOSED-LOOP Simulation ===" << std::endl;

    const auto simulation_start = std::chrono::steady_clock::now();
    const std::clock_t cpu_start = std::clock();

    for (size_t adc_idx = static_cast<size_t>(code_shift_adc);
         adc_idx < adc_data.size(); ++adc_idx) {
        processed_samples++;

        dut.adc_data_in = adc_data[adc_idx];

        dut.clk = 0;
        dut.eval();
        dut.clk = 1;
        dut.eval();

        if (dut.dump_valid) {
            ms_counter++;

            const int32_t i_e = sign_ext24(dut.acc_i_e);
            const int32_t q_e = sign_ext24(dut.acc_q_e);
            const int32_t i_p = sign_ext24(dut.acc_i_p);
            const int32_t q_p = sign_ext24(dut.acc_q_p);
            const int32_t i_l = sign_ext24(dut.acc_i_l);
            const int32_t q_l = sign_ext24(dut.acc_q_l);

            TrackingResponse response =
                controller.process_sample(i_e, q_e, i_p, q_p, i_l, q_l);

            const bool is_locked =
                (controller.get_state() == STATE_EKF_TRACKING);
            if (demodulator.process_ms(i_p, is_locked)) {
                const uint32_t new_word = demodulator.get_latest_word();
                parser.process_word(new_word);
            }

            dut.carrier_phase_adjust = response.carrier_nco_adjust;
            dut.code_phase_adjust = response.code_nco_adjust;

            TrackingRecord rec;
            rec.time_ms = ms_counter;
            rec.i_p = i_p;
            rec.q_p = q_p;
            rec.state = static_cast<int32_t>(controller.get_state());
            rec.fine_tune_hz = controller.get_fine_tune_hz();
            rec.nco_adjust_reg = response.carrier_nco_adjust;
            rec.fine_tune_code_hz = response.fine_tune_code_hz;
            rec.code_adjust_reg = response.code_nco_adjust;

            records.push_back(rec);

            if (ms_counter % 100 == 0) {
                std::cout << "ms: " << ms_counter << " | State: " << rec.state
                          << " | I_P: " << i_p << "\t Q_P: " << q_p
                          << " | Tune: " << rec.fine_tune_hz << " Hz\n";
            }
        }
    }

    const std::clock_t cpu_end = std::clock();
    const auto simulation_end = std::chrono::steady_clock::now();
    dut.final();

    demodulator.print_words();

    const double simulation_seconds =
        std::chrono::duration<double>(simulation_end - simulation_start)
            .count();
    const double simulated_seconds = processed_samples / F_SYS;
    const double samples_per_second =
        simulation_seconds > 0.0 ? processed_samples / simulation_seconds : 0.0;

    std::cout << std::fixed << std::setprecision(3);
    std::cout << "\n=== Tracking Performance ===\n"
              << "ADC samples processed : " << processed_samples << "\n"
              << "Correlation dumps     : " << ms_counter << "\n"
              << "Simulated duration    : " << simulated_seconds << " s\n"
              << "Tracking loop time    : " << simulation_seconds << " s\n"
              << "Processing throughput : " << samples_per_second / 1e6
              << " MSamples/s\n"
              << "Real-time factor      : "
              << (simulation_seconds > 0.0
                      ? simulated_seconds / simulation_seconds
                      : 0.0)
              << "x\n"
              << "Tracking output       : "
              << records.size() * sizeof(TrackingRecord) << " bytes\n";
    if (cpu_start != static_cast<std::clock_t>(-1) &&
        cpu_end != static_cast<std::clock_t>(-1)) {
        std::cout << "CPU time              : "
                  << static_cast<double>(cpu_end - cpu_start) / CLOCKS_PER_SEC
                  << " s\n";
    }

    return records;
}
