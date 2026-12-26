//
//  dsp.hpp
//  butt
//
//  Created by Melchor Garau Madrigal on 16/2/16.
//  Copyright © 2016 Daniel Nöthen. All rights reserved.
//

#ifndef dsp_hpp
#define dsp_hpp

#include <stdint.h>
#include <pthread.h>

#define EQ_BAND_COUNT (13)
/* Steep linear-phase FIR lowpass: 1025 taps, Kaiser window (beta ~10,
   ~100 dB stopband). At 48 kHz the transition from -1 dB to -100 dB is
   about 200 Hz wide around the selected cutoff, independent of the cutoff. */
#define LOWPASS_TAPS (1025)

class DSPEffects {
private:
    double eq_acoustic[EQ_BAND_COUNT] = {5, 5, 4, 1.5, 2.5, 2, 3.5, 4, 3.5, 0, 2.5, 0, 0};
    double eq_bass_booster[EQ_BAND_COUNT] = {6, 4, 3.5, 3, 2, 0, 0, 0, 0, 0, 0, 0, 0};
    double eq_bass_reducer[EQ_BAND_COUNT] = {-6, -4, -3.5, -3, -2, 0, 0, 0, 0, 0, 0, 0, 0};
    double eq_classical[EQ_BAND_COUNT] = {4.5, 3.5, 3, 3, -2, -2, 0, 2.5, 3, 0, 3.5, 0, 0};
    double eq_dance[EQ_BAND_COUNT] = {3.5, 6.5, 5, 0, 2.5, 3.5, 6, 4.5, 4, 0, 0, 0, 0};
    double eq_deep[EQ_BAND_COUNT] = {5, 3.5, 2, 1, 3, 3, 2, -2.5, -3.5, 0, 4, 0, 0};
    double eq_electronic[EQ_BAND_COUNT] = {4, 3.8, 2, 0, -2.5, 2.5, 2.5, 2, 4, 0, 4.5, 0, 0};
    double eq_hiphop[EQ_BAND_COUNT] = {5, 4, 2, 3, -1, -1, 2, -0.5, 2.5, 0, 3, 0, 0};
    double eq_jazz[EQ_BAND_COUNT] = {4, 3, 2, 2.5, -2, -2, 0, 2, 3, 0, 3.5, 0, 0};
    double eq_latin[EQ_BAND_COUNT] = {4, 3, 0, 0, -2, -2, -2, 0, 3, 0, 4, 0, 0};
    double eq_loudness[EQ_BAND_COUNT] = {6.5, 4, 0, 0, -2, 0, -1, -5, 5, 0, 1.5, 0, 0};
    double eq_lounge[EQ_BAND_COUNT] = {-3, -2, 0, 1.5, 4, 3, 0, -1.5, 2, 0, 1, 0, 0};
    double eq_piano[EQ_BAND_COUNT] = {3, 2.5, 0, 3, 3, 2, 3.5, 4, 3, 0, 3.5, 0, 0};
    double eq_pop[EQ_BAND_COUNT] = {-1.5, -1, 0, 2.5, 4, 4, 2.5, 0, -1.5, 0, -2, 0, 0};
    double eq_r_n_b[EQ_BAND_COUNT] = {3, 7.5, 6, 2, -2.5, -2, 2.8, 2.9, 3, 0, 3.5, 0, 0};
    double eq_rock[EQ_BAND_COUNT] = {5.5, 4, 3, 2, -0.5, -1, 1, 2.5, 3.5, 0, 4, 0, 0};
    double eq_small_speakers[EQ_BAND_COUNT] = {6, 4, 3.5, 3, 2, 0, -2, -3, -3.5, 0, -4, 0, 0};
    double eq_speech[EQ_BAND_COUNT] = {-3.5, -0.5, 0, 0.5, 3.5, 4.5, 4.5, 4, 3, 0, 0, 0, 0};
    double eq_treble_booster[EQ_BAND_COUNT] = {0, 0, 0, 0, 0, 2, 3, 3.5, 4, 0, 5.5, 0, 0};
    double eq_trebles_reducer[EQ_BAND_COUNT] = {0, 0, 0, 0, 0, -2, -3, -3.5, -4, 0, -5.5, 0, 0};
    double eq_vocal_booster[EQ_BAND_COUNT] = {-2, -3, -3, 2, 4, 4, 3.5, 2, 0, 0, -2, 0, 0};
    
    
    double eq_freqs[EQ_BAND_COUNT] = {32, 64, 125, 250, 500, 1000, 2000, 4000, 8000, 12000, 16000, 20000, 24000};


    uint32_t dsp_size;
    uint32_t samplerate;
	uint8_t chans;
    class Biquad *eq_bands_left[EQ_BAND_COUNT];
    class Biquad *eq_bands_right[EQ_BAND_COUNT];
    pthread_mutex_t eq_mutex;
    float lowpass_coeff[LOWPASS_TAPS];
    float lowpass_buf_left[LOWPASS_TAPS * 2];
    float lowpass_buf_right[LOWPASS_TAPS * 2];
    int lowpass_pos;
    double lowpass_applied_freq = 0.0;
    uint32_t lowpass_applied_sr = 0;
    void updateLowpass(double freq);
    
    
	float attack_const, release_const, lowpass_const;
	float prev_power = 1.0;
	float prev_gain_dB = 0.0;
	
	void compress(float *audio_buf);

public:
    DSPEffects(uint32_t frames, uint8_t channels, uint32_t sampleRate);
    ~DSPEffects();
    
    uint32_t eq_band_count = EQ_BAND_COUNT;
    int eq_active;
    int drc_active;
    bool is_compressing;
    bool hasToProcessSamples();
    void loadEQPreset(const char *preset);
    void setEQband(int band, double gain_val);
    double getEQband(int band);
    double getEQbandFromPreset(int band, const char* preset);


    void processSamples(float* audio_buf);
    void reset_compressor();
};

#endif /* dsp_hpp */
