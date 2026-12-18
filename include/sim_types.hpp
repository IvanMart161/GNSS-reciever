#pragma once
#include <cstdint>
#include <vector>

struct AcqResult {
    bool detected = false;
    int best_doppler_hz = 0;
    uint32_t best_shift_bins = 0;
    uint64_t best_power = 0;
    uint64_t best_threshold = 0;
    double best_snr_db = 0.0;
};

#pragma pack(push, 1)
struct TrackingRecord {
    uint32_t time_ms;
    int32_t i_p;
    int32_t q_p;
    int32_t state;
    float fine_tune_hz;
    int32_t nco_adjust_reg;
    float fine_tune_code_hz;
    int32_t code_adjust_reg;
};
#pragma pack(pop)

AcqResult run_coarse_acquisition(const std::vector<uint8_t> &adc_data);
std::vector<TrackingRecord> run_tracking(const std::vector<uint8_t> &adc_data,
                                         const AcqResult &acq);
