#pragma once

#include "ofMain.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <random>
#include <string>
#include <vector>

namespace ProceduralSfx {

static constexpr uint32_t kSampleRate = 44100;
static constexpr float kPi = 3.14159265358979323846f;
static constexpr float kTwoPi = 6.28318530717958647692f;

inline bool writeWav16PCM(const std::string & relPath, const std::vector<float> & samples, uint16_t numChannels = 1, uint32_t sampleRate = kSampleRate) {
	if (samples.empty() || numChannels == 0 || sampleRate == 0) return false;
	std::string fullPath = ofToDataPath(relPath, true);
	try {
		std::filesystem::create_directories(std::filesystem::path(fullPath).parent_path());
	} catch (...) { }

	std::ofstream ofs(fullPath, std::ios::binary | std::ios::trunc);
	if (!ofs.is_open()) return false;

	uint32_t dataBytes = (uint32_t)(samples.size() * sizeof(int16_t));
	uint32_t riffSize = 36u + dataBytes;
	uint16_t audioFmt = 1;
	uint32_t fmtSize = 16;
	uint16_t bitsPerSample = 16;
	uint16_t blockAlign = numChannels * 2;
	uint32_t byteRate = sampleRate * blockAlign;

	auto writeU16 = [&](uint16_t v) {
		unsigned char b[2] = { (unsigned char)(v & 0xFF), (unsigned char)((v >> 8) & 0xFF) };
		ofs.write((const char *)b, 2);
	};
	auto writeU32 = [&](uint32_t v) {
		unsigned char b[4] = { (unsigned char)(v & 0xFF), (unsigned char)((v >> 8) & 0xFF), (unsigned char)((v >> 16) & 0xFF), (unsigned char)((v >> 24) & 0xFF) };
		ofs.write((const char *)b, 4);
	};

	ofs.write("RIFF", 4);
	writeU32(riffSize);
	ofs.write("WAVE", 4);
	ofs.write("fmt ", 4);
	writeU32(fmtSize);
	writeU16(audioFmt);
	writeU16(numChannels);
	writeU32(sampleRate);
	writeU32(byteRate);
	writeU16(blockAlign);
	writeU16(bitsPerSample);
	ofs.write("data", 4);
	writeU32(dataBytes);

	std::vector<int16_t> pcm(samples.size());
	for (size_t i = 0; i < samples.size(); ++i) {
		float clamped = std::clamp(samples[i], -1.0f, 1.0f);
		pcm[i] = (int16_t)std::round(clamped * 32767.0f);
	}
	ofs.write((const char *)pcm.data(), dataBytes);
	return ofs.good();
}

// ============================================================================
// RETRO 16-BIT / PIXEL DSP CORE
// ============================================================================

inline float wrap01(float p) {
	p -= std::floor(p);
	return p;
}

// Classic 15-bit / 7-bit tonal LFSR noise (SNES / GB / NES retro crunch)
struct LFSRNoise {
	uint16_t state = 0xACE1u;
	float held = 0.0f;
	float acc = 0.0f;

	void seed(uint32_t s) {
		state = (uint16_t)((s ^ 0xA5A5u) | 1u);
		held = 0.0f;
		acc = 0.0f;
	}

	float tick(bool tonal7Bit = false) {
		uint16_t bit = tonal7Bit
			? (uint16_t)((state ^ (state >> 1)) & 1u)
			: (uint16_t)((state ^ (state >> 1) ^ (state >> 3) ^ (state >> 12)) & 1u);
		state = tonal7Bit
			? (uint16_t)(((state >> 1) | (bit << 6)) & 0x7Fu)
			: (uint16_t)((state >> 1) | (bit << 14));
		if (state == 0) state = 1;
		return (state & 1u) ? 1.0f : -1.0f;
	}

	// Sample-and-hold stepped noise at a given clock frequency (Hz)
	float next(float clockHz = 18000.0f, bool tonal7Bit = false) {
		acc += std::clamp(clockHz, 80.0f, (float)kSampleRate) / (float)kSampleRate;
		if (acc >= 1.0f) {
			acc -= std::floor(acc);
			held = tick(tonal7Bit);
		}
		return held;
	}
};

// State-variable filter with stability clamp
struct SVFilter {
	float low = 0.0f;
	float band = 0.0f;
	void reset() { low = band = 0.0f; }
	// mode: 0 = LP, 1 = BP, 2 = HP
	float process(float in, float cutoffHz, float q = 0.7f, int mode = 0) {
		float f = 2.0f * std::sin(kPi * std::clamp(cutoffHz, 25.0f, 11500.0f) / (float)kSampleRate);
		f = std::min(f, 0.85f);
		float damp = std::clamp(q, 0.22f, 2.5f);
		low += f * band;
		float high = in - low - damp * band;
		band += f * high;
		// soft safety rail so resonant sweeps never blow up
		low = std::clamp(low, -4.0f, 4.0f);
		band = std::clamp(band, -4.0f, 4.0f);
		if (mode == 1) return band;
		if (mode == 2) return high;
		return low;
	}
};

struct OnePoleLP {
	float z = 0.0f;
	void reset() { z = 0.0f; }
	float process(float in, float cutoffHz) {
		float c = std::clamp(cutoffHz, 40.0f, (float)kSampleRate * 0.45f);
		float a = 1.0f - std::exp(-kTwoPi * c / (float)kSampleRate);
		z += a * (in - z);
		return z;
	}
};

// --- Retro Oscillators ---
inline float oscPulse(float p, float duty = 0.5f) {
	p = wrap01(p);
	return (p < duty) ? 1.0f : -1.0f;
}

// 4-bit stepped triangle (16 discrete steps - NES / GBA iconic warmth)
inline float oscTri4(float p) {
	p = wrap01(p);
	float t = (p < 0.5f) ? (p * 4.0f - 1.0f) : (3.0f - p * 4.0f);
	return std::round(t * 7.5f) / 7.5f;
}

// Crisp slightly quantized sawtooth
inline float oscSawQ(float p, float levels = 15.0f) {
	p = wrap01(p);
	float s = 2.0f * p - 1.0f;
	return std::round(s * levels) / levels;
}

// Hollow organ / flute wavetable (16-step interpolated slightly for warmth)
inline float oscOrgan(float p) {
	p = wrap01(p);
	float w = 0.62f * std::sin(kTwoPi * p)
			+ 0.28f * std::sin(kTwoPi * 2.0f * p)
			+ 0.16f * std::sin(kTwoPi * 3.0f * p)
			+ 0.08f * std::sin(kTwoPi * 4.0f * p);
	return std::round(w * 12.0f) / 12.0f;
}

inline float oscFm2(float carPhase01, float modPhase01, float index) {
	return std::sin(kTwoPi * carPhase01 + index * std::sin(kTwoPi * modPhase01));
}

inline void mixVoice(std::vector<float> & dst, float startSec, const std::vector<float> & src, float gain = 1.0f) {
	int offset = std::max(0, (int)(startSec * kSampleRate));
	for (size_t i = 0; i < src.size(); ++i) {
		size_t idx = (size_t)offset + i;
		if (idx < dst.size()) dst[idx] += src[i] * gain;
	}
}

// Rich damped multi-tap early reflections (retro SNES/GBA room feel, never flat duplicate echoes)
inline void addRetroRoom(std::vector<float> & buf, float sizeScale = 1.0f, float wet = 0.34f, float dampHz = 4200.0f) {
	if (buf.empty() || wet <= 0.001f) return;
	struct Tap { float sec; float gain; };
	static const Tap taps[] = {
		{ 0.019f, 0.52f },
		{ 0.037f, 0.40f },
		{ 0.061f, 0.30f },
		{ 0.097f, 0.22f },
		{ 0.143f, 0.15f }
	};
	std::vector<float> rev(buf.size(), 0.0f);
	for (const auto & tap : taps) {
		int d = std::max(1, (int)(tap.sec * sizeScale * kSampleRate));
		for (size_t i = d; i < buf.size(); ++i) {
			rev[i] += buf[i - d] * tap.gain;
		}
	}
	OnePoleLP lp;
	for (size_t i = 0; i < buf.size(); ++i) {
		buf[i] += lp.process(rev[i], dampHz) * wet;
	}
}

inline void addEchoTail(std::vector<float> & buf, float delaySec, float feedback, float wet, float dampHz = 3800.0f) {
	if (buf.empty()) return;
	int d = std::max(1, (int)(delaySec * kSampleRate));
	std::vector<float> tail(buf.size(), 0.0f);
	OnePoleLP lp;
	for (size_t i = d; i < buf.size(); ++i) {
		float fed = buf[i - d] + tail[i - d] * feedback;
		tail[i] = lp.process(fed, dampHz);
	}
	for (size_t i = 0; i < buf.size(); ++i) {
		buf[i] += tail[i] * wet;
	}
}

// Controlled sample-rate hold + bit quantization + gentle SNES DAC low-pass
inline void applyPixelCrunch(std::vector<float> & buf, int holdSamples = 2, int bits = 9, float crushMix = 0.55f, float postLpHz = 9500.0f) {
	if (buf.empty()) return;
	holdSamples = std::max(1, holdSamples);
	float qLevels = std::pow(2.0f, (float)std::clamp(bits, 4, 15)) * 0.5f;
	float held = 0.0f;
	OnePoleLP lp;
	for (size_t i = 0; i < buf.size(); ++i) {
		if ((int)(i % holdSamples) == 0) {
			float s = std::clamp(buf[i], -1.5f, 1.5f);
			held = std::round(s * qLevels) / qLevels;
		}
		float mixed = buf[i] * (1.0f - crushMix) + held * crushMix;
		if (postLpHz > 0.0f) mixed = lp.process(mixed, postLpHz);
		buf[i] = mixed;
	}
}

// Master finalizer: removes DC, applies tasteful pixel texture, soft-saturates, normalizes
inline void finalizeRetro(std::vector<float> & buf, float peakTarget = 0.86f, float fadeInSec = 0.002f, float fadeOutSec = 0.014f,
                          int holdSamples = 2, int bits = 10, float crushMix = 0.52f, float postLpHz = 10500.0f) {
	if (buf.empty()) return;
	int n = (int)buf.size();

	// Remove DC offset
	double mean = 0.0;
	for (float s : buf) mean += s;
	mean /= (double)n;
	for (float & s : buf) s -= (float)mean;

	// Normalize before crush so bit-depth engages consistently
	float preMax = 0.0001f;
	for (float s : buf) preMax = std::max(preMax, std::abs(s));
	float preGain = 0.92f / preMax;
	for (float & s : buf) s *= preGain;

	// Pixel character pass
	applyPixelCrunch(buf, holdSamples, bits, crushMix, postLpHz);

	// Clean edges
	int fadeIn = std::min(n / 4, std::max(1, (int)(fadeInSec * kSampleRate)));
	int fadeOut = std::min(n / 3, std::max(1, (int)(fadeOutSec * kSampleRate)));
	for (int i = 0; i < fadeIn; ++i)
		buf[i] *= (float)i / (float)fadeIn;
	for (int i = 0; i < fadeOut; ++i)
		buf[n - 1 - i] *= (float)i / (float)fadeOut;

	// Final warm saturation & peak match
	float maxVal = 0.0001f;
	for (float s : buf) maxVal = std::max(maxVal, std::abs(s));
	float gain = peakTarget / maxVal;
	for (float & s : buf)
		s = std::tanh(s * gain * 1.18f) / std::tanh(1.18f);
}

// Legacy alias kept concise for readability
inline void finalizeBuffer(std::vector<float> & buf, float peakTarget = 0.85f, float fadeInSec = 0.002f, float fadeOutSec = 0.015f) {
	finalizeRetro(buf, peakTarget, fadeInSec, fadeOutSec, 2, 10, 0.50f, 10000.0f);
}

// ============================================================================
// CRAFTED MULTI-LAYERED RETRO SOUND BUILDERS
// ============================================================================

// 16-bit FM crystal/harp/bell with attack click & subtle pulse shimmer
inline std::vector<float> makeRetroBell(float freqHz, float durSec, float decayRate,
                                        float fmRatio = 2.0f, float fmIdx = 1.6f, float fmDecay = 12.0f,
                                        float dutyMix = 0.22f, float vibDepth = 0.004f, float vibRate = 6.2f) {
	int n = std::max(1, (int)(durSec * kSampleRate));
	std::vector<float> out(n, 0.0f);
	float cp = 0.0f, mp = 0.0f, pp = 0.0f;
	LFSRNoise click; click.seed((uint32_t)(freqHz * 17.0f));
	for (int i = 0; i < n; ++i) {
		float t = (float)i / kSampleRate;
		float vib = (t > 0.06f) ? (std::sin(kTwoPi * vibRate * t) * vibDepth * std::min(1.0f, (t - 0.06f) / 0.08f)) : 0.0f;
		float f = freqHz * (1.0f + vib);
		cp += f / kSampleRate;
		mp += (f * fmRatio) / kSampleRate;
		pp += (f * 1.003f) / kSampleRate;
		float env = std::exp(-t * decayRate) * std::min(1.0f, t / 0.0035f);
		float idx = fmIdx * std::exp(-t * fmDecay);
		float fm = oscFm2(cp, mp, idx);
		float pulse = oscPulse(pp, 0.25f) * std::exp(-t * (decayRate * 1.45f));
		float transient = (t < 0.009f) ? (click.next(14000.0f) * (1.0f - t / 0.009f) * 0.22f) : 0.0f;
		out[i] = (fm * (1.0f - dutyMix) + pulse * dutyMix) * env + transient;
	}
	return out;
}

// Woody/bone tactile percussion (dice, steps, UI clicks, tome knocks)
inline std::vector<float> makeWoodTap(float startHz, float endHz, float durSec, float decayRate,
                                      float resHz, float gritAmt, uint32_t seed) {
	int n = std::max(1, (int)(durSec * kSampleRate));
	std::vector<float> out(n, 0.0f);
	LFSRNoise nGen; nGen.seed(seed);
	SVFilter bp, lp;
	float p = 0.0f, mp = 0.0f;
	for (int i = 0; i < n; ++i) {
		float t = (float)i / kSampleRate;
		float u = std::min(1.0f, t / std::max(0.008f, durSec * 0.35f));
		float f = startHz + (endHz - startHz) * std::pow(u, 0.55f);
		p += f / kSampleRate;
		mp += (f * 2.76f) / kSampleRate;
		float body = (oscTri4(p) * 0.65f + oscFm2(p, mp, 0.9f * std::exp(-t * 48.0f)) * 0.35f) * std::exp(-t * decayRate);
		float rawN = nGen.next(9000.0f + resHz * 2.5f);
		float knock = bp.process(rawN, resHz, 0.42f, 1) * std::exp(-t * decayRate * 2.1f);
		float gravel = lp.process(nGen.next(6500.0f), resHz * 0.8f, 0.9f, 0) * std::exp(-t * decayRate * 1.4f);
		out[i] = body + (knock * 0.72f + gravel * 0.42f) * gritAmt;
	}
	return out;
}

// Meaty 16-bit impact punch: stepped tri sub + FM grit + LFSR slap
inline std::vector<float> makeRetroPunch(float startHz, float endHz, float sweepSec, float durSec,
                                         float decayRate, float noiseAmt, uint32_t seed, float grit = 0.55f) {
	int n = std::max(1, (int)(durSec * kSampleRate));
	std::vector<float> out(n, 0.0f);
	LFSRNoise nGen; nGen.seed(seed);
	SVFilter lp, bp;
	float p = 0.0f, mp = 0.0f;
	for (int i = 0; i < n; ++i) {
		float t = (float)i / kSampleRate;
		float u = std::min(1.0f, t / std::max(0.002f, sweepSec));
		float f = startHz + (endHz - startHz) * std::pow(u, 0.48f);
		p += f / kSampleRate;
		mp += (f * 1.414f) / kSampleRate;
		float sub = oscTri4(p) * std::exp(-t * decayRate);
		float crunch = oscFm2(p, mp, 2.2f * std::exp(-t * (decayRate * 1.8f))) * grit * std::exp(-t * (decayRate * 1.5f));
		float slap = bp.process(nGen.next(11000.0f), 1900.0f * (1.0f - 0.55f * u) + 320.0f, 0.55f, 1) * std::exp(-t * (decayRate * 2.6f));
		float dust = lp.process(nGen.next(5500.0f), 780.0f * (1.0f - 0.5f * u) + 140.0f, 0.8f, 0) * std::exp(-t * (decayRate * 1.4f));
		out[i] = sub * 0.85f + crunch * 0.45f + (slap * 0.80f + dust * 0.45f) * noiseAmt;
	}
	return out;
}

// Inharmonic FM steel/bronze/iron clang (weapons, shields, keys, anvil)
inline std::vector<float> makeMetalClang(float baseFreq, float durSec, float decayRate, float strikeAmt, uint32_t seed) {
	int n = std::max(1, (int)(durSec * kSampleRate));
	std::vector<float> out(n, 0.0f);
	LFSRNoise nGen; nGen.seed(seed);
	SVFilter hp;
	float p1 = 0, m1 = 0, p2 = 0, m2 = 0;
	for (int i = 0; i < n; ++i) {
		float t = (float)i / kSampleRate;
		p1 += baseFreq / kSampleRate;
		m1 += (baseFreq * 2.756f) / kSampleRate;
		p2 += (baseFreq * 1.512f) / kSampleRate;
		m2 += (baseFreq * 4.07f) / kSampleRate;
		float idx1 = 3.2f * std::exp(-t * decayRate * 1.5f) + 0.35f;
		float idx2 = 2.4f * std::exp(-t * decayRate * 2.1f);
		float ring1 = oscFm2(p1, m1, idx1) * std::exp(-t * decayRate);
		float ring2 = oscFm2(p2, m2, idx2) * std::exp(-t * decayRate * 1.35f) * 0.55f;
		float strike = hp.process(nGen.next(18000.0f, true), 2400.0f, 0.5f, 2) * std::exp(-t * 68.0f) * strikeAmt;
		out[i] = ring1 * 0.7f + ring2 * 0.5f + strike;
	}
	return out;
}

// 16-bit JRPG Brass/Horn note (dual detuned saw/pulse + FM bite + resonant LP)
inline std::vector<float> makeHornNote(float freqHz, float durSec, float atkSec = 0.022f, float peakGain = 0.85f, float vibDepth = 0.005f) {
	int n = std::max(1, (int)(durSec * kSampleRate));
	std::vector<float> out(n, 0.0f);
	SVFilter lp;
	float p1 = 0, p2 = 0, pSub = 0, mp = 0;
	for (int i = 0; i < n; ++i) {
		float t = (float)i / kSampleRate;
		float u = (float)i / (float)n;
		float atk = std::min(1.0f, t / std::max(0.004f, atkSec));
		float rel = (u > 0.58f) ? std::pow(std::max(0.0f, 1.0f - (u - 0.58f) / 0.42f), 1.35f) : 1.0f;
		float env = atk * rel;
		float vib = (t > 0.08f) ? std::sin(kTwoPi * 5.8f * t) * vibDepth : 0.0f;
		float f = freqHz * (1.0f + vib);
		p1 += (f * 0.995f) / kSampleRate;
		p2 += (f * 1.005f) / kSampleRate;
		pSub += (f * 0.5f) / kSampleRate;
		mp += (f * 2.0f) / kSampleRate;
		float raw = oscSawQ(p1, 14.0f) * 0.40f + oscPulse(p2, 0.34f) * 0.32f + oscTri4(pSub) * 0.34f + oscFm2(p1, mp, 0.9f * atk) * 0.22f;
		float cutoff = 420.0f + 2400.0f * std::pow(std::max(0.0f, std::sin(std::min(1.0f, u * 1.45f) * kPi)), 0.85f);
		out[i] = lp.process(raw, cutoff, 0.60f, 0) * env * peakGain;
	}
	return out;
}

// Retro formant choir/organ pad
inline std::vector<float> makeChoirNote(float freqHz, float durSec, float formantHz = 920.0f, float peakGain = 0.65f) {
	int n = std::max(1, (int)(durSec * kSampleRate));
	std::vector<float> out(n, 0.0f);
	SVFilter bp, lp;
	float p1 = 0, p2 = 0;
	for (int i = 0; i < n; ++i) {
		float t = (float)i / kSampleRate;
		float u = (float)i / (float)n;
		float env = std::pow(std::max(0.0f, std::sin(kPi * u)), 0.72f);
		float vib = std::sin(kTwoPi * 5.2f * t) * 0.006f;
		p1 += (freqHz * (1.0f + vib)) / kSampleRate;
		p2 += (freqHz * 1.007f * (1.0f - vib * 0.5f)) / kSampleRate;
		float raw = oscOrgan(p1) * 0.55f + oscSawQ(p2, 12.0f) * 0.45f;
		float form = bp.process(raw, formantHz, 0.45f, 1) * 1.35f + lp.process(raw, formantHz * 0.65f, 0.8f, 0) * 0.6f;
		out[i] = form * env * peakGain;
	}
	return out;
}

// Rapid 16-bit micro-arp magic/loot glitter
inline std::vector<float> makeSparkleBurst(float baseFreq, int count, float stepSec, float noteDur, uint32_t seed) {
	float total = stepSec * count + noteDur;
	std::vector<float> out(std::max(1, (int)(total * kSampleRate)), 0.0f);
	static const float ratios[] = { 1.0f, 1.25f, 1.5f, 2.0f, 2.5f, 3.0f, 2.25f, 1.875f };
	std::mt19937 rng(seed);
	for (int k = 0; k < count; ++k) {
		float r = ratios[(k + (rng() % 3)) % 8];
		float f = baseFreq * r;
		auto n = makeRetroBell(f, noteDur, 18.0f, 3.0f, 1.1f, 22.0f, 0.35f, 0.002f, 8.0f);
		mixVoice(out, k * stepSec, n, 0.45f + 0.35f * (1.0f - (float)k / (float)count));
	}
	return out;
}

// Textured LFSR noise sweep (parchment, air, blades, wind, magic whooshes)
inline std::vector<float> makeNoiseSweep(float durSec, float fStart, float fEnd, float q, int mode,
                                         float noiseClkHz, float flutterHz, float flutterDepth, bool tonal7Bit, uint32_t seed) {
	int n = std::max(1, (int)(durSec * kSampleRate));
	std::vector<float> out(n, 0.0f);
	LFSRNoise nGen; nGen.seed(seed);
	SVFilter flt;
	for (int i = 0; i < n; ++i) {
		float t = (float)i / kSampleRate;
		float u = (float)i / (float)std::max(1, n - 1);
		float env = std::pow(std::max(0.0f, std::sin(kPi * u)), 0.85f);
		float flut = (flutterHz > 0.0f) ? (1.0f - flutterDepth * 0.5f + flutterDepth * 0.5f * std::sin(kTwoPi * flutterHz * t)) : 1.0f;
		float fc = fStart + (fEnd - fStart) * u;
		out[i] = flt.process(nGen.next(noiseClkHz, tonal7Bit), fc, q, mode) * env * flut;
	}
	return out;
}

// ============================================================================
// SOUND BANK (All 115 players, identical interface to ofApp)
// ============================================================================
struct SoundBank {
	// Dice & Coins
	ofSoundPlayer diceRoll;
	ofSoundPlayer coinFlip;

	// UI & Book & Deck
	ofSoundPlayer uiClick;
	ofSoundPlayer uiHover;
	ofSoundPlayer bookOpen;
	ofSoundPlayer bookPageTurn;
	ofSoundPlayer turnStart;
	ofSoundPlayer endTurn;
	ofSoundPlayer timerTick;
	ofSoundPlayer emotePop;
	ofSoundPlayer victory;
	ofSoundPlayer defeat;

	// Hand & Deck
	ofSoundPlayer cardHover;
	ofSoundPlayer cardDraw;
	ofSoundPlayer cardDiscard;
	ofSoundPlayer cardShuffle;
	ofSoundPlayer cardBurn;
	ofSoundPlayer draftPick;

	// Keys
	ofSoundPlayer keyBronze;
	ofSoundPlayer keySilver;
	ofSoundPlayer keyGold;

	// Physical & Weapons
	ofSoundPlayer hitLight;
	ofSoundPlayer hitHeavy;
	ofSoundPlayer slash;
	ofSoundPlayer stab;
	ofSoundPlayer shieldBash;
	ofSoundPlayer flail;
	ofSoundPlayer shootArrow;
	ofSoundPlayer drainPunch;
	ofSoundPlayer vampireBite;
	ofSoundPlayer rockCrush;
	ofSoundPlayer wallRise;

	// Elemental & Magic
	ofSoundPlayer fireball;
	ofSoundPlayer fireBurst;
	ofSoundPlayer shock;
	ofSoundPlayer chainLightning;
	ofSoundPlayer magicBolt;
	ofSoundPlayer magicBlast;
	ofSoundPlayer etherealJolt;
	ofSoundPlayer psionicWave;
	ofSoundPlayer poison;

	// Holy & Restoration
	ofSoundPlayer smite;
	ofSoundPlayer burstOfLight;
	ofSoundPlayer heal;
	ofSoundPlayer fullRestore;
	ofSoundPlayer potion;
	ofSoundPlayer cleanse;

	// Defences, Buffs, Summons & Forms
	ofSoundPlayer defBlock;
	ofSoundPlayer defBarrier;
	ofSoundPlayer defHolyBlock;
	ofSoundPlayer defWard;
	ofSoundPlayer luck;
	ofSoundPlayer maxHealth;
	ofSoundPlayer replicate;
	ofSoundPlayer hasten;
	ofSoundPlayer timeVortex;
	ofSoundPlayer mindTheft;
	ofSoundPlayer teleportBlink;
	ofSoundPlayer teleportAppear;
	ofSoundPlayer summon;
	ofSoundPlayer minionDeath;
	ofSoundPlayer resurrect;
	ofSoundPlayer deathSpell;
	ofSoundPlayer sleepStatus;
	ofSoundPlayer earthquake;
	ofSoundPlayer magicHand;
	ofSoundPlayer transformTortoise;
	ofSoundPlayer transformGhost;
	ofSoundPlayer tortoiseSpike;

	// Additional UI, Card, Status & System SFX
	ofSoundPlayer cardCancel;
	ofSoundPlayer menuOpen;
	ofSoundPlayer draftToggle;
	ofSoundPlayer errorBuzz;
	ofSoundPlayer chatPing;
	ofSoundPlayer lobbyJoin;
	ofSoundPlayer matchStart;
	ofSoundPlayer spellMiss;
	ofSoundPlayer shieldAbsorb;
	ofSoundPlayer statusBurnTick;
	ofSoundPlayer statusExtinguish;
	ofSoundPlayer statusParalyze;
	ofSoundPlayer regenTick;
	ofSoundPlayer sleepWake;
	ofSoundPlayer formBreak;
	ofSoundPlayer suddenDeath;
	ofSoundPlayer achievementUnlock;
	ofSoundPlayer levelUp;
	ofSoundPlayer mapSave;
	ofSoundPlayer equipSkin;
	ofSoundPlayer amnesia;
	ofSoundPlayer buffCast;
	ofSoundPlayer sprintDash;
	ofSoundPlayer earthquakeCrash;
	ofSoundPlayer assistantReroll;
	ofSoundPlayer golemForge;
	ofSoundPlayer initiativeTie;

	// Footsteps
	std::vector<ofSoundPlayer> stepLight;
	std::vector<ofSoundPlayer> stepMed;
	std::vector<ofSoundPlayer> stepHeavy;
	ofSoundPlayer ghostSwoosh;

	bool initialized = false;

	void ensureAndLoad(ofSoundPlayer & player, const std::string & relPath, const std::function<std::vector<float>()> & genFn, bool multiPlay = true) {
		if (!ofFile(relPath).exists()) {
			auto buf = genFn();
			writeWav16PCM(relPath, buf);
		}
		if (player.load(relPath)) {
			player.setMultiPlay(multiPlay);
		}
	}

	void setupAll(bool headless) {
		if (initialized || headless) return;
		initialized = true;

		// ====================================================================
		// 1. DICE & COINS
		// ====================================================================
		ensureAndLoad(diceRoll, "Sounds/SFX/DiceCoin/dice_roll.wav", []() {
			std::vector<float> buf((int)(0.74f * kSampleRate), 0.0f);
			std::mt19937 rng(101);
			// Irregular realistic bone-on-oak bounces
			float times[] = { 0.00f, 0.058f, 0.128f, 0.212f, 0.305f, 0.425f, 0.560f };
			float gains[] = { 0.78f, 1.00f, 0.86f, 0.68f, 0.52f, 0.36f, 0.20f };
			for (int k = 0; k < 7; ++k) {
				float base = 620.0f + (float)(rng() % 480);
				auto clack = makeWoodTap(base * 1.4f, base * 0.48f, 0.055f, 72.0f, 1200.0f + (rng() % 900), 0.78f, 210 + k);
				auto body = makeRetroBell(base * 1.15f, 0.045f, 88.0f, 2.75f, 1.4f, 65.0f, 0.0f, 0.0f);
				mixVoice(buf, times[k], clack, gains[k] * 0.85f);
				mixVoice(buf, times[k], body, gains[k] * 0.38f);
			}
			addRetroRoom(buf, 0.65f, 0.24f, 3800.0f);
			finalizeRetro(buf, 0.84f, 0.001f, 0.018f, 2, 10, 0.55f, 9200.0f);
			return buf;
		});

		ensureAndLoad(coinFlip, "Sounds/SFX/DiceCoin/coin_flip.wav", []() {
			int n = (int)(0.70f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			// Crisp thumb flick at start
			mixVoice(buf, 0.00f, makeWoodTap(1600.0f, 520.0f, 0.04f, 95.0f, 2600.0f, 0.6f, 109), 0.65f);
			// Dual metallic spinning FM ring
			float p1 = 0, m1 = 0, p2 = 0;
			for (int i = 0; i < n; ++i) {
				float t = (float)i / kSampleRate;
				float env = std::exp(-t * 6.0f) * std::min(1.0f, t / 0.003f);
				float spinRate = 28.0f - 10.0f * (t / 0.70f);
				float spin = 0.68f + 0.32f * oscPulse(t * spinRate, 0.5f) * 0.35f + 0.32f * std::sin(kTwoPi * spinRate * t);
				p1 += 2093.0f / kSampleRate;
				m1 += (2093.0f * 2.756f) / kSampleRate;
				p2 += 3136.0f / kSampleRate;
				float ring = oscFm2(p1, m1, 2.2f * std::exp(-t * 9.0f) + 0.3f) * 0.62f + oscPulse(p2, 0.25f) * 0.16f * std::exp(-t * 9.0f);
				buf[i] += ring * env * spin;
			}
			// Tiny high pixel sparkle catch
			mixVoice(buf, 0.04f, makeRetroBell(4186.0f, 0.38f, 11.0f, 2.0f, 0.8f, 16.0f, 0.12f, 0.0f), 0.32f);
			addRetroRoom(buf, 0.7f, 0.22f, 5200.0f);
			finalizeRetro(buf, 0.80f, 0.001f, 0.02f, 2, 10, 0.48f, 11000.0f);
			return buf;
		});

		// ====================================================================
		// 2. FOOTSTEPS (6 distinct textured variations per weight + ghost)
		// ====================================================================
		stepLight.resize(6);
		stepMed.resize(6);
		stepHeavy.resize(6);
		for (int i = 0; i < 6; ++i) {
			float vOff = (float)i * 22.0f;
			float scuffHz = 1100.0f + (float)(i % 3) * 280.0f;
			ensureAndLoad(stepLight[i], "Sounds/SFX/Player/step_light_" + std::to_string(i + 1) + ".wav", [i, vOff, scuffHz]() {
				std::vector<float> buf((int)(0.13f * kSampleRate), 0.0f);
				mixVoice(buf, 0.00f, makeWoodTap(290.0f + vOff, 98.0f + vOff * 0.2f, 0.09f, 44.0f, scuffHz, 0.72f, 300 + i), 0.85f);
				mixVoice(buf, 0.018f, makeNoiseSweep(0.055f, scuffHz * 0.8f, scuffHz * 1.4f, 0.6f, 1, 8500.0f, 0.0f, 0.0f, false, 330 + i), 0.38f);
				finalizeRetro(buf, 0.72f, 0.002f, 0.014f, 3, 9, 0.60f, 6800.0f);
				return buf;
			});
			ensureAndLoad(stepMed[i], "Sounds/SFX/Player/step_med_" + std::to_string(i + 1) + ".wav", [i, vOff, scuffHz]() {
				std::vector<float> buf((int)(0.18f * kSampleRate), 0.0f);
				mixVoice(buf, 0.00f, makeRetroPunch(185.0f + vOff * 0.5f, 56.0f, 0.045f, 0.14f, 28.0f, 0.62f, 400 + i, 0.35f), 0.85f);
				mixVoice(buf, 0.014f, makeNoiseSweep(0.07f, scuffHz * 0.65f, 420.0f, 0.65f, 1, 7200.0f, 0.0f, 0.0f, false, 430 + i), 0.44f);
				finalizeRetro(buf, 0.80f, 0.002f, 0.018f, 3, 9, 0.62f, 5800.0f);
				return buf;
			});
			ensureAndLoad(stepHeavy[i], "Sounds/SFX/Player/step_heavy_" + std::to_string(i + 1) + ".wav", [i, vOff]() {
				std::vector<float> buf((int)(0.27f * kSampleRate), 0.0f);
				mixVoice(buf, 0.00f, makeRetroPunch(125.0f + vOff * 0.35f, 32.0f, 0.075f, 0.24f, 17.0f, 0.72f, 500 + i, 0.55f), 0.95f);
				mixVoice(buf, 0.012f, makeWoodTap(220.0f + vOff * 0.4f, 65.0f, 0.12f, 28.0f, 620.0f, 0.85f, 520 + i), 0.50f);
				mixVoice(buf, 0.03f, makeNoiseSweep(0.10f, 920.0f, 260.0f, 0.7f, 0, 5500.0f, 24.0f, 0.35f, false, 540 + i), 0.32f);
				addRetroRoom(buf, 0.55f, 0.20f, 2600.0f);
				finalizeRetro(buf, 0.90f, 0.002f, 0.028f, 3, 9, 0.65f, 4800.0f);
				return buf;
			});
		}

		ensureAndLoad(ghostSwoosh, "Sounds/SFX/Player/ghost_swoosh.wav", []() {
			std::vector<float> buf((int)(0.30f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeNoiseSweep(0.26f, 260.0f, 1280.0f, 0.42f, 1, 9000.0f, 16.0f, 0.3f, false, 0x6405751u), 0.75f);
			mixVoice(buf, 0.02f, makeChoirNote(246.94f, 0.24f, 680.0f, 0.42f), 0.55f);
			mixVoice(buf, 0.04f, makeChoirNote(369.99f, 0.22f, 940.0f, 0.28f), 0.40f);
			addRetroRoom(buf, 0.95f, 0.35f, 4200.0f);
			finalizeRetro(buf, 0.78f, 0.008f, 0.025f, 2, 10, 0.50f, 8400.0f);
			return buf;
		});

		// ====================================================================
		// 3. HAND & CARD MOVEMENTS (crisp tactile cardstock pixel foley)
		// ====================================================================
		ensureAndLoad(cardHover, "Sounds/SFX/Hand/card_hover.wav", []() {
			std::vector<float> buf((int)(0.07f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeNoiseSweep(0.06f, 1900.0f, 3400.0f, 0.62f, 1, 14000.0f, 0.0f, 0.0f, false, 601), 0.75f);
			mixVoice(buf, 0.00f, makeWoodTap(1400.0f, 700.0f, 0.025f, 120.0f, 2800.0f, 0.35f, 611), 0.35f);
			finalizeRetro(buf, 0.52f, 0.001f, 0.008f, 2, 10, 0.50f, 9800.0f);
			return buf;
		});

		ensureAndLoad(cardDraw, "Sounds/SFX/Hand/card_draw.wav", []() {
			std::vector<float> buf((int)(0.19f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeNoiseSweep(0.16f, 680.0f, 3100.0f, 0.48f, 1, 13000.0f, 22.0f, 0.25f, false, 602), 0.85f);
			mixVoice(buf, 0.09f, makeWoodTap(1200.0f, 440.0f, 0.045f, 88.0f, 2400.0f, 0.55f, 612), 0.55f);
			finalizeRetro(buf, 0.72f, 0.002f, 0.012f, 2, 10, 0.52f, 9500.0f);
			return buf;
		});

		ensureAndLoad(cardDiscard, "Sounds/SFX/Hand/card_discard.wav", []() {
			std::vector<float> buf((int)(0.18f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeNoiseSweep(0.15f, 2600.0f, 620.0f, 0.52f, 1, 12000.0f, 0.0f, 0.0f, false, 603), 0.80f);
			mixVoice(buf, 0.05f, makeWoodTap(480.0f, 190.0f, 0.07f, 52.0f, 1100.0f, 0.55f, 613), 0.52f);
			finalizeRetro(buf, 0.68f, 0.002f, 0.014f, 2, 10, 0.52f, 8800.0f);
			return buf;
		});

		ensureAndLoad(cardShuffle, "Sounds/SFX/Hand/card_shuffle.wav", []() {
			std::vector<float> buf((int)(0.60f * kSampleRate), 0.0f);
			std::mt19937 rng(604);
			for (int k = 0; k < 13; ++k) {
				float st = 0.015f + k * 0.038f + ((k % 2) ? 0.006f : 0.0f);
				float fc = 1750.0f + (float)(rng() % 1100);
				auto flick = makeNoiseSweep(0.038f, fc, fc * 1.45f, 0.58f, 1, 13000.0f, 0.0f, 0.0f, false, 640 + k);
				auto snap = makeWoodTap(900.0f + (k % 4) * 140.0f, 380.0f, 0.025f, 110.0f, fc, 0.45f, 660 + k);
				mixVoice(buf, st, flick, 0.72f);
				mixVoice(buf, st, snap, 0.40f);
			}
			finalizeRetro(buf, 0.76f, 0.002f, 0.018f, 2, 10, 0.56f, 9400.0f);
			return buf;
		});

		ensureAndLoad(cardBurn, "Sounds/SFX/Hand/card_burn.wav", []() {
			int n = (int)(0.78f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			LFSRNoise n1, n2; n1.seed(605); n2.seed(655);
			SVFilter hp, lp;
			std::mt19937 rng(606);
			for (int i = 0; i < n; ++i) {
				float u = (float)i / (float)n;
				float env = std::pow(std::max(0.0f, std::sin(kPi * u)), 0.7f) * (1.0f - 0.25f * u);
				float pop = (rng() % 140 == 0) ? (n1.next(16000.0f) * 3.8f) : 0.0f;
				float sizzle = hp.process(n1.next(12000.0f) * 0.55f + pop, 2400.0f - 800.0f * u, 0.65f, 2);
				float ember = lp.process(n2.next(4200.0f), 420.0f + 220.0f * std::sin(u * 18.0f), 0.6f, 0) * 0.75f;
				buf[i] = (sizzle + ember) * env;
			}
			mixVoice(buf, 0.00f, makeRetroPunch(180.0f, 52.0f, 0.08f, 0.25f, 14.0f, 0.7f, 677, 0.45f), 0.55f);
			finalizeRetro(buf, 0.80f, 0.003f, 0.03f, 3, 9, 0.62f, 7800.0f);
			return buf;
		});

		ensureAndLoad(draftPick, "Sounds/SFX/Hand/draft_pick.wav", []() {
			std::vector<float> buf((int)(0.42f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeWoodTap(980.0f, 420.0f, 0.04f, 90.0f, 2000.0f, 0.45f, 681), 0.50f);
			mixVoice(buf, 0.00f, makeRetroBell(587.33f, 0.24f, 13.0f, 2.0f, 1.5f, 16.0f, 0.30f), 0.72f);
			mixVoice(buf, 0.055f, makeRetroBell(880.00f, 0.34f, 10.0f, 2.0f, 1.7f, 14.0f, 0.28f), 0.86f);
			mixVoice(buf, 0.08f, makeSparkleBurst(1174.66f, 3, 0.03f, 0.14f, 682), 0.32f);
			addRetroRoom(buf, 0.75f, 0.25f, 4800.0f);
			finalizeRetro(buf, 0.78f, 0.002f, 0.02f, 2, 10, 0.48f, 10500.0f);
			return buf;
		});

		// ====================================================================
		// 4. UI, BOOK & TURN EVENTS
		// ====================================================================
		ensureAndLoad(uiClick, "Sounds/SFX/UI/ui_click.wav", []() {
			std::vector<float> buf((int)(0.07f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeWoodTap(1150.0f, 320.0f, 0.055f, 78.0f, 2100.0f, 0.55f, 701), 0.85f);
			mixVoice(buf, 0.00f, makeRetroBell(740.0f, 0.04f, 95.0f, 3.0f, 0.9f, 90.0f, 0.4f, 0.0f), 0.35f);
			finalizeRetro(buf, 0.68f, 0.001f, 0.008f, 2, 10, 0.58f, 9000.0f);
			return buf;
		});

		ensureAndLoad(uiHover, "Sounds/SFX/UI/ui_hover.wav", []() {
			std::vector<float> buf((int)(0.055f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroBell(1046.50f, 0.05f, 72.0f, 2.0f, 0.7f, 75.0f, 0.45f, 0.0f), 0.65f);
			mixVoice(buf, 0.00f, makeNoiseSweep(0.03f, 2600.0f, 3800.0f, 0.7f, 1, 14000.0f, 0.0f, 0.0f, false, 711), 0.25f);
			finalizeRetro(buf, 0.42f, 0.001f, 0.008f, 2, 10, 0.55f, 9600.0f);
			return buf;
		});

		ensureAndLoad(bookOpen, "Sounds/SFX/UI/book_open.wav", []() {
			std::vector<float> buf((int)(0.58f * kSampleRate), 0.0f);
			// Heavy leather spine lift
			mixVoice(buf, 0.00f, makeWoodTap(175.0f, 64.0f, 0.16f, 22.0f, 480.0f, 0.65f, 702), 0.78f);
			// Fluttering fanned pages (textured LFSR parchment)
			mixVoice(buf, 0.06f, makeNoiseSweep(0.36f, 360.0f, 1650.0f, 0.52f, 1, 9500.0f, 26.0f, 0.42f, false, 703), 0.72f);
			mixVoice(buf, 0.12f, makeNoiseSweep(0.28f, 1400.0f, 520.0f, 0.6f, 1, 8000.0f, 18.0f, 0.35f, false, 705), 0.45f);
			// Cover landing solidly on desk
			mixVoice(buf, 0.35f, makeRetroPunch(130.0f, 38.0f, 0.06f, 0.20f, 19.0f, 0.42f, 707, 0.35f), 0.80f);
			addRetroRoom(buf, 0.70f, 0.24f, 3200.0f);
			finalizeRetro(buf, 0.64f, 0.006f, 0.025f, 2, 10, 0.55f, 7600.0f);
			return buf;
		});

		ensureAndLoad(bookPageTurn, "Sounds/SFX/UI/book_page_turn.wav", []() {
			std::vector<float> buf((int)(0.42f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeNoiseSweep(0.34f, 460.0f, 1750.0f, 0.55f, 1, 10000.0f, 17.0f, 0.36f, false, 704), 0.78f);
			mixVoice(buf, 0.23f, makeWoodTap(165.0f, 52.0f, 0.13f, 30.0f, 520.0f, 0.50f, 706), 0.52f);
			finalizeRetro(buf, 0.56f, 0.008f, 0.024f, 2, 10, 0.55f, 7400.0f);
			return buf;
		});

		// TURN START (Iconic 16-bit JRPG brass fanfare + timpani punch)
		ensureAndLoad(turnStart, "Sounds/SFX/UI/turn_start.wav", []() {
			std::vector<float> buf((int)(0.98f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroPunch(148.0f, 68.0f, 0.09f, 0.38f, 9.5f, 0.32f, 7901, 0.35f), 0.78f);
			mixVoice(buf, 0.01f, makeHornNote(174.61f, 0.26f, 0.018f, 0.88f, 0.004f), 0.90f);
			mixVoice(buf, 0.13f, makeHornNote(261.63f, 0.70f, 0.022f, 0.78f, 0.005f), 0.88f);
			mixVoice(buf, 0.13f, makeHornNote(349.23f, 0.70f, 0.022f, 0.86f, 0.005f), 0.90f);
			mixVoice(buf, 0.13f, makeRetroBell(698.46f, 0.58f, 5.5f, 2.0f, 1.3f, 9.0f, 0.20f), 0.38f);
			addEchoTail(buf, 0.125f, 0.34f, 0.30f, 3800.0f);
			addRetroRoom(buf, 1.0f, 0.28f, 4400.0f);
			finalizeRetro(buf, 0.92f, 0.003f, 0.055f, 2, 10, 0.45f, 9800.0f);
			return buf;
		});

		ensureAndLoad(endTurn, "Sounds/SFX/UI/end_turn.wav", []() {
			std::vector<float> buf((int)(0.38f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroBell(440.00f, 0.22f, 13.0f, 2.0f, 1.3f, 16.0f, 0.28f), 0.68f);
			mixVoice(buf, 0.075f, makeRetroBell(293.66f, 0.28f, 10.5f, 2.0f, 1.1f, 14.0f, 0.32f), 0.78f);
			mixVoice(buf, 0.075f, makeWoodTap(260.0f, 110.0f, 0.09f, 32.0f, 650.0f, 0.40f, 721), 0.42f);
			addRetroRoom(buf, 0.75f, 0.22f, 4000.0f);
			finalizeRetro(buf, 0.74f, 0.002f, 0.02f, 2, 10, 0.50f, 9200.0f);
			return buf;
		});

		ensureAndLoad(timerTick, "Sounds/SFX/UI/timer_tick.wav", []() {
			std::vector<float> buf((int)(0.055f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeWoodTap(1650.0f, 680.0f, 0.042f, 96.0f, 2800.0f, 0.50f, 705), 0.85f);
			mixVoice(buf, 0.00f, makeRetroBell(1320.0f, 0.032f, 110.0f, 3.0f, 0.7f, 95.0f, 0.3f, 0.0f), 0.35f);
			finalizeRetro(buf, 0.54f, 0.001f, 0.006f, 2, 10, 0.58f, 9200.0f);
			return buf;
		});

		ensureAndLoad(emotePop, "Sounds/SFX/UI/emote_pop.wav", []() {
			int n = (int)(0.14f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			float p = 0;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / (float)n;
				float f = 360.0f + 640.0f * std::pow(u, 0.75f);
				p += f / kSampleRate;
				buf[i] = (oscTri4(p) * 0.65f + oscPulse(p, 0.25f) * 0.35f) * std::sin(kPi * u);
			}
			mixVoice(buf, 0.02f, makeRetroBell(1174.66f, 0.08f, 34.0f, 2.0f, 0.8f, 35.0f, 0.2f, 0.0f), 0.38f);
			finalizeRetro(buf, 0.66f, 0.001f, 0.01f, 2, 9, 0.60f, 9200.0f);
			return buf;
		});

		ensureAndLoad(victory, "Sounds/SFX/UI/victory.wav", []() {
			std::vector<float> buf((int)(1.75f * kSampleRate), 0.0f);
			// Lush 16-bit JRPG victory fanfare: bass, brass chord, celesta arp, sparkle
			float arp[] = { 392.00f, 493.88f, 587.33f, 783.99f };
			for (int k = 0; k < 4; ++k) {
				mixVoice(buf, k * 0.105f, makeRetroBell(arp[k], 0.95f, 3.6f, 2.0f, 1.5f, 8.0f, 0.24f), 0.62f);
				mixVoice(buf, k * 0.105f, makeHornNote(arp[k] * 0.5f, 0.55f + (k == 3 ? 0.65f : 0.0f), 0.02f, 0.50f), 0.60f);
			}
			mixVoice(buf, 0.315f, makeHornNote(392.00f, 1.15f, 0.03f, 0.62f), 0.72f);
			mixVoice(buf, 0.315f, makeHornNote(587.33f, 1.15f, 0.03f, 0.55f), 0.68f);
			mixVoice(buf, 0.315f, makeRetroPunch(196.0f, 98.0f, 0.08f, 0.42f, 8.5f, 0.25f, 740, 0.25f), 0.62f);
			mixVoice(buf, 0.34f, makeSparkleBurst(783.99f, 6, 0.045f, 0.28f, 741), 0.38f);
			addEchoTail(buf, 0.14f, 0.44f, 0.40f, 4400.0f);
			addRetroRoom(buf, 1.1f, 0.30f, 4600.0f);
			finalizeRetro(buf, 0.88f, 0.003f, 0.06f, 2, 10, 0.44f, 10200.0f);
			return buf;
		});

		ensureAndLoad(defeat, "Sounds/SFX/UI/defeat.wav", []() {
			std::vector<float> buf((int)(1.60f * kSampleRate), 0.0f);
			float notes[] = { 329.63f, 293.66f, 246.94f, 196.00f };
			for (int k = 0; k < 4; ++k) {
				mixVoice(buf, k * 0.19f, makeHornNote(notes[k], (k == 3) ? 0.92f : 0.34f, 0.03f, 0.65f, 0.009f), 0.75f);
				mixVoice(buf, k * 0.19f, makeChoirNote(notes[k] * 0.5f, (k == 3) ? 0.95f : 0.38f, 620.0f, 0.48f), 0.65f);
			}
			mixVoice(buf, 0.57f, makeRetroPunch(98.0f, 42.0f, 0.15f, 0.65f, 5.0f, 0.25f, 750, 0.35f), 0.70f);
			addEchoTail(buf, 0.17f, 0.46f, 0.42f, 3000.0f);
			finalizeRetro(buf, 0.84f, 0.004f, 0.06f, 2, 10, 0.48f, 8200.0f);
			return buf;
		});

		// ====================================================================
		// 5. FLOATING KEYS (escalating metallic FM + sparkle)
		// ====================================================================
		ensureAndLoad(keyBronze, "Sounds/SFX/Keys/key_bronze.wav", []() {
			std::vector<float> buf((int)(0.58f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeMetalClang(523.25f, 0.36f, 9.5f, 0.40f, 761), 0.68f);
			mixVoice(buf, 0.065f, makeRetroBell(659.25f, 0.45f, 8.2f, 2.0f, 1.4f, 11.0f, 0.24f), 0.80f);
			addRetroRoom(buf, 0.75f, 0.26f, 4500.0f);
			finalizeRetro(buf, 0.78f, 0.002f, 0.025f, 2, 10, 0.50f, 9800.0f);
			return buf;
		});

		ensureAndLoad(keySilver, "Sounds/SFX/Keys/key_silver.wav", []() {
			std::vector<float> buf((int)(0.75f * kSampleRate), 0.0f);
			float notes[] = { 659.25f, 783.99f, 987.77f };
			for (int k = 0; k < 3; ++k) {
				mixVoice(buf, k * 0.062f, makeRetroBell(notes[k], 0.52f, 7.2f, 2.756f, 1.6f, 10.0f, 0.22f), 0.72f);
			}
			mixVoice(buf, 0.02f, makeMetalClang(1318.51f, 0.34f, 12.0f, 0.32f, 762), 0.35f);
			addEchoTail(buf, 0.09f, 0.40f, 0.40f, 5200.0f);
			finalizeRetro(buf, 0.82f, 0.002f, 0.03f, 2, 10, 0.46f, 11000.0f);
			return buf;
		});

		ensureAndLoad(keyGold, "Sounds/SFX/Keys/key_gold.wav", []() {
			std::vector<float> buf((int)(1.05f * kSampleRate), 0.0f);
			float notes[] = { 783.99f, 987.77f, 1174.66f, 1479.98f, 1567.98f };
			for (int k = 0; k < 5; ++k) {
				mixVoice(buf, k * 0.052f, makeRetroBell(notes[k], 0.70f, 5.6f, 2.0f, 1.9f, 8.5f, 0.26f), 0.68f);
			}
			mixVoice(buf, 0.00f, makeMetalClang(1567.98f, 0.48f, 9.5f, 0.30f, 763), 0.36f);
			mixVoice(buf, 0.14f, makeSparkleBurst(1567.98f, 5, 0.038f, 0.22f, 764), 0.38f);
			addEchoTail(buf, 0.11f, 0.46f, 0.48f, 5800.0f);
			finalizeRetro(buf, 0.85f, 0.002f, 0.035f, 2, 10, 0.44f, 11500.0f);
			return buf;
		});

		// ====================================================================
		// 6. PHYSICAL & WEAPON CARDS
		// ====================================================================
		ensureAndLoad(hitLight, "Sounds/SFX/Cards/hit_light.wav", []() {
			std::vector<float> buf((int)(0.20f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroPunch(280.0f, 68.0f, 0.038f, 0.18f, 24.0f, 0.88f, 801, 0.55f), 0.95f);
			mixVoice(buf, 0.00f, makeWoodTap(620.0f, 190.0f, 0.07f, 45.0f, 1400.0f, 0.75f, 821), 0.45f);
			finalizeRetro(buf, 0.86f, 0.001f, 0.015f, 3, 9, 0.62f, 8200.0f);
			return buf;
		});

		ensureAndLoad(hitHeavy, "Sounds/SFX/Cards/hit_heavy.wav", []() {
			std::vector<float> buf((int)(0.38f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroPunch(210.0f, 36.0f, 0.075f, 0.34f, 12.5f, 1.0f, 802, 0.78f), 1.0f);
			mixVoice(buf, 0.01f, makeWoodTap(340.0f, 80.0f, 0.15f, 22.0f, 880.0f, 0.95f, 822), 0.58f);
			addRetroRoom(buf, 0.65f, 0.24f, 3400.0f);
			finalizeRetro(buf, 0.92f, 0.001f, 0.025f, 3, 9, 0.68f, 7600.0f);
			return buf;
		});

		ensureAndLoad(slash, "Sounds/SFX/Cards/slash.wav", []() {
			std::vector<float> buf((int)(0.28f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeNoiseSweep(0.22f, 3800.0f, 680.0f, 0.40f, 1, 16000.0f, 0.0f, 0.0f, false, 803), 0.92f);
			mixVoice(buf, 0.025f, makeMetalClang(1980.0f, 0.20f, 20.0f, 0.50f, 823), 0.42f);
			mixVoice(buf, 0.00f, makeRetroPunch(320.0f, 110.0f, 0.025f, 0.10f, 34.0f, 0.4f, 833, 0.3f), 0.35f);
			finalizeRetro(buf, 0.88f, 0.001f, 0.018f, 2, 10, 0.58f, 10800.0f);
			return buf;
		});

		ensureAndLoad(stab, "Sounds/SFX/Cards/stab.wav", []() {
			std::vector<float> buf((int)(0.24f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroPunch(480.0f, 105.0f, 0.024f, 0.15f, 28.0f, 0.90f, 804, 0.55f), 0.92f);
			mixVoice(buf, 0.00f, makeMetalClang(2650.0f, 0.18f, 24.0f, 0.65f, 824), 0.52f);
			finalizeRetro(buf, 0.88f, 0.001f, 0.015f, 2, 10, 0.58f, 11000.0f);
			return buf;
		});

		ensureAndLoad(shieldBash, "Sounds/SFX/Cards/shield_bash.wav", []() {
			std::vector<float> buf((int)(0.52f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroPunch(175.0f, 38.0f, 0.065f, 0.34f, 13.5f, 0.82f, 805, 0.72f), 0.98f);
			mixVoice(buf, 0.00f, makeMetalClang(520.0f, 0.46f, 9.5f, 0.75f, 825), 0.72f);
			addRetroRoom(buf, 0.85f, 0.28f, 4000.0f);
			finalizeRetro(buf, 0.90f, 0.001f, 0.028f, 3, 9, 0.62f, 8800.0f);
			return buf;
		});

		ensureAndLoad(flail, "Sounds/SFX/Cards/flail.wav", []() {
			std::vector<float> buf((int)(0.56f * kSampleRate), 0.0f);
			for (int k = 0; k < 4; ++k) {
				mixVoice(buf, k * 0.052f, makeMetalClang(1450.0f + k * 240.0f, 0.09f, 34.0f, 0.55f, 830 + k), 0.48f);
			}
			mixVoice(buf, 0.16f, makeNoiseSweep(0.14f, 1800.0f, 420.0f, 0.5f, 1, 11000.0f, 0.0f, 0.0f, false, 835), 0.45f);
			mixVoice(buf, 0.19f, makeRetroPunch(220.0f, 42.0f, 0.07f, 0.32f, 13.0f, 0.92f, 806, 0.75f), 0.98f);
			addRetroRoom(buf, 0.75f, 0.24f, 4200.0f);
			finalizeRetro(buf, 0.90f, 0.002f, 0.025f, 3, 9, 0.62f, 9200.0f);
			return buf;
		});

		ensureAndLoad(shootArrow, "Sounds/SFX/Cards/shoot_arrow.wav", []() {
			int n = (int)(0.36f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			// Bowstring twang (plucked 4-bit triangle with fast pitch decay)
			float p = 0.0f;
			for (int i = 0; i < n; ++i) {
				float t = (float)i / kSampleRate;
				float f = 290.0f * std::exp(-t * 9.0f) + 86.0f;
				p += f / kSampleRate;
				float twang = (oscTri4(p) * 0.7f + oscPulse(p, 0.18f) * 0.3f) * std::exp(-t * 16.0f);
				buf[i] = twang * 0.72f;
			}
			mixVoice(buf, 0.00f, makeWoodTap(520.0f, 210.0f, 0.05f, 65.0f, 1400.0f, 0.55f, 837), 0.45f);
			mixVoice(buf, 0.015f, makeNoiseSweep(0.28f, 3400.0f, 1150.0f, 0.36f, 1, 15000.0f, 0.0f, 0.0f, false, 807), 0.92f);
			finalizeRetro(buf, 0.84f, 0.001f, 0.02f, 2, 10, 0.55f, 10200.0f);
			return buf;
		});

		ensureAndLoad(drainPunch, "Sounds/SFX/Cards/drain_punch.wav", []() {
			std::vector<float> buf((int)(0.48f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroPunch(225.0f, 46.0f, 0.06f, 0.25f, 17.0f, 0.88f, 808, 0.65f), 0.92f);
			// Dark rising siphon
			mixVoice(buf, 0.05f, makeChoirNote(246.94f, 0.32f, 560.0f, 0.55f), 0.60f);
			mixVoice(buf, 0.10f, makeRetroBell(369.99f, 0.34f, 9.5f, 1.5f, 2.0f, 10.0f, 0.25f), 0.52f);
			mixVoice(buf, 0.16f, makeNoiseSweep(0.26f, 420.0f, 1850.0f, 0.46f, 1, 9000.0f, 14.0f, 0.3f, false, 838), 0.42f);
			finalizeRetro(buf, 0.86f, 0.002f, 0.025f, 3, 9, 0.58f, 8800.0f);
			return buf;
		});

		ensureAndLoad(vampireBite, "Sounds/SFX/Cards/vampire_bite.wav", []() {
			std::vector<float> buf((int)(0.42f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroPunch(580.0f, 120.0f, 0.022f, 0.12f, 34.0f, 0.95f, 809, 0.6f), 0.88f);
			mixVoice(buf, 0.02f, makeNoiseSweep(0.11f, 3200.0f, 900.0f, 0.42f, 1, 14000.0f, 0.0f, 0.0f, true, 839), 0.55f);
			mixVoice(buf, 0.08f, makeChoirNote(277.18f, 0.30f, 520.0f, 0.58f), 0.58f);
			mixVoice(buf, 0.14f, makeRetroBell(207.65f, 0.26f, 10.0f, 2.0f, 1.4f, 12.0f, 0.20f), 0.42f);
			finalizeRetro(buf, 0.84f, 0.001f, 0.024f, 3, 9, 0.60f, 8600.0f);
			return buf;
		});

		ensureAndLoad(rockCrush, "Sounds/SFX/Cards/rock_crush.wav", []() {
			std::vector<float> buf((int)(0.68f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroPunch(145.0f, 28.0f, 0.10f, 0.48f, 9.2f, 1.0f, 810, 0.85f), 1.0f);
			mixVoice(buf, 0.08f, makeWoodTap(360.0f, 88.0f, 0.24f, 16.0f, 980.0f, 1.0f, 811), 0.72f);
			mixVoice(buf, 0.19f, makeWoodTap(280.0f, 72.0f, 0.20f, 20.0f, 760.0f, 0.95f, 812), 0.55f);
			mixVoice(buf, 0.31f, makeWoodTap(420.0f, 120.0f, 0.12f, 28.0f, 1300.0f, 0.85f, 842), 0.36f);
			mixVoice(buf, 0.02f, makeNoiseSweep(0.45f, 1200.0f, 240.0f, 0.58f, 0, 5200.0f, 22.0f, 0.4f, false, 843), 0.52f);
			finalizeRetro(buf, 0.92f, 0.002f, 0.035f, 3, 9, 0.68f, 6400.0f);
			return buf;
		});

		ensureAndLoad(wallRise, "Sounds/SFX/Cards/wall_rise.wav", []() {
			std::vector<float> buf((int)(0.58f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeNoiseSweep(0.48f, 180.0f, 520.0f, 0.55f, 0, 4800.0f, 18.0f, 0.4f, false, 813), 0.88f);
			mixVoice(buf, 0.05f, makeWoodTap(160.0f, 65.0f, 0.35f, 11.0f, 420.0f, 0.85f, 844), 0.55f);
			mixVoice(buf, 0.38f, makeRetroPunch(130.0f, 36.0f, 0.06f, 0.18f, 22.0f, 0.72f, 814, 0.55f), 0.82f);
			finalizeRetro(buf, 0.86f, 0.004f, 0.028f, 3, 9, 0.65f, 5600.0f);
			return buf;
		});

		// ====================================================================
		// 7. ELEMENTAL & MAGIC SPELLS
		// ====================================================================
		ensureAndLoad(fireball, "Sounds/SFX/Cards/fireball.wav", []() {
			int n = (int)(0.72f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			LFSRNoise n1, n2; n1.seed(901); n2.seed(951);
			SVFilter lp, bp;
			std::mt19937 rng(911);
			for (int i = 0; i < n; ++i) {
				float t = (float)i / kSampleRate;
				float u = (float)i / (float)n;
				float env = std::min(1.0f, t / 0.028f) * std::exp(-t * 3.6f);
				float roar = lp.process(n1.next(6200.0f), 780.0f * (1.0f - 0.62f * u) + 120.0f, 0.52f, 0);
				float pop = (rng() % 170 == 0) ? (n2.next(14000.0f) * 2.8f) : 0.0f;
				float crackle = bp.process(n2.next(11000.0f) * 0.6f + pop, 2100.0f - 700.0f * u, 0.5f, 1) * 0.42f;
				buf[i] = (roar * 1.1f + crackle) * env;
			}
			mixVoice(buf, 0.00f, makeRetroPunch(145.0f, 34.0f, 0.12f, 0.46f, 8.2f, 0.78f, 902, 0.65f), 0.85f);
			mixVoice(buf, 0.00f, makeNoiseSweep(0.28f, 380.0f, 1650.0f, 0.45f, 1, 8000.0f, 0.0f, 0.0f, false, 952), 0.40f);
			finalizeRetro(buf, 0.90f, 0.002f, 0.032f, 3, 9, 0.64f, 7200.0f);
			return buf;
		});

		ensureAndLoad(fireBurst, "Sounds/SFX/Cards/fire_burst.wav", []() {
			std::vector<float> buf((int)(0.56f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeNoiseSweep(0.48f, 1300.0f, 160.0f, 0.48f, 0, 7200.0f, 20.0f, 0.35f, false, 903), 0.92f);
			mixVoice(buf, 0.00f, makeRetroPunch(175.0f, 38.0f, 0.08f, 0.36f, 10.5f, 0.85f, 904, 0.70f), 0.88f);
			mixVoice(buf, 0.02f, makeNoiseSweep(0.24f, 2600.0f, 900.0f, 0.55f, 1, 13000.0f, 0.0f, 0.0f, true, 953), 0.35f);
			finalizeRetro(buf, 0.88f, 0.001f, 0.026f, 3, 9, 0.66f, 7400.0f);
			return buf;
		});

		ensureAndLoad(shock, "Sounds/SFX/Cards/shock.wav", []() {
			int n = (int)(0.36f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			LFSRNoise nGen; nGen.seed(905);
			SVFilter hp;
			float car = 0, mod = 0;
			for (int i = 0; i < n; ++i) {
				float t = (float)i / kSampleRate;
				float env = std::exp(-t * 10.5f) * std::min(1.0f, t / 0.002f);
				// Stepped retro pitch jumps for authentic electric pixel zap
				float stepT = std::floor(t * 48.0f);
				float jump = 1.0f + 0.35f * std::sin(stepT * 2.7f);
				mod += 118.0f / kSampleRate;
				car += (680.0f * jump + 420.0f * oscPulse(mod, 0.5f)) / kSampleRate;
				float zap = oscPulse(car, 0.25f) * 0.48f + oscFm2(car, mod, 2.4f) * 0.35f + hp.process(nGen.next(15000.0f, true), 2300.0f, 0.5f, 2) * 0.65f;
				buf[i] = zap * env;
			}
			finalizeRetro(buf, 0.86f, 0.001f, 0.018f, 3, 9, 0.66f, 9600.0f);
			return buf;
		});

		ensureAndLoad(chainLightning, "Sounds/SFX/Cards/chain_lightning.wav", []() {
			int n = (int)(0.78f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			LFSRNoise nGen; nGen.seed(906);
			SVFilter bp;
			float car = 0, mod = 0;
			for (int i = 0; i < n; ++i) {
				float t = (float)i / kSampleRate;
				float env = std::exp(-t * 4.6f) * std::min(1.0f, t / 0.002f);
				float stepT = std::floor(t * 36.0f);
				float jump = 1.0f + 0.45f * std::sin(stepT * 3.3f);
				mod += 96.0f / kSampleRate;
				car += (820.0f * jump + 520.0f * oscPulse(mod, 0.5f)) / kSampleRate;
				float arc = oscPulse(car, 0.30f) * 0.42f + bp.process(nGen.next(16000.0f, true), 3100.0f - 1700.0f * (t / 0.78f), 0.38f, 1) * 0.82f;
				buf[i] = arc * env;
			}
			mixVoice(buf, 0.00f, makeRetroPunch(145.0f, 32.0f, 0.10f, 0.48f, 7.8f, 0.92f, 907, 0.75f), 0.88f);
			addEchoTail(buf, 0.095f, 0.44f, 0.42f, 4800.0f);
			finalizeRetro(buf, 0.90f, 0.001f, 0.032f, 3, 9, 0.65f, 9800.0f);
			return buf;
		});

		ensureAndLoad(magicBolt, "Sounds/SFX/Cards/magic_bolt.wav", []() {
			int n = (int)(0.45f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			float p1 = 0, p2 = 0, mp = 0;
			for (int i = 0; i < n; ++i) {
				float t = (float)i / kSampleRate;
				float env = std::exp(-t * 8.2f) * std::min(1.0f, t / 0.004f);
				float f = 980.0f * std::exp(-t * 4.8f) + 210.0f;
				p1 += f / kSampleRate;
				p2 += (f * 1.5f) / kSampleRate;
				mp += (f * 2.0f) / kSampleRate;
				buf[i] = (oscFm2(p1, mp, 1.8f * std::exp(-t * 9.0f)) * 0.55f + oscPulse(p2, 0.25f) * 0.32f) * env;
			}
			mixVoice(buf, 0.00f, makeNoiseSweep(0.16f, 2800.0f, 700.0f, 0.45f, 1, 13000.0f, 0.0f, 0.0f, false, 961), 0.38f);
			mixVoice(buf, 0.03f, makeSparkleBurst(880.0f, 3, 0.03f, 0.14f, 962), 0.30f);
			addEchoTail(buf, 0.085f, 0.40f, 0.38f, 4600.0f);
			finalizeRetro(buf, 0.82f, 0.002f, 0.02f, 2, 10, 0.52f, 10200.0f);
			return buf;
		});

		ensureAndLoad(magicBlast, "Sounds/SFX/Cards/magic_blast.wav", []() {
			std::vector<float> buf((int)(0.70f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroPunch(245.0f, 38.0f, 0.11f, 0.52f, 7.2f, 0.88f, 908, 0.72f), 0.92f);
			mixVoice(buf, 0.00f, makeRetroBell(587.33f, 0.48f, 7.8f, 2.0f, 2.1f, 9.0f, 0.26f), 0.60f);
			mixVoice(buf, 0.03f, makeRetroBell(880.00f, 0.42f, 8.6f, 1.5f, 1.7f, 10.0f, 0.24f), 0.48f);
			mixVoice(buf, 0.04f, makeSparkleBurst(1174.66f, 4, 0.032f, 0.16f, 963), 0.35f);
			addEchoTail(buf, 0.10f, 0.44f, 0.45f, 4800.0f);
			finalizeRetro(buf, 0.88f, 0.002f, 0.03f, 2, 10, 0.52f, 10200.0f);
			return buf;
		});

		ensureAndLoad(etherealJolt, "Sounds/SFX/Cards/ethereal_jolt.wav", []() {
			int n = (int)(0.52f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			float p1 = 0, p2 = 0, lfo = 0;
			for (int i = 0; i < n; ++i) {
				float t = (float)i / kSampleRate;
				float env = std::exp(-t * 6.8f) * std::min(1.0f, t / 0.005f);
				lfo += 32.0f / kSampleRate;
				float f = 620.0f + 165.0f * std::sin(kTwoPi * lfo);
				p1 += f / kSampleRate;
				p2 += (f * 1.498f) / kSampleRate;
				buf[i] = (oscTri4(p1) * 0.52f + oscPulse(p2, 0.25f) * 0.32f) * env;
			}
			mixVoice(buf, 0.02f, makeSparkleBurst(1046.50f, 3, 0.04f, 0.18f, 964), 0.36f);
			addEchoTail(buf, 0.095f, 0.44f, 0.44f, 4600.0f);
			finalizeRetro(buf, 0.82f, 0.002f, 0.024f, 2, 10, 0.50f, 9800.0f);
			return buf;
		});

		ensureAndLoad(psionicWave, "Sounds/SFX/Cards/psionic_wave.wav", []() {
			int n = (int)(0.98f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			SVFilter bp;
			float p1 = 0, p2 = 0, lfo = 0;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / (float)n;
				float env = std::sin(kPi * u) * (1.0f - 0.25f * u);
				lfo += (7.5f + 10.0f * u) / kSampleRate;
				float f = 145.0f + 420.0f * std::sin(kPi * u) + 32.0f * std::sin(kTwoPi * lfo);
				p1 += f / kSampleRate;
				p2 += (f * 2.015f) / kSampleRate;
				float raw = oscSawQ(p1, 12.0f) * 0.62f + oscPulse(p2, 0.35f) * 0.38f;
				buf[i] = bp.process(raw, 420.0f + 1650.0f * std::sin(kPi * u), 0.42f, 1) * env;
			}
			mixVoice(buf, 0.12f, makeChoirNote(293.66f, 0.68f, 880.0f, 0.38f), 0.45f);
			addEchoTail(buf, 0.14f, 0.48f, 0.46f, 4400.0f);
			finalizeRetro(buf, 0.85f, 0.006f, 0.035f, 2, 10, 0.50f, 9400.0f);
			return buf;
		});

		ensureAndLoad(poison, "Sounds/SFX/Cards/poison.wav", []() {
			std::vector<float> buf((int)(0.56f * kSampleRate), 0.0f);
			std::mt19937 rng(909);
			for (int b = 0; b < 8; ++b) {
				float st = b * 0.052f + (float)(rng() % 18) * 0.001f;
				float fStart = 280.0f + (float)(rng() % 380);
				int bn = (int)(0.09f * kSampleRate);
				std::vector<float> bub(bn, 0.0f);
				float p = 0;
				for (int i = 0; i < bn; ++i) {
					float u = (float)i / (float)bn;
					p += (fStart + 490.0f * u * u) / kSampleRate;
					bub[i] = (oscTri4(p) * 0.72f + oscPulse(p, 0.25f) * 0.28f) * std::sin(kPi * u);
				}
				mixVoice(buf, st, bub, 0.68f);
			}
			// Subtle acid sizzle bed
			mixVoice(buf, 0.00f, makeNoiseSweep(0.48f, 2400.0f, 1500.0f, 0.62f, 2, 11000.0f, 14.0f, 0.3f, false, 969), 0.28f);
			finalizeRetro(buf, 0.82f, 0.002f, 0.025f, 3, 9, 0.60f, 8400.0f);
			return buf;
		});

		// ====================================================================
		// 8. HOLY & RESTORATION
		// ====================================================================
		ensureAndLoad(smite, "Sounds/SFX/Cards/smite.wav", []() {
			std::vector<float> buf((int)(0.74f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroPunch(230.0f, 42.0f, 0.065f, 0.36f, 12.0f, 0.72f, 1001, 0.55f), 0.85f);
			mixVoice(buf, 0.00f, makeHornNote(293.66f, 0.56f, 0.015f, 0.62f), 0.72f);
			mixVoice(buf, 0.00f, makeRetroBell(587.33f, 0.64f, 5.2f, 2.0f, 1.8f, 8.0f, 0.25f), 0.64f);
			mixVoice(buf, 0.025f, makeRetroBell(880.00f, 0.62f, 5.4f, 2.0f, 1.6f, 8.5f, 0.22f), 0.62f);
			mixVoice(buf, 0.045f, makeRetroBell(1174.66f, 0.60f, 5.8f, 2.0f, 1.4f, 9.0f, 0.20f), 0.54f);
			addEchoTail(buf, 0.11f, 0.44f, 0.46f, 5200.0f);
			finalizeRetro(buf, 0.88f, 0.002f, 0.032f, 2, 10, 0.46f, 10800.0f);
			return buf;
		});

		ensureAndLoad(burstOfLight, "Sounds/SFX/Cards/burst_of_light.wav", []() {
			std::vector<float> buf((int)(0.68f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeNoiseSweep(0.24f, 900.0f, 4200.0f, 0.55f, 2, 15000.0f, 0.0f, 0.0f, false, 1021), 0.36f);
			mixVoice(buf, 0.00f, makeRetroBell(659.25f, 0.58f, 6.2f, 2.0f, 1.7f, 9.0f, 0.26f), 0.68f);
			mixVoice(buf, 0.03f, makeRetroBell(987.77f, 0.54f, 6.4f, 2.0f, 1.6f, 9.5f, 0.24f), 0.66f);
			mixVoice(buf, 0.06f, makeSparkleBurst(1318.51f, 4, 0.035f, 0.22f, 1022), 0.42f);
			addEchoTail(buf, 0.10f, 0.45f, 0.44f, 5600.0f);
			finalizeRetro(buf, 0.84f, 0.002f, 0.03f, 2, 10, 0.46f, 11200.0f);
			return buf;
		});

		ensureAndLoad(heal, "Sounds/SFX/Cards/heal.wav", []() {
			std::vector<float> buf((int)(0.84f * kSampleRate), 0.0f);
			float notes[] = { 440.00f, 554.37f, 659.25f, 880.00f };
			for (int k = 0; k < 4; ++k) {
				mixVoice(buf, k * 0.072f, makeRetroBell(notes[k], 0.58f, 6.2f, 2.0f, 1.0f, 10.0f, 0.20f, 0.006f), 0.68f);
			}
			mixVoice(buf, 0.05f, makeChoirNote(440.00f, 0.62f, 860.0f, 0.34f), 0.40f);
			mixVoice(buf, 0.22f, makeSparkleBurst(880.00f, 3, 0.045f, 0.20f, 1031), 0.28f);
			addEchoTail(buf, 0.12f, 0.44f, 0.44f, 5000.0f);
			finalizeRetro(buf, 0.78f, 0.003f, 0.035f, 2, 10, 0.44f, 10600.0f);
			return buf;
		});

		ensureAndLoad(fullRestore, "Sounds/SFX/Cards/full_restore.wav", []() {
			std::vector<float> buf((int)(1.15f * kSampleRate), 0.0f);
			float notes[] = { 440.00f, 554.37f, 659.25f, 880.00f, 1108.73f, 1318.51f };
			for (int k = 0; k < 6; ++k) {
				mixVoice(buf, k * 0.068f, makeRetroBell(notes[k], 0.76f, 4.8f, 2.0f, 1.2f, 8.5f, 0.22f, 0.006f), 0.66f);
			}
			mixVoice(buf, 0.06f, makeChoirNote(220.00f, 0.85f, 760.0f, 0.35f), 0.45f);
			mixVoice(buf, 0.26f, makeSparkleBurst(1318.51f, 5, 0.04f, 0.24f, 1032), 0.36f);
			addEchoTail(buf, 0.13f, 0.48f, 0.50f, 5400.0f);
			finalizeRetro(buf, 0.84f, 0.003f, 0.04f, 2, 10, 0.42f, 11000.0f);
			return buf;
		});

		ensureAndLoad(potion, "Sounds/SFX/Cards/potion.wav", []() {
			std::vector<float> buf((int)(0.48f * kSampleRate), 0.0f);
			// Cork pop
			mixVoice(buf, 0.00f, makeWoodTap(820.0f, 340.0f, 0.055f, 72.0f, 1800.0f, 0.42f, 1002), 0.85f);
			// Three hollow retro glugs
			for (int g = 0; g < 3; ++g) {
				int gn = (int)(0.092f * kSampleRate);
				std::vector<float> gulp(gn, 0.0f);
				float p = 0;
				float base = 240.0f + g * 35.0f;
				for (int i = 0; i < gn; ++i) {
					float u = (float)i / (float)gn;
					p += (base + 340.0f * u * u) / kSampleRate;
					gulp[i] = oscTri4(p) * std::sin(kPi * u);
				}
				mixVoice(buf, 0.075f + g * 0.098f, gulp, 0.78f);
			}
			mixVoice(buf, 0.30f, makeSparkleBurst(987.77f, 2, 0.035f, 0.14f, 1033), 0.26f);
			finalizeRetro(buf, 0.80f, 0.001f, 0.02f, 2, 10, 0.54f, 9200.0f);
			return buf;
		});

		ensureAndLoad(cleanse, "Sounds/SFX/Cards/cleanse.wav", []() {
			std::vector<float> buf((int)(0.74f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeNoiseSweep(0.28f, 1600.0f, 4400.0f, 0.58f, 2, 15000.0f, 0.0f, 0.0f, false, 1034), 0.32f);
			float notes[] = { 783.99f, 1046.50f, 1318.51f, 1567.98f };
			for (int k = 0; k < 4; ++k) {
				mixVoice(buf, k * 0.052f, makeRetroBell(notes[k], 0.50f, 8.0f, 2.0f, 1.3f, 12.0f, 0.22f), 0.68f);
			}
			addEchoTail(buf, 0.095f, 0.44f, 0.46f, 5800.0f);
			finalizeRetro(buf, 0.80f, 0.002f, 0.028f, 2, 10, 0.46f, 11200.0f);
			return buf;
		});

		// ====================================================================
		// 9. DEFENCES, BUFFS, SUMMONS & FORMS
		// ====================================================================
		ensureAndLoad(defBlock, "Sounds/SFX/Cards/def_block.wav", []() {
			std::vector<float> buf((int)(0.28f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroPunch(230.0f, 70.0f, 0.032f, 0.16f, 26.0f, 0.55f, 1101, 0.45f), 0.85f);
			mixVoice(buf, 0.00f, makeMetalClang(480.0f, 0.24f, 17.0f, 0.45f, 1121), 0.55f);
			finalizeRetro(buf, 0.84f, 0.001f, 0.018f, 3, 9, 0.58f, 8600.0f);
			return buf;
		});

		ensureAndLoad(defBarrier, "Sounds/SFX/Cards/def_barrier.wav", []() {
			std::vector<float> buf((int)(0.64f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroBell(523.25f, 0.56f, 6.8f, 2.0f, 1.8f, 9.0f, 0.26f), 0.66f);
			mixVoice(buf, 0.04f, makeRetroBell(783.99f, 0.52f, 6.8f, 2.0f, 1.6f, 9.5f, 0.24f), 0.64f);
			mixVoice(buf, 0.02f, makeChoirNote(261.63f, 0.48f, 780.0f, 0.34f), 0.40f);
			addEchoTail(buf, 0.10f, 0.44f, 0.46f, 5000.0f);
			finalizeRetro(buf, 0.80f, 0.002f, 0.028f, 2, 10, 0.48f, 10400.0f);
			return buf;
		});

		ensureAndLoad(defHolyBlock, "Sounds/SFX/Cards/def_holy_block.wav", []() {
			std::vector<float> buf((int)(0.64f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroBell(587.33f, 0.58f, 5.8f, 2.0f, 1.4f, 8.5f, 0.22f), 0.72f);
			mixVoice(buf, 0.03f, makeRetroBell(880.00f, 0.54f, 5.8f, 2.0f, 1.3f, 8.8f, 0.20f), 0.66f);
			mixVoice(buf, 0.00f, makeMetalClang(1174.66f, 0.30f, 14.0f, 0.25f, 1122), 0.30f);
			addRetroRoom(buf, 0.9f, 0.28f, 5000.0f);
			finalizeRetro(buf, 0.80f, 0.002f, 0.028f, 2, 10, 0.46f, 10600.0f);
			return buf;
		});

		ensureAndLoad(defWard, "Sounds/SFX/Cards/def_ward.wav", []() {
			std::vector<float> buf((int)(0.58f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeMetalClang(220.00f, 0.52f, 6.2f, 0.28f, 1123), 0.72f);
			mixVoice(buf, 0.03f, makeChoirNote(329.63f, 0.48f, 660.0f, 0.45f), 0.52f);
			addRetroRoom(buf, 0.9f, 0.28f, 3800.0f);
			finalizeRetro(buf, 0.82f, 0.003f, 0.028f, 2, 10, 0.50f, 8800.0f);
			return buf;
		});

		ensureAndLoad(luck, "Sounds/SFX/Cards/luck.wav", []() {
			std::vector<float> buf((int)(0.64f * kSampleRate), 0.0f);
			float notes[] = { 659.25f, 830.61f, 987.77f, 1318.51f };
			for (int k = 0; k < 4; ++k) {
				mixVoice(buf, k * 0.052f, makeRetroBell(notes[k], 0.36f, 8.6f, 2.0f, 1.3f, 12.0f, 0.30f), 0.68f);
			}
			mixVoice(buf, 0.14f, makeSparkleBurst(1318.51f, 4, 0.032f, 0.16f, 1124), 0.35f);
			finalizeRetro(buf, 0.78f, 0.002f, 0.024f, 2, 10, 0.48f, 10800.0f);
			return buf;
		});

		ensureAndLoad(maxHealth, "Sounds/SFX/Cards/max_health.wav", []() {
			std::vector<float> buf((int)(0.74f * kSampleRate), 0.0f);
			// Double heartbeat thump + warm rising fifth chord
			mixVoice(buf, 0.00f, makeRetroPunch(115.0f, 42.0f, 0.045f, 0.15f, 24.0f, 0.22f, 1102, 0.30f), 0.85f);
			mixVoice(buf, 0.13f, makeRetroPunch(130.0f, 46.0f, 0.045f, 0.18f, 22.0f, 0.22f, 1103, 0.35f), 0.92f);
			mixVoice(buf, 0.14f, makeRetroBell(523.25f, 0.52f, 5.8f, 2.0f, 1.3f, 9.0f, 0.24f), 0.62f);
			mixVoice(buf, 0.21f, makeRetroBell(783.99f, 0.48f, 5.8f, 2.0f, 1.2f, 9.0f, 0.22f), 0.66f);
			addRetroRoom(buf, 0.8f, 0.24f, 4400.0f);
			finalizeRetro(buf, 0.84f, 0.002f, 0.03f, 2, 10, 0.48f, 9800.0f);
			return buf;
		});

		ensureAndLoad(replicate, "Sounds/SFX/Cards/replicate.wav", []() {
			std::vector<float> buf((int)(0.64f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroBell(783.99f, 0.32f, 9.5f, 2.0f, 1.5f, 12.0f, 0.32f), 0.72f);
			mixVoice(buf, 0.105f, makeRetroBell(783.99f, 0.36f, 8.2f, 2.0f, 1.5f, 12.0f, 0.32f), 0.58f);
			mixVoice(buf, 0.21f, makeRetroBell(1174.66f, 0.38f, 8.0f, 2.0f, 1.4f, 12.0f, 0.28f), 0.56f);
			finalizeRetro(buf, 0.78f, 0.002f, 0.025f, 2, 10, 0.50f, 10600.0f);
			return buf;
		});

		ensureAndLoad(hasten, "Sounds/SFX/Cards/hasten.wav", []() {
			int n = (int)(0.48f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			float p = 0;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / (float)n;
				float f = 240.0f + 1020.0f * u * u;
				p += f / kSampleRate;
				buf[i] = (oscTri4(p) * 0.6f + oscPulse(p, 0.25f) * 0.4f) * std::sin(kPi * u);
			}
			mixVoice(buf, 0.00f, makeNoiseSweep(0.42f, 600.0f, 3400.0f, 0.48f, 1, 13000.0f, 0.0f, 0.0f, false, 1126), 0.45f);
			mixVoice(buf, 0.16f, makeSparkleBurst(987.77f, 3, 0.03f, 0.12f, 1127), 0.32f);
			finalizeRetro(buf, 0.80f, 0.002f, 0.02f, 2, 10, 0.55f, 10400.0f);
			return buf;
		});

		ensureAndLoad(timeVortex, "Sounds/SFX/Cards/time_vortex.wav", []() {
			int n = (int)(0.98f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			float p = 0, lfo = 0;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / (float)n;
				lfo += (6.0f + 20.0f * u) / kSampleRate;
				float f = 320.0f + 125.0f * std::sin(kTwoPi * lfo);
				p += f / kSampleRate;
				buf[i] = (oscTri4(p) * 0.58f + oscOrgan(p * 1.5f) * 0.42f) * std::sin(kPi * u) * 0.72f;
			}
			for (int k = 0; k < 5; ++k) {
				mixVoice(buf, 0.09f + k * 0.16f, makeWoodTap(1550.0f, 620.0f, 0.04f, 95.0f, 2600.0f, 0.45f, 1104 + k), 0.58f);
			}
			addEchoTail(buf, 0.14f, 0.48f, 0.48f, 4400.0f);
			finalizeRetro(buf, 0.84f, 0.005f, 0.035f, 2, 10, 0.52f, 9400.0f);
			return buf;
		});

		ensureAndLoad(mindTheft, "Sounds/SFX/Cards/mind_theft.wav", []() {
			int n = (int)(0.44f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			float p = 0;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / (float)n;
				float f = 720.0f - 460.0f * u + 28.0f * std::sin(u * 38.0f);
				p += f / kSampleRate;
				buf[i] = (oscTri4(p) * 0.62f + oscPulse(p * 1.005f, 0.22f) * 0.38f) * std::sin(kPi * u) * 0.72f;
			}
			mixVoice(buf, 0.08f, makeRetroBell(415.30f, 0.32f, 9.5f, 2.0f, 1.4f, 11.0f, 0.22f), 0.52f);
			finalizeRetro(buf, 0.78f, 0.002f, 0.022f, 2, 10, 0.52f, 9200.0f);
			return buf;
		});

		ensureAndLoad(teleportBlink, "Sounds/SFX/Cards/teleport_blink.wav", []() {
			int n = (int)(0.28f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			float p = 0;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / (float)n;
				float f = 1040.0f * std::exp(-u * 2.4f);
				p += f / kSampleRate;
				buf[i] = (oscPulse(p, 0.25f) * 0.48f + oscTri4(p) * 0.52f) * (1.0f - u);
			}
			mixVoice(buf, 0.00f, makeNoiseSweep(0.20f, 3200.0f, 650.0f, 0.48f, 1, 14000.0f, 0.0f, 0.0f, true, 1141), 0.38f);
			finalizeRetro(buf, 0.78f, 0.001f, 0.018f, 2, 9, 0.58f, 9800.0f);
			return buf;
		});

		ensureAndLoad(teleportAppear, "Sounds/SFX/Cards/teleport_appear.wav", []() {
			int n = (int)(0.38f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			float p = 0;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / (float)n;
				float f = 260.0f + 820.0f * std::pow(u, 0.58f);
				p += f / kSampleRate;
				buf[i] = (oscTri4(p) * 0.6f + oscPulse(p, 0.25f) * 0.4f) * std::sin(kPi * u);
			}
			mixVoice(buf, 0.07f, makeRetroBell(1046.50f, 0.28f, 11.0f, 2.0f, 1.5f, 14.0f, 0.26f), 0.58f);
			mixVoice(buf, 0.00f, makeNoiseSweep(0.24f, 620.0f, 3200.0f, 0.5f, 1, 14000.0f, 0.0f, 0.0f, false, 1142), 0.32f);
			finalizeRetro(buf, 0.82f, 0.002f, 0.022f, 2, 9, 0.56f, 10200.0f);
			return buf;
		});

		ensureAndLoad(summon, "Sounds/SFX/Cards/summon.wav", []() {
			std::vector<float> buf((int)(0.74f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroPunch(115.0f, 40.0f, 0.14f, 0.48f, 7.6f, 0.45f, 1201, 0.48f), 0.84f);
			mixVoice(buf, 0.04f, makeChoirNote(246.94f, 0.62f, 720.0f, 0.52f), 0.60f);
			mixVoice(buf, 0.08f, makeRetroBell(329.63f, 0.58f, 6.2f, 2.0f, 1.5f, 9.0f, 0.24f), 0.62f);
			mixVoice(buf, 0.15f, makeRetroBell(493.88f, 0.54f, 6.2f, 2.0f, 1.5f, 9.0f, 0.22f), 0.66f);
			addEchoTail(buf, 0.115f, 0.44f, 0.46f, 4600.0f);
			finalizeRetro(buf, 0.85f, 0.003f, 0.032f, 2, 10, 0.48f, 9600.0f);
			return buf;
		});

		ensureAndLoad(minionDeath, "Sounds/SFX/Cards/minion_death.wav", []() {
			int n = (int)(0.56f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			float p = 0;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / (float)n;
				float f = 490.0f * std::exp(-u * 1.9f);
				p += f / kSampleRate;
				buf[i] = (oscTri4(p) * 0.65f + oscPulse(p, 0.22f) * 0.35f) * std::exp(-u * 3.4f);
			}
			mixVoice(buf, 0.00f, makeNoiseSweep(0.32f, 1500.0f, 320.0f, 0.55f, 1, 9000.0f, 0.0f, 0.0f, false, 1211), 0.44f);
			addEchoTail(buf, 0.105f, 0.40f, 0.40f, 3800.0f);
			finalizeRetro(buf, 0.78f, 0.002f, 0.025f, 3, 9, 0.58f, 8400.0f);
			return buf;
		});

		ensureAndLoad(resurrect, "Sounds/SFX/Cards/resurrect.wav", []() {
			std::vector<float> buf((int)(1.05f * kSampleRate), 0.0f);
			float notes[] = { 392.00f, 493.88f, 587.33f, 783.99f, 987.77f };
			for (int k = 0; k < 5; ++k) {
				mixVoice(buf, k * 0.078f, makeRetroBell(notes[k], 0.74f, 4.8f, 2.0f, 1.5f, 8.0f, 0.24f), 0.68f);
			}
			mixVoice(buf, 0.04f, makeChoirNote(196.00f, 0.85f, 680.0f, 0.45f), 0.55f);
			mixVoice(buf, 0.22f, makeSparkleBurst(987.77f, 4, 0.04f, 0.22f, 1212), 0.34f);
			addEchoTail(buf, 0.125f, 0.48f, 0.50f, 5200.0f);
			finalizeRetro(buf, 0.86f, 0.003f, 0.04f, 2, 10, 0.44f, 10600.0f);
			return buf;
		});

		ensureAndLoad(deathSpell, "Sounds/SFX/Cards/death_spell.wav", []() {
			std::vector<float> buf((int)(1.12f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeMetalClang(146.83f, 1.00f, 3.0f, 0.38f, 1213), 0.88f);
			mixVoice(buf, 0.00f, makeChoirNote(155.56f, 0.92f, 480.0f, 0.55f), 0.60f); // eerie minor-2nd tension
			mixVoice(buf, 0.02f, makeRetroPunch(104.0f, 32.0f, 0.18f, 0.68f, 4.8f, 0.35f, 1214, 0.55f), 0.78f);
			addEchoTail(buf, 0.165f, 0.48f, 0.52f, 3200.0f);
			finalizeRetro(buf, 0.88f, 0.003f, 0.05f, 2, 10, 0.52f, 7800.0f);
			return buf;
		});

		ensureAndLoad(sleepStatus, "Sounds/SFX/Cards/sleep.wav", []() {
			std::vector<float> buf((int)(0.74f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroBell(587.33f, 0.46f, 7.2f, 2.0f, 0.6f, 12.0f, 0.14f, 0.007f), 0.62f);
			mixVoice(buf, 0.16f, makeRetroBell(440.00f, 0.52f, 6.2f, 2.0f, 0.5f, 12.0f, 0.14f, 0.008f), 0.68f);
			mixVoice(buf, 0.28f, makeChoirNote(293.66f, 0.40f, 540.0f, 0.25f), 0.35f);
			addRetroRoom(buf, 0.9f, 0.28f, 3600.0f);
			finalizeRetro(buf, 0.72f, 0.004f, 0.032f, 2, 10, 0.44f, 8200.0f);
			return buf;
		});

		ensureAndLoad(earthquake, "Sounds/SFX/Cards/earthquake.wav", []() {
			int n = (int)(1.40f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			LFSRNoise nGen; nGen.seed(1301);
			SVFilter lp;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / (float)n;
				float env = std::sin(kPi * u) * (0.72f + 0.28f * std::sin(u * 44.0f));
				buf[i] = lp.process(nGen.next(3200.0f), 125.0f + 45.0f * std::sin(u * 18.0f), 0.5f, 0) * env * 1.15f;
			}
			mixVoice(buf, 0.10f, makeRetroPunch(98.0f, 26.0f, 0.12f, 0.42f, 7.6f, 0.72f, 1302, 0.65f), 0.78f);
			mixVoice(buf, 0.52f, makeRetroPunch(92.0f, 26.0f, 0.12f, 0.42f, 7.6f, 0.72f, 1303, 0.65f), 0.72f);
			mixVoice(buf, 0.28f, makeWoodTap(260.0f, 70.0f, 0.24f, 15.0f, 680.0f, 0.9f, 1311), 0.42f);
			finalizeRetro(buf, 0.92f, 0.008f, 0.05f, 3, 9, 0.66f, 4400.0f);
			return buf;
		});

		ensureAndLoad(magicHand, "Sounds/SFX/Cards/magic_hand.wav", []() {
			std::vector<float> buf((int)(0.52f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroPunch(165.0f, 42.0f, 0.09f, 0.36f, 10.5f, 0.80f, 1304, 0.60f), 0.85f);
			mixVoice(buf, 0.04f, makeRetroBell(392.00f, 0.38f, 8.5f, 2.0f, 1.5f, 11.0f, 0.26f), 0.52f);
			mixVoice(buf, 0.09f, makeNoiseSweep(0.24f, 620.0f, 1650.0f, 0.52f, 1, 10000.0f, 0.0f, 0.0f, false, 1314), 0.35f);
			finalizeRetro(buf, 0.84f, 0.002f, 0.025f, 2, 10, 0.54f, 8800.0f);
			return buf;
		});

		ensureAndLoad(transformTortoise, "Sounds/SFX/Cards/transform_tortoise.wav", []() {
			std::vector<float> buf((int)(0.56f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroPunch(138.0f, 36.0f, 0.09f, 0.38f, 9.8f, 0.72f, 1305, 0.60f), 0.92f);
			mixVoice(buf, 0.05f, makeWoodTap(320.0f, 110.0f, 0.18f, 20.0f, 640.0f, 0.75f, 1315), 0.60f);
			mixVoice(buf, 0.08f, makeRetroBell(246.94f, 0.42f, 8.0f, 2.0f, 1.3f, 10.0f, 0.28f), 0.52f);
			finalizeRetro(buf, 0.86f, 0.002f, 0.026f, 3, 9, 0.60f, 7600.0f);
			return buf;
		});

		ensureAndLoad(transformGhost, "Sounds/SFX/Cards/transform_ghost.wav", []() {
			std::vector<float> buf((int)(0.64f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeChoirNote(380.0f, 0.56f, 860.0f, 0.58f), 0.72f);
			mixVoice(buf, 0.04f, makeChoirNote(560.0f, 0.50f, 1180.0f, 0.42f), 0.52f);
			mixVoice(buf, 0.00f, makeNoiseSweep(0.48f, 320.0f, 1480.0f, 0.45f, 1, 9500.0f, 14.0f, 0.35f, false, 1316), 0.48f);
			addEchoTail(buf, 0.115f, 0.45f, 0.46f, 4400.0f);
			finalizeRetro(buf, 0.80f, 0.005f, 0.032f, 2, 10, 0.50f, 9200.0f);
			return buf;
		});

		ensureAndLoad(tortoiseSpike, "Sounds/SFX/Cards/tortoise_spike.wav", []() {
			std::vector<float> buf((int)(0.34f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroPunch(380.0f, 86.0f, 0.032f, 0.19f, 22.0f, 0.85f, 1306, 0.60f), 0.90f);
			mixVoice(buf, 0.01f, makeMetalClang(1480.0f, 0.24f, 20.0f, 0.55f, 1317), 0.52f);
			finalizeRetro(buf, 0.86f, 0.001f, 0.018f, 3, 9, 0.60f, 9600.0f);
			return buf;
		});

		// ====================================================================
		// 10. ADDITIONAL UI, CARD, STATUS & SYSTEM SFX
		// ====================================================================
		ensureAndLoad(cardCancel, "Sounds/SFX/Hand/card_cancel.wav", []() {
			std::vector<float> buf((int)(0.22f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeNoiseSweep(0.18f, 1750.0f, 520.0f, 0.58f, 1, 11000.0f, 0.0f, 0.0f, false, 1401), 0.72f);
			mixVoice(buf, 0.02f, makeWoodTap(340.0f, 135.0f, 0.12f, 32.0f, 780.0f, 0.45f, 1402), 0.60f);
			finalizeRetro(buf, 0.68f, 0.002f, 0.016f, 2, 10, 0.54f, 8600.0f);
			return buf;
		});

		ensureAndLoad(menuOpen, "Sounds/SFX/UI/menu_open.wav", []() {
			std::vector<float> buf((int)(0.25f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroBell(493.88f, 0.15f, 17.0f, 2.0f, 1.0f, 18.0f, 0.28f), 0.52f);
			mixVoice(buf, 0.042f, makeRetroBell(659.25f, 0.19f, 14.5f, 2.0f, 1.1f, 16.0f, 0.28f), 0.64f);
			mixVoice(buf, 0.00f, makeNoiseSweep(0.08f, 1400.0f, 2800.0f, 0.6f, 1, 13000.0f, 0.0f, 0.0f, false, 1425), 0.22f);
			finalizeRetro(buf, 0.62f, 0.001f, 0.015f, 2, 10, 0.50f, 9600.0f);
			return buf;
		});

		ensureAndLoad(draftToggle, "Sounds/SFX/Hand/draft_toggle.wav", []() {
			std::vector<float> buf((int)(0.09f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeWoodTap(820.0f, 310.0f, 0.07f, 64.0f, 1800.0f, 0.45f, 1403), 0.80f);
			mixVoice(buf, 0.00f, makeRetroBell(920.0f, 0.06f, 52.0f, 2.0f, 0.9f, 55.0f, 0.30f, 0.0f), 0.45f);
			finalizeRetro(buf, 0.64f, 0.001f, 0.01f, 2, 10, 0.56f, 9400.0f);
			return buf;
		});

		ensureAndLoad(errorBuzz, "Sounds/SFX/UI/error_buzz.wav", []() {
			std::vector<float> buf((int)(0.26f * kSampleRate), 0.0f);
			// Gritty dual detuned retro pulse buzz
			auto makeBuzz = [](float f, float dur) {
				int n = (int)(dur * kSampleRate);
				std::vector<float> out(n, 0.0f);
				SVFilter lp;
				float p1 = 0, p2 = 0;
				for (int i = 0; i < n; ++i) {
					float t = (float)i / kSampleRate;
					p1 += f / kSampleRate;
					p2 += (f * 1.055f) / kSampleRate;
					float raw = oscPulse(p1, 0.35f) * 0.55f + oscPulse(p2, 0.5f) * 0.45f;
					out[i] = lp.process(raw, 920.0f, 0.7f, 0) * std::exp(-t * 14.0f);
				}
				return out;
			};
			mixVoice(buf, 0.00f, makeBuzz(165.0f, 0.10f), 0.82f);
			mixVoice(buf, 0.095f, makeBuzz(130.0f, 0.15f), 0.92f);
			finalizeRetro(buf, 0.70f, 0.001f, 0.015f, 3, 8, 0.62f, 5200.0f);
			return buf;
		});

		ensureAndLoad(chatPing, "Sounds/SFX/UI/chat_ping.wav", []() {
			std::vector<float> buf((int)(0.14f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroBell(740.0f, 0.12f, 28.0f, 2.0f, 0.8f, 32.0f, 0.25f, 0.0f), 0.78f);
			mixVoice(buf, 0.04f, makeRetroBell(1108.73f, 0.09f, 34.0f, 2.0f, 0.7f, 36.0f, 0.22f, 0.0f), 0.48f);
			finalizeRetro(buf, 0.50f, 0.001f, 0.012f, 2, 10, 0.50f, 10000.0f);
			return buf;
		});

		ensureAndLoad(lobbyJoin, "Sounds/SFX/UI/lobby_join.wav", []() {
			std::vector<float> buf((int)(0.38f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroBell(523.25f, 0.24f, 13.0f, 2.0f, 1.1f, 16.0f, 0.24f), 0.64f);
			mixVoice(buf, 0.075f, makeRetroBell(659.25f, 0.28f, 11.5f, 2.0f, 1.2f, 14.0f, 0.24f), 0.74f);
			addRetroRoom(buf, 0.75f, 0.22f, 4800.0f);
			finalizeRetro(buf, 0.68f, 0.002f, 0.02f, 2, 10, 0.48f, 10200.0f);
			return buf;
		});

		ensureAndLoad(matchStart, "Sounds/SFX/UI/match_start.wav", []() {
			std::vector<float> buf((int)(1.35f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroPunch(112.0f, 42.0f, 0.18f, 0.90f, 4.2f, 0.48f, 1406, 0.55f), 0.95f);
			mixVoice(buf, 0.00f, makeHornNote(110.0f, 1.18f, 0.04f, 0.72f), 0.80f);
			mixVoice(buf, 0.04f, makeHornNote(164.81f, 1.14f, 0.04f, 0.62f), 0.70f);
			mixVoice(buf, 0.06f, makeMetalClang(220.0f, 0.95f, 3.6f, 0.35f, 1426), 0.44f);
			addEchoTail(buf, 0.18f, 0.46f, 0.44f, 3800.0f);
			finalizeRetro(buf, 0.90f, 0.003f, 0.055f, 2, 10, 0.48f, 8800.0f);
			return buf;
		});

		ensureAndLoad(spellMiss, "Sounds/SFX/Cards/spell_miss.wav", []() {
			std::vector<float> buf((int)(0.28f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeNoiseSweep(0.24f, 760.0f, 150.0f, 0.62f, 0, 6200.0f, 0.0f, 0.0f, false, 1407), 0.82f);
			mixVoice(buf, 0.02f, makeWoodTap(260.0f, 100.0f, 0.12f, 26.0f, 480.0f, 0.42f, 1427), 0.40f);
			finalizeRetro(buf, 0.64f, 0.002f, 0.02f, 3, 9, 0.58f, 6400.0f);
			return buf;
		});

		ensureAndLoad(shieldAbsorb, "Sounds/SFX/Cards/shield_absorb.wav", []() {
			std::vector<float> buf((int)(0.26f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroPunch(520.0f, 210.0f, 0.022f, 0.11f, 34.0f, 0.55f, 1408, 0.42f), 0.72f);
			mixVoice(buf, 0.00f, makeMetalClang(1320.0f, 0.22f, 18.0f, 0.45f, 1428), 0.62f);
			finalizeRetro(buf, 0.80f, 0.001f, 0.018f, 2, 10, 0.54f, 9800.0f);
			return buf;
		});

		ensureAndLoad(statusBurnTick, "Sounds/SFX/Cards/status_burn_tick.wav", []() {
			int n = (int)(0.38f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			LFSRNoise n1, n2; n1.seed(1409); n2.seed(1429);
			SVFilter bp, lp;
			std::mt19937 rng(1430);
			for (int i = 0; i < n; ++i) {
				float u = (float)i / (float)n;
				float pop = (rng() % 95 == 0) ? (n1.next(14000.0f) * 3.2f) : 0.0f;
				float sizzle = bp.process(n1.next(11000.0f) * 0.58f + pop, 2150.0f, 0.55f, 1);
				float warmth = lp.process(n2.next(4400.0f), 380.0f, 0.6f, 0) * 0.65f;
				buf[i] = (sizzle + warmth) * std::sin(kPi * u);
			}
			finalizeRetro(buf, 0.74f, 0.002f, 0.02f, 3, 9, 0.62f, 7800.0f);
			return buf;
		});

		ensureAndLoad(statusExtinguish, "Sounds/SFX/Cards/status_extinguish.wav", []() {
			std::vector<float> buf((int)(0.44f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeNoiseSweep(0.40f, 3400.0f, 1150.0f, 0.68f, 2, 13000.0f, 0.0f, 0.0f, false, 1410), 0.85f);
			finalizeRetro(buf, 0.68f, 0.002f, 0.025f, 2, 10, 0.56f, 8800.0f);
			return buf;
		});

		ensureAndLoad(statusParalyze, "Sounds/SFX/Cards/status_paralyze.wav", []() {
			int n = (int)(0.32f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			LFSRNoise nGen; nGen.seed(1411);
			SVFilter bp;
			float car = 0.0f, mod = 0.0f;
			for (int i = 0; i < n; ++i) {
				float t = (float)i / kSampleRate;
				mod += 76.0f / kSampleRate;
				car += (410.0f + 260.0f * oscPulse(mod, 0.5f)) / kSampleRate;
				buf[i] = (oscPulse(car, 0.30f) * 0.45f + bp.process(nGen.next(13000.0f, true), 2700.0f, 0.48f, 1) * 0.55f) * std::exp(-t * 9.0f);
			}
			finalizeRetro(buf, 0.78f, 0.001f, 0.018f, 3, 9, 0.64f, 9200.0f);
			return buf;
		});

		ensureAndLoad(regenTick, "Sounds/SFX/Cards/regen_tick.wav", []() {
			std::vector<float> buf((int)(0.36f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroBell(1046.50f, 0.32f, 10.5f, 2.0f, 1.0f, 14.0f, 0.20f, 0.004f), 0.72f);
			mixVoice(buf, 0.04f, makeRetroBell(1567.98f, 0.26f, 13.0f, 2.0f, 0.8f, 16.0f, 0.16f, 0.0f), 0.38f);
			finalizeRetro(buf, 0.58f, 0.002f, 0.02f, 2, 10, 0.46f, 10800.0f);
			return buf;
		});

		ensureAndLoad(sleepWake, "Sounds/SFX/Cards/sleep_wake.wav", []() {
			std::vector<float> buf((int)(0.28f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroBell(587.33f, 0.16f, 16.0f, 2.0f, 1.1f, 18.0f, 0.24f), 0.62f);
			mixVoice(buf, 0.06f, makeRetroBell(880.00f, 0.20f, 13.5f, 2.0f, 1.2f, 16.0f, 0.22f), 0.72f);
			finalizeRetro(buf, 0.70f, 0.002f, 0.018f, 2, 10, 0.48f, 10200.0f);
			return buf;
		});

		ensureAndLoad(formBreak, "Sounds/SFX/Cards/form_break.wav", []() {
			std::vector<float> buf((int)(0.48f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroPunch(290.0f, 48.0f, 0.055f, 0.28f, 15.0f, 0.95f, 1412, 0.72f), 0.92f);
			mixVoice(buf, 0.015f, makeMetalClang(1240.0f, 0.24f, 18.0f, 0.55f, 1432), 0.52f);
			mixVoice(buf, 0.07f, makeRetroBell(880.0f, 0.28f, 15.0f, 2.756f, 1.6f, 16.0f, 0.22f), 0.45f);
			mixVoice(buf, 0.09f, makeNoiseSweep(0.22f, 2800.0f, 900.0f, 0.5f, 1, 13000.0f, 0.0f, 0.0f, false, 1433), 0.35f);
			finalizeRetro(buf, 0.86f, 0.001f, 0.025f, 3, 9, 0.62f, 9400.0f);
			return buf;
		});

		ensureAndLoad(suddenDeath, "Sounds/SFX/UI/sudden_death.wav", []() {
			std::vector<float> buf((int)(1.22f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroPunch(94.0f, 32.0f, 0.16f, 0.92f, 3.8f, 0.32f, 1413, 0.45f), 0.95f);
			mixVoice(buf, 0.00f, makeHornNote(98.0f, 1.08f, 0.03f, 0.78f), 0.82f);
			mixVoice(buf, 0.02f, makeHornNote(103.83f, 0.98f, 0.03f, 0.52f), 0.62f);
			mixVoice(buf, 0.04f, makeMetalClang(196.0f, 0.88f, 3.6f, 0.25f, 1434), 0.36f);
			finalizeRetro(buf, 0.90f, 0.004f, 0.05f, 2, 10, 0.50f, 7600.0f);
			return buf;
		});

		ensureAndLoad(achievementUnlock, "Sounds/SFX/UI/achievement.wav", []() {
			std::vector<float> buf((int)(1.05f * kSampleRate), 0.0f);
			float notes[] = { 783.99f, 987.77f, 1174.66f, 1567.98f };
			for (int k = 0; k < 4; ++k) {
				mixVoice(buf, k * 0.072f, makeRetroBell(notes[k], 0.66f, 5.8f, 2.0f, 1.5f, 9.0f, 0.25f), 0.68f);
			}
			mixVoice(buf, 0.21f, makeHornNote(392.00f, 0.62f, 0.02f, 0.42f), 0.48f);
			mixVoice(buf, 0.24f, makeSparkleBurst(1567.98f, 4, 0.038f, 0.22f, 1435), 0.38f);
			addEchoTail(buf, 0.115f, 0.45f, 0.44f, 5400.0f);
			finalizeRetro(buf, 0.82f, 0.002f, 0.035f, 2, 10, 0.44f, 11000.0f);
			return buf;
		});

		ensureAndLoad(levelUp, "Sounds/SFX/UI/level_up.wav", []() {
			std::vector<float> buf((int)(1.25f * kSampleRate), 0.0f);
			float notes[] = { 523.25f, 659.25f, 783.99f, 1046.50f, 1318.51f };
			for (int k = 0; k < 5; ++k) {
				mixVoice(buf, k * 0.075f, makeRetroBell(notes[k], 0.78f, 4.8f, 2.0f, 1.6f, 8.5f, 0.26f), 0.68f);
				if (k == 0 || k == 4) {
					mixVoice(buf, k * 0.075f, makeHornNote(notes[k] * 0.5f, (k == 4) ? 0.72f : 0.28f, 0.02f, 0.48f), 0.52f);
				}
			}
			mixVoice(buf, 0.30f, makeSparkleBurst(1046.50f, 5, 0.038f, 0.22f, 1436), 0.38f);
			addEchoTail(buf, 0.12f, 0.46f, 0.46f, 5400.0f);
			finalizeRetro(buf, 0.84f, 0.002f, 0.04f, 2, 10, 0.44f, 11000.0f);
			return buf;
		});

		ensureAndLoad(mapSave, "Sounds/SFX/UI/map_save.wav", []() {
			std::vector<float> buf((int)(0.40f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeWoodTap(420.0f, 150.0f, 0.12f, 28.0f, 920.0f, 0.48f, 1414), 0.74f);
			mixVoice(buf, 0.06f, makeRetroBell(659.25f, 0.30f, 11.0f, 2.0f, 1.1f, 14.0f, 0.22f), 0.68f);
			mixVoice(buf, 0.11f, makeRetroBell(987.77f, 0.24f, 13.0f, 2.0f, 1.0f, 16.0f, 0.20f), 0.42f);
			finalizeRetro(buf, 0.72f, 0.002f, 0.02f, 2, 10, 0.48f, 10000.0f);
			return buf;
		});

		ensureAndLoad(equipSkin, "Sounds/SFX/UI/equip_skin.wav", []() {
			std::vector<float> buf((int)(0.26f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeNoiseSweep(0.18f, 900.0f, 2100.0f, 0.62f, 1, 11000.0f, 0.0f, 0.0f, false, 1415), 0.68f);
			mixVoice(buf, 0.06f, makeWoodTap(720.0f, 280.0f, 0.06f, 65.0f, 1600.0f, 0.45f, 1437), 0.48f);
			mixVoice(buf, 0.07f, makeRetroBell(980.0f, 0.16f, 22.0f, 2.0f, 1.2f, 24.0f, 0.24f), 0.50f);
			finalizeRetro(buf, 0.70f, 0.001f, 0.016f, 2, 10, 0.52f, 9600.0f);
			return buf;
		});

		ensureAndLoad(amnesia, "Sounds/SFX/Cards/amnesia.wav", []() {
			int n = (int)(0.74f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			float p1 = 0.0f, p2 = 0.0f;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / (float)n;
				float f = 760.0f * std::exp(-u * 1.45f) + 120.0f + 22.0f * std::sin(u * 26.0f);
				p1 += f / kSampleRate;
				p2 += (f * 1.414f) / kSampleRate;
				buf[i] = (oscTri4(p1) * 0.62f + oscOrgan(p2) * 0.38f) * std::sin(kPi * u);
			}
			mixVoice(buf, 0.05f, makeNoiseSweep(0.45f, 1600.0f, 380.0f, 0.5f, 1, 8000.0f, 10.0f, 0.35f, false, 1438), 0.34f);
			addEchoTail(buf, 0.135f, 0.46f, 0.46f, 3800.0f);
			finalizeRetro(buf, 0.80f, 0.004f, 0.032f, 2, 10, 0.52f, 8800.0f);
			return buf;
		});

		ensureAndLoad(buffCast, "Sounds/SFX/Cards/buff_cast.wav", []() {
			std::vector<float> buf((int)(0.58f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroBell(392.00f, 0.44f, 7.2f, 2.0f, 1.4f, 10.0f, 0.28f), 0.62f);
			mixVoice(buf, 0.055f, makeRetroBell(587.33f, 0.44f, 7.2f, 2.0f, 1.4f, 10.0f, 0.26f), 0.68f);
			mixVoice(buf, 0.11f, makeRetroBell(783.99f, 0.42f, 7.5f, 2.0f, 1.5f, 10.0f, 0.24f), 0.60f);
			mixVoice(buf, 0.02f, makeNoiseSweep(0.26f, 520.0f, 2400.0f, 0.5f, 1, 11000.0f, 0.0f, 0.0f, false, 1439), 0.28f);
			finalizeRetro(buf, 0.78f, 0.002f, 0.026f, 2, 10, 0.48f, 10400.0f);
			return buf;
		});

		ensureAndLoad(sprintDash, "Sounds/SFX/Cards/sprint_dash.wav", []() {
			std::vector<float> buf((int)(0.32f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeNoiseSweep(0.28f, 620.0f, 3200.0f, 0.42f, 1, 13000.0f, 0.0f, 0.0f, false, 1416), 0.90f);
			mixVoice(buf, 0.00f, makeWoodTap(280.0f, 110.0f, 0.08f, 40.0f, 920.0f, 0.65f, 1440), 0.55f);
			mixVoice(buf, 0.09f, makeWoodTap(340.0f, 130.0f, 0.07f, 46.0f, 1100.0f, 0.60f, 1441), 0.45f);
			finalizeRetro(buf, 0.80f, 0.001f, 0.018f, 2, 10, 0.56f, 9800.0f);
			return buf;
		});

		ensureAndLoad(earthquakeCrash, "Sounds/SFX/Cards/earthquake_crash.wav", []() {
			std::vector<float> buf((int)(0.42f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroPunch(130.0f, 28.0f, 0.085f, 0.39f, 10.5f, 1.0f, 1417, 0.80f), 1.0f);
			mixVoice(buf, 0.02f, makeWoodTap(280.0f, 75.0f, 0.22f, 16.0f, 720.0f, 0.95f, 1442), 0.55f);
			finalizeRetro(buf, 0.90f, 0.001f, 0.028f, 3, 9, 0.68f, 5800.0f);
			return buf;
		});

		ensureAndLoad(assistantReroll, "Sounds/SFX/Cards/assistant_reroll.wav", []() {
			std::vector<float> buf((int)(0.36f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeWoodTap(1020.0f, 340.0f, 0.06f, 65.0f, 1900.0f, 0.52f, 1418), 0.72f);
			mixVoice(buf, 0.075f, makeRetroBell(987.77f, 0.18f, 16.0f, 2.0f, 1.2f, 18.0f, 0.24f), 0.66f);
			mixVoice(buf, 0.125f, makeRetroBell(1318.51f, 0.22f, 14.0f, 2.0f, 1.3f, 16.0f, 0.24f), 0.76f);
			finalizeRetro(buf, 0.74f, 0.001f, 0.02f, 2, 10, 0.50f, 10400.0f);
			return buf;
		});

		ensureAndLoad(golemForge, "Sounds/SFX/Cards/golem_forge.wav", []() {
			std::vector<float> buf((int)(0.54f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroPunch(158.0f, 34.0f, 0.07f, 0.34f, 11.5f, 0.85f, 1419, 0.72f), 0.92f);
			mixVoice(buf, 0.015f, makeMetalClang(440.0f, 0.46f, 8.5f, 0.68f, 1443), 0.78f);
			addRetroRoom(buf, 0.9f, 0.28f, 4400.0f);
			finalizeRetro(buf, 0.86f, 0.001f, 0.028f, 3, 9, 0.60f, 9400.0f);
			return buf;
		});

		ensureAndLoad(initiativeTie, "Sounds/SFX/UI/initiative_tie.wav", []() {
			std::vector<float> buf((int)(0.38f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeRetroPunch(190.0f, 76.0f, 0.05f, 0.16f, 22.0f, 0.42f, 1420, 0.42f), 0.86f);
			mixVoice(buf, 0.00f, makeWoodTap(520.0f, 220.0f, 0.08f, 36.0f, 1100.0f, 0.50f, 1444), 0.42f);
			mixVoice(buf, 0.14f, makeRetroPunch(215.0f, 88.0f, 0.05f, 0.20f, 19.0f, 0.42f, 1421, 0.45f), 0.92f);
			mixVoice(buf, 0.14f, makeWoodTap(580.0f, 240.0f, 0.09f, 34.0f, 1200.0f, 0.52f, 1445), 0.46f);
			finalizeRetro(buf, 0.82f, 0.001f, 0.022f, 2, 10, 0.54f, 8800.0f);
			return buf;
		});
	}
};

} // namespace ProceduralSfx
