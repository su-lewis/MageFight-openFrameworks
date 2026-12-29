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

// --- DSP HELPERS ---
struct SVFilter {
	float low = 0.0f;
	float band = 0.0f;
	void reset() { low = band = 0.0f; }
	// mode: 0 = LP, 1 = BP, 2 = HP
	float process(float in, float cutoffHz, float q = 0.7f, int mode = 0) {
		float f = 2.0f * std::sin(kPi * std::clamp(cutoffHz, 20.0f, 18000.0f) / (float)kSampleRate);
		low += f * band;
		float high = in - low - q * band;
		band += f * high;
		if (mode == 1) return band;
		if (mode == 2) return high;
		return low;
	}
};

inline void finalizeBuffer(std::vector<float> & buf, float peakTarget = 0.85f, float fadeInSec = 0.003f, float fadeOutSec = 0.015f) {
	if (buf.empty()) return;
	int n = (int)buf.size();
	int fadeIn = std::min(n / 4, std::max(1, (int)(fadeInSec * kSampleRate)));
	int fadeOut = std::min(n / 3, std::max(1, (int)(fadeOutSec * kSampleRate)));

	for (int i = 0; i < fadeIn; ++i)
		buf[i] *= (float)i / (float)fadeIn;
	for (int i = 0; i < fadeOut; ++i)
		buf[n - 1 - i] *= (float)i / (float)fadeOut;

	float maxVal = 0.0001f;
	for (float s : buf)
		maxVal = std::max(maxVal, std::abs(s));
	float gain = peakTarget / maxVal;
	for (float & s : buf)
		s = std::tanh(s * gain * 1.15f) / std::tanh(1.15f);
}

inline void addEchoTail(std::vector<float> & buf, float delaySec, float feedback, float wet) {
	int delaySamples = std::max(1, (int)(delaySec * kSampleRate));
	for (size_t i = delaySamples; i < buf.size(); ++i) {
		buf[i] += buf[i - delaySamples] * feedback * wet;
	}
}

inline void mixVoice(std::vector<float> & dst, float startSec, const std::vector<float> & src, float gain = 1.0f) {
	int offset = std::max(0, (int)(startSec * kSampleRate));
	for (size_t i = 0; i < src.size(); ++i) {
		size_t idx = (size_t)offset + i;
		if (idx < dst.size()) dst[idx] += src[i] * gain;
	}
}

inline std::vector<float> makeChimeNote(float freqHz, float durSec, float decayRate, float brightness = 0.35f) {
	int n = std::max(1, (int)(durSec * kSampleRate));
	std::vector<float> out(n, 0.0f);
	float p1 = 0, p2 = 0, p3 = 0;
	for (int i = 0; i < n; ++i) {
		float t = (float)i / kSampleRate;
		float env = std::exp(-t * decayRate) * std::min(1.0f, t / 0.004f);
		p1 += kTwoPi * freqHz / kSampleRate;
		p2 += kTwoPi * (freqHz * 2.0f) / kSampleRate;
		p3 += kTwoPi * (freqHz * 3.01f) / kSampleRate;
		out[i] = (std::sin(p1) + std::sin(p2) * brightness + std::sin(p3) * (brightness * 0.35f) * std::exp(-t * decayRate * 1.8f)) * env;
	}
	return out;
}

inline std::vector<float> makeImpactThud(float startHz, float endHz, float sweepSec, float durSec, float decayRate, float noiseAmt, uint32_t seed) {
	int n = std::max(1, (int)(durSec * kSampleRate));
	std::vector<float> out(n, 0.0f);
	std::mt19937 rng(seed);
	std::uniform_real_distribution<float> nd(-1.0f, 1.0f);
	SVFilter lp;
	float phase = 0.0f;
	for (int i = 0; i < n; ++i) {
		float t = (float)i / kSampleRate;
		float u = std::min(1.0f, t / std::max(0.001f, sweepSec));
		float f = startHz + (endHz - startHz) * std::pow(u, 0.55f);
		phase += kTwoPi * f / kSampleRate;
		float body = std::sin(phase) * std::exp(-t * decayRate);
		float crack = lp.process(nd(rng), 1400.0f * (1.0f - 0.6f * u) + 180.0f, 0.8f, 0) * std::exp(-t * decayRate * 2.2f);
		out[i] = body + crack * noiseAmt;
	}
	return out;
}

// --- SOUND BANK ---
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

		// 1. DICE ROLL (Wooden/bone dice clatter)
		ensureAndLoad(diceRoll, "Sounds/SFX/DiceCoin/dice_roll.wav", []() {
			std::vector<float> buf((int)(0.72f * kSampleRate), 0.0f);
			std::mt19937 rng(101);
			float times[] = { 0.00f, 0.07f, 0.15f, 0.25f, 0.37f, 0.52f };
			float gains[] = { 0.70f, 0.95f, 0.85f, 0.65f, 0.48f, 0.30f };
			for (int k = 0; k < 6; ++k) {
				float pitch = 950.0f + (float)(rng() % 550);
				auto tap = makeChimeNote(pitch, 0.045f, 95.0f, 0.4f);
				auto thud = makeImpactThud(420.0f, 160.0f, 0.02f, 0.04f, 90.0f, 0.6f, 200 + k);
				mixVoice(buf, times[k], tap, gains[k] * 0.45f);
				mixVoice(buf, times[k], thud, gains[k] * 0.75f);
			}
			finalizeBuffer(buf, 0.80f, 0.002f, 0.02f);
			return buf;
		});

		// 2. COIN FLIP (Bright silver ring + spin flutter)
		ensureAndLoad(coinFlip, "Sounds/SFX/DiceCoin/coin_flip.wav", []() {
			int n = (int)(0.65f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			float p1 = 0, p2 = 0;
			for (int i = 0; i < n; ++i) {
				float t = (float)i / kSampleRate;
				float env = std::exp(-t * 7.5f) * std::min(1.0f, t / 0.002f);
				float spin = 0.7f + 0.3f * std::sin(kTwoPi * 26.0f * t);
				p1 += kTwoPi * 2940.0f / kSampleRate;
				p2 += kTwoPi * 4420.0f / kSampleRate;
				buf[i] = (std::sin(p1) + 0.55f * std::sin(p2)) * env * spin;
			}
			finalizeBuffer(buf, 0.78f);
			return buf;
		});

		// 3. FOOTSTEPS (Light, Medium, Heavy x6 variations + Ghost Swoosh)
		stepLight.resize(6);
		stepMed.resize(6);
		stepHeavy.resize(6);
		for (int i = 0; i < 6; ++i) {
			float vOff = (float)i * 18.0f;
			ensureAndLoad(stepLight[i], "Sounds/SFX/Player/step_light_" + std::to_string(i + 1) + ".wav", [i, vOff]() {
				auto buf = makeImpactThud(260.0f + vOff, 95.0f, 0.03f, 0.11f, 38.0f, 0.55f, 300 + i);
				finalizeBuffer(buf, 0.70f, 0.002f, 0.015f);
				return buf;
			});
			ensureAndLoad(stepMed[i], "Sounds/SFX/Player/step_med_" + std::to_string(i + 1) + ".wav", [i, vOff]() {
				auto buf = makeImpactThud(170.0f + vOff * 0.6f, 58.0f, 0.045f, 0.16f, 26.0f, 0.50f, 400 + i);
				finalizeBuffer(buf, 0.80f, 0.002f, 0.02f);
				return buf;
			});
			ensureAndLoad(stepHeavy[i], "Sounds/SFX/Player/step_heavy_" + std::to_string(i + 1) + ".wav", [i, vOff]() {
				auto buf = makeImpactThud(110.0f + vOff * 0.4f, 34.0f, 0.07f, 0.24f, 16.0f, 0.45f, 500 + i);
				finalizeBuffer(buf, 0.90f, 0.003f, 0.03f);
				return buf;
			});
		}

		ensureAndLoad(ghostSwoosh, "Sounds/SFX/Player/ghost_swoosh.wav", []() {
			int n = (int)(0.26f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			std::mt19937 rng(0x6405751u);
			std::uniform_real_distribution<float> nd(-1.0f, 1.0f);
			SVFilter bp;
			float p1 = 0, p2 = 0;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / (n - 1);
				float env = std::pow(std::sin(kPi * u), 1.15f);
				float sweep = (u < 0.36f) ? (280.0f + 900.0f * (u / 0.36f)) : (1180.0f - 850.0f * ((u - 0.36f) / 0.64f));
				float air = bp.process(nd(rng), sweep, 0.48f, 1);
				p1 += kTwoPi * (220.0f - 60.0f * u) / kSampleRate;
				p2 += kTwoPi * (440.0f - 120.0f * u) / kSampleRate;
				buf[i] = (air * 0.85f + std::sin(p1) * 0.14f + std::sin(p2) * 0.05f) * env;
			}
			finalizeBuffer(buf, 0.76f);
			return buf;
		});

		// 4. HAND & CARD MOVEMENTS
		ensureAndLoad(cardHover, "Sounds/SFX/Hand/card_hover.wav", []() {
			int n = (int)(0.075f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			std::mt19937 rng(601);
			std::uniform_real_distribution<float> nd(-1.0f, 1.0f);
			SVFilter bp;
			for (int i = 0; i < n; ++i) {
				float t = (float)i / kSampleRate;
				float u = (float)i / n;
				float env = std::sin(kPi * u) * std::exp(-t * 25.0f);
				buf[i] = bp.process(nd(rng), 1800.0f + 1200.0f * u, 0.7f, 1) * env;
			}
			finalizeBuffer(buf, 0.55f, 0.002f, 0.01f);
			return buf;
		});

		ensureAndLoad(cardDraw, "Sounds/SFX/Hand/card_draw.wav", []() {
			int n = (int)(0.18f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			std::mt19937 rng(602);
			std::uniform_real_distribution<float> nd(-1.0f, 1.0f);
			SVFilter bp;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / n;
				float env = std::pow(std::sin(kPi * u), 0.8f);
				buf[i] = bp.process(nd(rng), 700.0f + 2200.0f * u, 0.55f, 1) * env;
			}
			finalizeBuffer(buf, 0.70f);
			return buf;
		});

		ensureAndLoad(cardDiscard, "Sounds/SFX/Hand/card_discard.wav", []() {
			int n = (int)(0.16f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			std::mt19937 rng(603);
			std::uniform_real_distribution<float> nd(-1.0f, 1.0f);
			SVFilter bp;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / n;
				float env = std::exp(-u * 4.5f) * std::min(1.0f, u / 0.08f);
				buf[i] = bp.process(nd(rng), 2200.0f - 1400.0f * u, 0.6f, 1) * env;
			}
			finalizeBuffer(buf, 0.68f);
			return buf;
		});

		ensureAndLoad(cardShuffle, "Sounds/SFX/Hand/card_shuffle.wav", []() {
			std::vector<float> buf((int)(0.58f * kSampleRate), 0.0f);
			std::mt19937 rng(604);
			std::uniform_real_distribution<float> nd(-1.0f, 1.0f);
			for (int k = 0; k < 12; ++k) {
				float st = 0.02f + k * 0.040f;
				int sn = (int)(0.035f * kSampleRate);
				std::vector<float> snap(sn, 0.0f);
				SVFilter bp;
				for (int i = 0; i < sn; ++i) {
					float u = (float)i / sn;
					snap[i] = bp.process(nd(rng), 1900.0f + (k % 3) * 350.0f, 0.65f, 1) * std::sin(kPi * u);
				}
				mixVoice(buf, st, snap, 0.7f + 0.3f * std::sin((float)k));
			}
			finalizeBuffer(buf, 0.75f);
			return buf;
		});

		ensureAndLoad(cardBurn, "Sounds/SFX/Hand/card_burn.wav", []() {
			int n = (int)(0.75f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			std::mt19937 rng(605);
			std::uniform_real_distribution<float> nd(-1.0f, 1.0f);
			SVFilter hp, lp;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / n;
				float env = std::sin(kPi * u) * (1.0f - 0.3f * u);
				float crackle = (rng() % 180 == 0) ? nd(rng) * 3.5f : 0.0f;
				float hiss = hp.process(nd(rng) * 0.6f + crackle, 2800.0f, 0.8f, 2);
				float ember = lp.process(nd(rng), 360.0f, 0.7f, 0) * 0.6f;
				buf[i] = (hiss + ember) * env;
			}
			finalizeBuffer(buf, 0.78f);
			return buf;
		});

		ensureAndLoad(draftPick, "Sounds/SFX/Hand/draft_pick.wav", []() {
			std::vector<float> buf((int)(0.35f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeChimeNote(587.33f, 0.22f, 14.0f), 0.7f);
			mixVoice(buf, 0.06f, makeChimeNote(880.00f, 0.28f, 12.0f), 0.85f);
			finalizeBuffer(buf, 0.75f);
			return buf;
		});

		// 5. UI, BOOK & TURN EVENTS
		ensureAndLoad(uiClick, "Sounds/SFX/UI/ui_click.wav", []() {
			auto buf = makeImpactThud(900.0f, 260.0f, 0.015f, 0.06f, 75.0f, 0.35f, 701);
			finalizeBuffer(buf, 0.68f, 0.001f, 0.01f);
			return buf;
		});

		ensureAndLoad(uiHover, "Sounds/SFX/UI/ui_hover.wav", []() {
			auto buf = makeChimeNote(1180.0f, 0.055f, 65.0f, 0.15f);
			finalizeBuffer(buf, 0.40f, 0.002f, 0.01f);
			return buf;
		});

		ensureAndLoad(bookOpen, "Sounds/SFX/UI/book_open.wav", []() {
			int n = (int)(0.54f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			std::mt19937 rng(703);
			std::uniform_real_distribution<float> nd(-1.0f, 1.0f);

			SVFilter lpWhoosh;
			SVFilter bpParchment;
			SVFilter lpMaster;

			// 1. Initial spine lift & leather flex thud as the tome opens
			auto spineThud = makeImpactThud(160.0f, 65.0f, 0.045f, 0.18f, 22.0f, 0.25f, 702);
			mixVoice(buf, 0.00f, spineThud, 0.70f);

			// 2. Multi-leaf parchment fanning & aerodynamic flutter as pages fan apart
			float brown = 0.0f;
			for (int i = 0; i < n; ++i) {
				float t = (float)i / kSampleRate;
				float u = (float)i / (float)n;

				float white = nd(rng);
				brown = (brown * 0.93f) + (white * 0.07f);
				float softNoise = brown * 0.85f + white * 0.05f;

				float whooshEnv = 0.0f;
				if (u > 0.08f && u < 0.75f) {
					float wu = (u - 0.08f) / 0.67f;
					whooshEnv = std::sin(wu * kPi);
					whooshEnv = std::pow(whooshEnv, 1.2f);
				}

				float flutter = 0.82f + 0.12f * std::sin(kTwoPi * 20.0f * t) + 0.06f * std::sin(kTwoPi * 36.0f * t);
				float sweepFreq = 350.0f + 600.0f * std::sin(std::clamp((u - 0.08f) / 0.67f, 0.0f, 1.0f) * kPi);
				float whoosh = lpWhoosh.process(softNoise, sweepFreq, 0.55f, 0) * whooshEnv * flutter;

				float fEnv = std::clamp(1.0f - std::abs(u - 0.32f) * 2.8f, 0.0f, 1.0f);
				float friction = bpParchment.process(brown + white * 0.08f, 720.0f, 0.70f, 1) * (fEnv * fEnv);

				buf[i] += lpMaster.process(whoosh * 0.65f + friction * 0.25f, 2200.0f, 0.65f, 0);
			}

			// 3. Heavy leather/wood cover landing flat on the desk
			auto deskLanding = makeImpactThud(120.0f, 38.0f, 0.06f, 0.20f, 18.0f, 0.20f, 707);
			mixVoice(buf, 0.34f, deskLanding, 0.75f);

			finalizeBuffer(buf, 0.58f, 0.010f, 0.035f);
			return buf;
		});

		ensureAndLoad(bookPageTurn, "Sounds/SFX/UI/book_page_turn.wav", []() {
			int n = (int)(0.42f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			std::mt19937 rng(704);
			std::uniform_real_distribution<float> nd(-1.0f, 1.0f);

			SVFilter lpSweep;
			SVFilter bpFriction;
			SVFilter lpMaster;

			float brown = 0.0f;
			for (int i = 0; i < n; ++i) {
				float t = (float)i / kSampleRate;
				float u = (float)i / (float)n;

				float white = nd(rng);
				brown = (brown * 0.93f) + (white * 0.07f);
				float softNoise = brown * 0.85f + white * 0.06f;

				float arcEnv = std::pow(std::sin(kPi * u), 1.25f);
				float flutter = 0.88f + 0.12f * std::sin(kTwoPi * 16.0f * t);
				float sweepCutoff = 380.0f + 750.0f * std::sin(kPi * u);
				float whoosh = lpSweep.process(softNoise, sweepCutoff, 0.60f, 0) * arcEnv * flutter;

				float fEnv = std::clamp(1.0f - std::abs(u - 0.28f) * 3.0f, 0.0f, 1.0f);
				fEnv = fEnv * fEnv;
				float friction = bpFriction.process(brown + white * 0.08f, 780.0f, 0.70f, 1) * fEnv;

				buf[i] = lpMaster.process(whoosh * 0.70f + friction * 0.30f, 2200.0f, 0.65f, 0);
			}

			auto landThud = makeImpactThud(125.0f, 42.0f, 0.035f, 0.13f, 28.0f, 0.35f, 706);
			mixVoice(buf, 0.24f, landThud, 0.50f);

			finalizeBuffer(buf, 0.52f, 0.012f, 0.035f);
			return buf;
		});

		// TURN START (Completely unique herald horn fanfare + timpani punch)
		ensureAndLoad(turnStart, "Sounds/SFX/UI/turn_start.wav", []() {
			int n = (int)(0.92f * kSampleRate);
			std::vector<float> buf(n, 0.0f);

			auto makeBrassNote = [](float freqHz, float durSec, float peakGain) {
				int sn = std::max(1, (int)(durSec * kSampleRate));
				std::vector<float> out(sn, 0.0f);
				SVFilter lp;
				float p1 = 0.0f, p2 = 0.0f, pSub = 0.0f;
				for (int i = 0; i < sn; ++i) {
					float t = (float)i / kSampleRate;
					float u = (float)i / (float)sn;
					float atk = std::min(1.0f, t / 0.025f);
					float rel = (u > 0.55f) ? std::pow(1.0f - (u - 0.55f) / 0.45f, 1.4f) : 1.0f;
					float env = atk * rel;

					p1 += kTwoPi * (freqHz * 0.996f) / kSampleRate;
					p2 += kTwoPi * (freqHz * 1.004f) / kSampleRate;
					pSub += kTwoPi * (freqHz * 0.5f) / kSampleRate;
					float saw1 = 2.0f * (std::fmod(p1 / kTwoPi, 1.0f)) - 1.0f;
					float saw2 = 2.0f * (std::fmod(p2 / kTwoPi, 1.0f)) - 1.0f;
					float triSub = 2.0f * std::abs(2.0f * std::fmod(pSub / kTwoPi, 1.0f) - 1.0f) - 1.0f;

					float cutoff = 520.0f + 1950.0f * std::sin(std::min(1.0f, u * 1.4f) * kPi);
					float horn = lp.process((saw1 + saw2) * 0.45f + triSub * 0.35f, cutoff, 0.65f, 0);
					out[i] = horn * env * peakGain;
				}
				return out;
			};

			mixVoice(buf, 0.00f, makeImpactThud(145.0f, 72.0f, 0.08f, 0.36f, 9.5f, 0.18f, 7901), 0.72f);
			mixVoice(buf, 0.01f, makeBrassNote(174.61f, 0.24f, 0.85f), 1.0f);
			mixVoice(buf, 0.14f, makeBrassNote(261.63f, 0.68f, 0.78f), 1.0f);
			mixVoice(buf, 0.14f, makeBrassNote(349.23f, 0.68f, 0.90f), 1.0f);

			addEchoTail(buf, 0.13f, 0.35f, 0.32f);
			finalizeBuffer(buf, 0.95f, 0.004f, 0.06f);
			return buf;
		});

		ensureAndLoad(endTurn, "Sounds/SFX/UI/end_turn.wav", []() {
			std::vector<float> buf((int)(0.32f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeChimeNote(440.00f, 0.18f, 14.0f, 0.2f), 0.65f);
			mixVoice(buf, 0.07f, makeChimeNote(293.66f, 0.24f, 12.0f, 0.2f), 0.75f);
			finalizeBuffer(buf, 0.72f);
			return buf;
		});

		ensureAndLoad(timerTick, "Sounds/SFX/UI/timer_tick.wav", []() {
			auto buf = makeImpactThud(1250.0f, 520.0f, 0.01f, 0.04f, 95.0f, 0.25f, 705);
			finalizeBuffer(buf, 0.50f, 0.001f, 0.008f);
			return buf;
		});

		ensureAndLoad(emotePop, "Sounds/SFX/UI/emote_pop.wav", []() {
			int n = (int)(0.12f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			float p = 0.0f;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / n;
				p += kTwoPi * (420.0f + 560.0f * u) / kSampleRate;
				buf[i] = std::sin(p) * std::sin(kPi * u);
			}
			finalizeBuffer(buf, 0.65f);
			return buf;
		});

		ensureAndLoad(victory, "Sounds/SFX/UI/victory.wav", []() {
			std::vector<float> buf((int)(1.5f * kSampleRate), 0.0f);
			float notes[] = { 392.00f, 493.88f, 587.33f, 783.99f };
			for (int k = 0; k < 4; ++k)
				mixVoice(buf, k * 0.11f, makeChimeNote(notes[k], 1.1f, 3.2f, 0.45f), 0.75f);
			addEchoTail(buf, 0.14f, 0.5f, 0.5f);
			finalizeBuffer(buf, 0.85f);
			return buf;
		});

		ensureAndLoad(defeat, "Sounds/SFX/UI/defeat.wav", []() {
			std::vector<float> buf((int)(1.4f * kSampleRate), 0.0f);
			float notes[] = { 329.63f, 293.66f, 246.94f, 196.00f };
			for (int k = 0; k < 4; ++k)
				mixVoice(buf, k * 0.18f, makeChimeNote(notes[k], 0.9f, 3.8f, 0.25f), 0.75f);
			addEchoTail(buf, 0.16f, 0.45f, 0.5f);
			finalizeBuffer(buf, 0.82f);
			return buf;
		});

		// 6. FLOATING KEYS
		ensureAndLoad(keyBronze, "Sounds/SFX/Keys/key_bronze.wav", []() {
			std::vector<float> buf((int)(0.55f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeChimeNote(523.25f, 0.35f, 10.0f, 0.4f), 0.7f);
			mixVoice(buf, 0.07f, makeChimeNote(659.25f, 0.42f, 9.0f, 0.4f), 0.8f);
			finalizeBuffer(buf, 0.75f);
			return buf;
		});

		ensureAndLoad(keySilver, "Sounds/SFX/Keys/key_silver.wav", []() {
			std::vector<float> buf((int)(0.70f * kSampleRate), 0.0f);
			float notes[] = { 659.25f, 783.99f, 987.77f };
			for (int k = 0; k < 3; ++k)
				mixVoice(buf, k * 0.065f, makeChimeNote(notes[k], 0.50f, 8.0f, 0.5f), 0.75f);
			addEchoTail(buf, 0.09f, 0.4f, 0.45f);
			finalizeBuffer(buf, 0.80f);
			return buf;
		});

		ensureAndLoad(keyGold, "Sounds/SFX/Keys/key_gold.wav", []() {
			std::vector<float> buf((int)(0.95f * kSampleRate), 0.0f);
			float notes[] = { 783.99f, 987.77f, 1174.66f, 1479.98f, 1567.98f };
			for (int k = 0; k < 5; ++k)
				mixVoice(buf, k * 0.055f, makeChimeNote(notes[k], 0.68f, 6.0f, 0.55f), 0.72f);
			addEchoTail(buf, 0.11f, 0.5f, 0.55f);
			finalizeBuffer(buf, 0.84f);
			return buf;
		});

		// 7. PHYSICAL & WEAPON CARDS
		ensureAndLoad(hitLight, "Sounds/SFX/Cards/hit_light.wav", []() {
			auto buf = makeImpactThud(240.0f, 65.0f, 0.04f, 0.18f, 24.0f, 0.85f, 801);
			finalizeBuffer(buf, 0.85f);
			return buf;
		});

		ensureAndLoad(hitHeavy, "Sounds/SFX/Cards/hit_heavy.wav", []() {
			auto buf = makeImpactThud(190.0f, 38.0f, 0.07f, 0.34f, 13.0f, 0.95f, 802);
			finalizeBuffer(buf, 0.92f);
			return buf;
		});

		ensureAndLoad(slash, "Sounds/SFX/Cards/slash.wav", []() {
			int n = (int)(0.26f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			std::mt19937 rng(803);
			std::uniform_real_distribution<float> nd(-1.0f, 1.0f);
			SVFilter bp;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / n;
				float env = std::pow(std::sin(kPi * u), 0.6f) * std::exp(-u * 2.5f);
				buf[i] = bp.process(nd(rng), 3600.0f - 2900.0f * u, 0.45f, 1) * env;
			}
			mixVoice(buf, 0.04f, makeChimeNote(2400.0f, 0.18f, 22.0f, 0.5f), 0.32f);
			finalizeBuffer(buf, 0.86f);
			return buf;
		});

		ensureAndLoad(stab, "Sounds/SFX/Cards/stab.wav", []() {
			std::vector<float> buf((int)(0.22f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeImpactThud(450.0f, 110.0f, 0.025f, 0.14f, 32.0f, 0.9f, 804), 0.9f);
			mixVoice(buf, 0.01f, makeChimeNote(3100.0f, 0.15f, 28.0f, 0.6f), 0.45f);
			finalizeBuffer(buf, 0.88f);
			return buf;
		});

		ensureAndLoad(shieldBash, "Sounds/SFX/Cards/shield_bash.wav", []() {
			std::vector<float> buf((int)(0.48f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeImpactThud(160.0f, 42.0f, 0.06f, 0.35f, 14.0f, 0.8f, 805), 0.95f);
			mixVoice(buf, 0.00f, makeChimeNote(620.0f, 0.42f, 11.0f, 0.65f), 0.55f);
			mixVoice(buf, 0.00f, makeChimeNote(980.0f, 0.36f, 14.0f, 0.50f), 0.35f);
			finalizeBuffer(buf, 0.90f);
			return buf;
		});

		ensureAndLoad(flail, "Sounds/SFX/Cards/flail.wav", []() {
			std::vector<float> buf((int)(0.52f * kSampleRate), 0.0f);
			for (int k = 0; k < 4; ++k)
				mixVoice(buf, k * 0.055f, makeChimeNote(1800.0f + k * 250.0f, 0.08f, 35.0f, 0.7f), 0.45f);
			mixVoice(buf, 0.18f, makeImpactThud(210.0f, 44.0f, 0.07f, 0.30f, 14.0f, 0.9f, 806), 0.95f);
			finalizeBuffer(buf, 0.88f);
			return buf;
		});

		ensureAndLoad(shootArrow, "Sounds/SFX/Cards/shoot_arrow.wav", []() {
			int n = (int)(0.34f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			std::mt19937 rng(807);
			std::uniform_real_distribution<float> nd(-1.0f, 1.0f);
			SVFilter bp;
			float p = 0;
			for (int i = 0; i < n; ++i) {
				float t = (float)i / kSampleRate;
				float u = (float)i / n;
				p += kTwoPi * (260.0f * std::exp(-t * 8.0f) + 95.0f) / kSampleRate;
				float twang = std::sin(p) * std::exp(-t * 18.0f) * 0.6f;
				float whistle = bp.process(nd(rng), 3200.0f - 1800.0f * u, 0.35f, 1) * std::sin(kPi * u);
				buf[i] = twang + whistle * 0.9f;
			}
			finalizeBuffer(buf, 0.82f);
			return buf;
		});

		ensureAndLoad(drainPunch, "Sounds/SFX/Cards/drain_punch.wav", []() {
			std::vector<float> buf((int)(0.45f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeImpactThud(210.0f, 48.0f, 0.06f, 0.24f, 18.0f, 0.85f, 808), 0.9f);
			mixVoice(buf, 0.06f, makeChimeNote(310.0f, 0.36f, 9.0f, 0.4f), 0.5f);
			mixVoice(buf, 0.14f, makeChimeNote(465.0f, 0.30f, 10.0f, 0.4f), 0.45f);
			finalizeBuffer(buf, 0.85f);
			return buf;
		});

		ensureAndLoad(vampireBite, "Sounds/SFX/Cards/vampire_bite.wav", []() {
			std::vector<float> buf((int)(0.38f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeImpactThud(520.0f, 130.0f, 0.02f, 0.12f, 36.0f, 0.9f, 809), 0.85f);
			mixVoice(buf, 0.08f, makeChimeNote(277.18f, 0.28f, 10.0f, 0.3f), 0.55f);
			finalizeBuffer(buf, 0.82f);
			return buf;
		});

		ensureAndLoad(rockCrush, "Sounds/SFX/Cards/rock_crush.wav", []() {
			std::vector<float> buf((int)(0.62f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeImpactThud(140.0f, 32.0f, 0.09f, 0.45f, 10.0f, 1.0f, 810), 1.0f);
			mixVoice(buf, 0.10f, makeImpactThud(320.0f, 90.0f, 0.05f, 0.25f, 18.0f, 1.0f, 811), 0.65f);
			mixVoice(buf, 0.22f, makeImpactThud(260.0f, 80.0f, 0.04f, 0.20f, 22.0f, 1.0f, 812), 0.45f);
			finalizeBuffer(buf, 0.92f);
			return buf;
		});

		ensureAndLoad(wallRise, "Sounds/SFX/Cards/wall_rise.wav", []() {
			int n = (int)(0.52f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			std::mt19937 rng(813);
			std::uniform_real_distribution<float> nd(-1.0f, 1.0f);
			SVFilter lp;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / n;
				float env = std::sin(kPi * u);
				buf[i] = lp.process(nd(rng), 220.0f + 240.0f * u, 0.6f, 0) * env;
			}
			mixVoice(buf, 0.38f, makeImpactThud(120.0f, 40.0f, 0.05f, 0.14f, 28.0f, 0.6f, 814), 0.7f);
			finalizeBuffer(buf, 0.85f);
			return buf;
		});

		// 8. ELEMENTAL & MAGIC SPELLS
		ensureAndLoad(fireball, "Sounds/SFX/Cards/fireball.wav", []() {
			int n = (int)(0.68f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			std::mt19937 rng(901);
			std::uniform_real_distribution<float> nd(-1.0f, 1.0f);
			SVFilter lp, bp;
			for (int i = 0; i < n; ++i) {
				float t = (float)i / kSampleRate;
				float u = (float)i / n;
				float env = std::min(1.0f, t / 0.03f) * std::exp(-t * 3.8f);
				float roar = lp.process(nd(rng), 620.0f * (1.0f - 0.6f * u) + 120.0f, 0.55f, 0);
				float crackle = bp.process(nd(rng), 2200.0f, 0.5f, 1) * 0.35f;
				buf[i] = (roar + crackle) * env;
			}
			mixVoice(buf, 0.00f, makeImpactThud(130.0f, 36.0f, 0.12f, 0.45f, 8.0f, 0.7f, 902), 0.75f);
			finalizeBuffer(buf, 0.90f);
			return buf;
		});

		ensureAndLoad(fireBurst, "Sounds/SFX/Cards/fire_burst.wav", []() {
			int n = (int)(0.52f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			std::mt19937 rng(903);
			std::uniform_real_distribution<float> nd(-1.0f, 1.0f);
			SVFilter lp;
			for (int i = 0; i < n; ++i) {
				float t = (float)i / kSampleRate;
				float env = std::exp(-t * 5.5f) * std::min(1.0f, t / 0.01f);
				buf[i] = lp.process(nd(rng), 880.0f * std::exp(-t * 3.0f) + 140.0f, 0.5f, 0) * env;
			}
			mixVoice(buf, 0.00f, makeImpactThud(160.0f, 40.0f, 0.08f, 0.35f, 11.0f, 0.8f, 904), 0.8f);
			finalizeBuffer(buf, 0.88f);
			return buf;
		});

		ensureAndLoad(shock, "Sounds/SFX/Cards/shock.wav", []() {
			int n = (int)(0.34f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			std::mt19937 rng(905);
			std::uniform_real_distribution<float> nd(-1.0f, 1.0f);
			SVFilter hp;
			float car = 0, mod = 0;
			for (int i = 0; i < n; ++i) {
				float t = (float)i / kSampleRate;
				float env = std::exp(-t * 11.0f) * std::min(1.0f, t / 0.003f);
				mod += kTwoPi * 115.0f / kSampleRate;
				car += kTwoPi * (740.0f + 520.0f * std::sin(mod)) / kSampleRate;
				float zap = std::sin(car) * 0.65f + hp.process(nd(rng), 2600.0f, 0.6f, 2) * 0.55f;
				buf[i] = zap * env;
			}
			finalizeBuffer(buf, 0.84f);
			return buf;
		});

		ensureAndLoad(chainLightning, "Sounds/SFX/Cards/chain_lightning.wav", []() {
			int n = (int)(0.75f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			std::mt19937 rng(906);
			std::uniform_real_distribution<float> nd(-1.0f, 1.0f);
			SVFilter bp;
			float car = 0, mod = 0;
			for (int i = 0; i < n; ++i) {
				float t = (float)i / kSampleRate;
				float env = std::exp(-t * 5.0f) * std::min(1.0f, t / 0.003f);
				mod += kTwoPi * 95.0f / kSampleRate;
				car += kTwoPi * (920.0f + 680.0f * std::sin(mod)) / kSampleRate;
				float arc = std::sin(car) * 0.5f + bp.process(nd(rng), 3200.0f - 1800.0f * (t / 0.75f), 0.4f, 1);
				buf[i] = arc * env;
			}
			mixVoice(buf, 0.00f, makeImpactThud(140.0f, 34.0f, 0.09f, 0.45f, 8.0f, 0.9f, 907), 0.85f);
			addEchoTail(buf, 0.09f, 0.45f, 0.45f);
			finalizeBuffer(buf, 0.88f);
			return buf;
		});

		ensureAndLoad(magicBolt, "Sounds/SFX/Cards/magic_bolt.wav", []() {
			int n = (int)(0.42f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			float p1 = 0, p2 = 0;
			for (int i = 0; i < n; ++i) {
				float t = (float)i / kSampleRate;
				float env = std::exp(-t * 9.0f) * std::min(1.0f, t / 0.005f);
				float f = 920.0f * std::exp(-t * 4.5f) + 220.0f;
				p1 += kTwoPi * f / kSampleRate;
				p2 += kTwoPi * (f * 1.5f) / kSampleRate;
				buf[i] = (std::sin(p1) + 0.45f * std::sin(p2)) * env;
			}
			addEchoTail(buf, 0.08f, 0.4f, 0.4f);
			finalizeBuffer(buf, 0.80f);
			return buf;
		});

		ensureAndLoad(magicBlast, "Sounds/SFX/Cards/magic_blast.wav", []() {
			std::vector<float> buf((int)(0.65f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeImpactThud(240.0f, 42.0f, 0.10f, 0.50f, 7.5f, 0.85f, 908), 0.9f);
			mixVoice(buf, 0.00f, makeChimeNote(587.33f, 0.45f, 8.0f, 0.6f), 0.55f);
			mixVoice(buf, 0.03f, makeChimeNote(880.00f, 0.40f, 9.0f, 0.5f), 0.45f);
			addEchoTail(buf, 0.10f, 0.45f, 0.5f);
			finalizeBuffer(buf, 0.88f);
			return buf;
		});

		ensureAndLoad(etherealJolt, "Sounds/SFX/Cards/ethereal_jolt.wav", []() {
			int n = (int)(0.48f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			float p1 = 0, lfo = 0;
			for (int i = 0; i < n; ++i) {
				float t = (float)i / kSampleRate;
				float env = std::exp(-t * 7.5f) * std::min(1.0f, t / 0.006f);
				lfo += kTwoPi * 34.0f / kSampleRate;
				p1 += kTwoPi * (660.0f + 160.0f * std::sin(lfo)) / kSampleRate;
				buf[i] = std::sin(p1) * env;
			}
			addEchoTail(buf, 0.09f, 0.45f, 0.5f);
			finalizeBuffer(buf, 0.80f);
			return buf;
		});

		ensureAndLoad(psionicWave, "Sounds/SFX/Cards/psionic_wave.wav", []() {
			int n = (int)(0.95f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			float p1 = 0, p2 = 0;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / n;
				float env = std::sin(kPi * u) * (1.0f - 0.3f * u);
				float f = 140.0f + 420.0f * std::sin(kPi * u);
				p1 += kTwoPi * f / kSampleRate;
				p2 += kTwoPi * (f * 2.02f) / kSampleRate;
				buf[i] = (std::sin(p1) * 0.7f + std::sin(p2) * 0.35f) * env;
			}
			addEchoTail(buf, 0.14f, 0.5f, 0.5f);
			finalizeBuffer(buf, 0.84f);
			return buf;
		});

		ensureAndLoad(poison, "Sounds/SFX/Cards/poison.wav", []() {
			std::vector<float> buf((int)(0.52f * kSampleRate), 0.0f);
			std::mt19937 rng(909);
			for (int b = 0; b < 7; ++b) {
				float st = b * 0.055f;
				float fStart = 320.0f + (float)(rng() % 380);
				int bn = (int)(0.09f * kSampleRate);
				std::vector<float> bub(bn, 0.0f);
				float p = 0;
				for (int i = 0; i < bn; ++i) {
					float u = (float)i / bn;
					p += kTwoPi * (fStart + 450.0f * u * u) / kSampleRate;
					bub[i] = std::sin(p) * std::sin(kPi * u);
				}
				mixVoice(buf, st, bub, 0.75f);
			}
			finalizeBuffer(buf, 0.80f);
			return buf;
		});

		// 9. HOLY & RESTORATION
		ensureAndLoad(smite, "Sounds/SFX/Cards/smite.wav", []() {
			std::vector<float> buf((int)(0.68f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeImpactThud(220.0f, 45.0f, 0.06f, 0.35f, 13.0f, 0.7f, 1001), 0.85f);
			mixVoice(buf, 0.00f, makeChimeNote(587.33f, 0.62f, 5.5f, 0.5f), 0.65f);
			mixVoice(buf, 0.02f, makeChimeNote(880.00f, 0.60f, 5.5f, 0.5f), 0.65f);
			mixVoice(buf, 0.04f, makeChimeNote(1174.66f, 0.58f, 6.0f, 0.5f), 0.55f);
			addEchoTail(buf, 0.11f, 0.45f, 0.5f);
			finalizeBuffer(buf, 0.86f);
			return buf;
		});

		ensureAndLoad(burstOfLight, "Sounds/SFX/Cards/burst_of_light.wav", []() {
			std::vector<float> buf((int)(0.62f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeChimeNote(659.25f, 0.55f, 6.5f, 0.55f), 0.7f);
			mixVoice(buf, 0.03f, makeChimeNote(987.77f, 0.52f, 6.5f, 0.55f), 0.7f);
			mixVoice(buf, 0.06f, makeChimeNote(1318.51f, 0.50f, 7.0f, 0.55f), 0.6f);
			addEchoTail(buf, 0.10f, 0.45f, 0.45f);
			finalizeBuffer(buf, 0.82f);
			return buf;
		});

		ensureAndLoad(heal, "Sounds/SFX/Cards/heal.wav", []() {
			std::vector<float> buf((int)(0.78f * kSampleRate), 0.0f);
			float notes[] = { 440.00f, 554.37f, 659.25f, 880.00f };
			for (int k = 0; k < 4; ++k)
				mixVoice(buf, k * 0.075f, makeChimeNote(notes[k], 0.55f, 6.5f, 0.25f), 0.7f);
			addEchoTail(buf, 0.12f, 0.45f, 0.5f);
			finalizeBuffer(buf, 0.76f);
			return buf;
		});

		ensureAndLoad(fullRestore, "Sounds/SFX/Cards/full_restore.wav", []() {
			std::vector<float> buf((int)(1.05f * kSampleRate), 0.0f);
			float notes[] = { 440.00f, 554.37f, 659.25f, 880.00f, 1108.73f, 1318.51f };
			for (int k = 0; k < 6; ++k)
				mixVoice(buf, k * 0.07f, makeChimeNote(notes[k], 0.72f, 5.0f, 0.35f), 0.68f);
			addEchoTail(buf, 0.13f, 0.5f, 0.55f);
			finalizeBuffer(buf, 0.82f);
			return buf;
		});

		ensureAndLoad(potion, "Sounds/SFX/Cards/potion.wav", []() {
			std::vector<float> buf((int)(0.45f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeImpactThud(720.0f, 340.0f, 0.02f, 0.06f, 65.0f, 0.3f, 1002), 0.85f);
			for (int g = 0; g < 3; ++g) {
				int gn = (int)(0.09f * kSampleRate);
				std::vector<float> gulp(gn, 0.0f);
				float p = 0;
				for (int i = 0; i < gn; ++i) {
					float u = (float)i / gn;
					p += kTwoPi * (260.0f + 320.0f * u * u) / kSampleRate;
					gulp[i] = std::sin(p) * std::sin(kPi * u);
				}
				mixVoice(buf, 0.08f + g * 0.10f, gulp, 0.75f);
			}
			finalizeBuffer(buf, 0.80f);
			return buf;
		});

		ensureAndLoad(cleanse, "Sounds/SFX/Cards/cleanse.wav", []() {
			std::vector<float> buf((int)(0.68f * kSampleRate), 0.0f);
			float notes[] = { 783.99f, 1046.50f, 1318.51f, 1567.98f };
			for (int k = 0; k < 4; ++k)
				mixVoice(buf, k * 0.055f, makeChimeNote(notes[k], 0.48f, 8.5f, 0.45f), 0.68f);
			addEchoTail(buf, 0.09f, 0.45f, 0.5f);
			finalizeBuffer(buf, 0.78f);
			return buf;
		});

		// 10. DEFENCES, BUFFS, SUMMONS & FORMS
		ensureAndLoad(defBlock, "Sounds/SFX/Cards/def_block.wav", []() {
			std::vector<float> buf((int)(0.26f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeImpactThud(220.0f, 75.0f, 0.03f, 0.16f, 26.0f, 0.5f, 1101), 0.85f);
			mixVoice(buf, 0.00f, makeChimeNote(510.0f, 0.22f, 18.0f, 0.5f), 0.45f);
			finalizeBuffer(buf, 0.82f);
			return buf;
		});

		ensureAndLoad(defBarrier, "Sounds/SFX/Cards/def_barrier.wav", []() {
			std::vector<float> buf((int)(0.58f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeChimeNote(523.25f, 0.52f, 7.0f, 0.45f), 0.65f);
			mixVoice(buf, 0.04f, makeChimeNote(783.99f, 0.50f, 7.0f, 0.45f), 0.65f);
			addEchoTail(buf, 0.10f, 0.45f, 0.5f);
			finalizeBuffer(buf, 0.78f);
			return buf;
		});

		ensureAndLoad(defHolyBlock, "Sounds/SFX/Cards/def_holy_block.wav", []() {
			std::vector<float> buf((int)(0.60f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeChimeNote(587.33f, 0.55f, 6.0f, 0.4f), 0.7f);
			mixVoice(buf, 0.03f, makeChimeNote(880.00f, 0.52f, 6.0f, 0.4f), 0.65f);
			finalizeBuffer(buf, 0.78f);
			return buf;
		});

		ensureAndLoad(defWard, "Sounds/SFX/Cards/def_ward.wav", []() {
			std::vector<float> buf((int)(0.52f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeChimeNote(220.00f, 0.48f, 6.5f, 0.35f), 0.75f);
			mixVoice(buf, 0.03f, makeChimeNote(329.63f, 0.45f, 7.0f, 0.35f), 0.60f);
			finalizeBuffer(buf, 0.80f);
			return buf;
		});

		ensureAndLoad(luck, "Sounds/SFX/Cards/luck.wav", []() {
			std::vector<float> buf((int)(0.58f * kSampleRate), 0.0f);
			float notes[] = { 659.25f, 830.61f, 987.77f, 1318.51f };
			for (int k = 0; k < 4; ++k)
				mixVoice(buf, k * 0.055f, makeChimeNote(notes[k], 0.35f, 9.0f, 0.4f), 0.7f);
			finalizeBuffer(buf, 0.76f);
			return buf;
		});

		ensureAndLoad(maxHealth, "Sounds/SFX/Cards/max_health.wav", []() {
			std::vector<float> buf((int)(0.68f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeImpactThud(110.0f, 45.0f, 0.04f, 0.14f, 26.0f, 0.1f, 1102), 0.8f);
			mixVoice(buf, 0.13f, makeImpactThud(125.0f, 48.0f, 0.04f, 0.16f, 24.0f, 0.1f, 1103), 0.9f);
			mixVoice(buf, 0.15f, makeChimeNote(523.25f, 0.48f, 6.0f, 0.3f), 0.6f);
			mixVoice(buf, 0.22f, makeChimeNote(783.99f, 0.44f, 6.0f, 0.3f), 0.65f);
			finalizeBuffer(buf, 0.82f);
			return buf;
		});

		ensureAndLoad(replicate, "Sounds/SFX/Cards/replicate.wav", []() {
			std::vector<float> buf((int)(0.58f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeChimeNote(783.99f, 0.30f, 10.0f, 0.45f), 0.7f);
			mixVoice(buf, 0.11f, makeChimeNote(783.99f, 0.35f, 8.5f, 0.45f), 0.5f);
			mixVoice(buf, 0.22f, makeChimeNote(1174.66f, 0.35f, 8.5f, 0.45f), 0.55f);
			finalizeBuffer(buf, 0.76f);
			return buf;
		});

		ensureAndLoad(hasten, "Sounds/SFX/Cards/hasten.wav", []() {
			int n = (int)(0.45f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			float p = 0;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / n;
				p += kTwoPi * (240.0f + 960.0f * u * u) / kSampleRate;
				buf[i] = std::sin(p) * std::sin(kPi * u);
			}
			finalizeBuffer(buf, 0.78f);
			return buf;
		});

		ensureAndLoad(timeVortex, "Sounds/SFX/Cards/time_vortex.wav", []() {
			int n = (int)(0.95f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			float p = 0, lfo = 0;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / n;
				lfo += kTwoPi * (6.0f + 18.0f * u) / kSampleRate;
				p += kTwoPi * (330.0f + 110.0f * std::sin(lfo)) / kSampleRate;
				buf[i] = std::sin(p) * std::sin(kPi * u) * 0.75f;
			}
			for (int k = 0; k < 4; ++k)
				mixVoice(buf, 0.10f + k * 0.17f, makeImpactThud(1400.0f, 600.0f, 0.01f, 0.04f, 95.0f, 0.2f, 1104 + k), 0.55f);
			addEchoTail(buf, 0.14f, 0.5f, 0.5f);
			finalizeBuffer(buf, 0.82f);
			return buf;
		});

		ensureAndLoad(mindTheft, "Sounds/SFX/Cards/mind_theft.wav", []() {
			int n = (int)(0.40f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			float p = 0;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / n;
				p += kTwoPi * (680.0f - 420.0f * u) / kSampleRate;
				buf[i] = std::sin(p) * std::sin(kPi * u) * 0.7f;
			}
			mixVoice(buf, 0.08f, makeChimeNote(415.30f, 0.30f, 10.0f, 0.3f), 0.5f);
			finalizeBuffer(buf, 0.76f);
			return buf;
		});

		ensureAndLoad(teleportBlink, "Sounds/SFX/Cards/teleport_blink.wav", []() {
			int n = (int)(0.26f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			float p = 0;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / n;
				p += kTwoPi * (980.0f * std::exp(-u * 2.2f)) / kSampleRate;
				buf[i] = std::sin(p) * (1.0f - u);
			}
			finalizeBuffer(buf, 0.76f);
			return buf;
		});

		ensureAndLoad(teleportAppear, "Sounds/SFX/Cards/teleport_appear.wav", []() {
			int n = (int)(0.34f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			float p = 0;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / n;
				p += kTwoPi * (260.0f + 780.0f * std::pow(u, 0.6f)) / kSampleRate;
				buf[i] = std::sin(p) * std::sin(kPi * u);
			}
			mixVoice(buf, 0.08f, makeChimeNote(1046.50f, 0.25f, 12.0f, 0.4f), 0.55f);
			finalizeBuffer(buf, 0.80f);
			return buf;
		});

		ensureAndLoad(summon, "Sounds/SFX/Cards/summon.wav", []() {
			std::vector<float> buf((int)(0.68f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeImpactThud(110.0f, 44.0f, 0.14f, 0.45f, 8.0f, 0.4f, 1201), 0.8f);
			mixVoice(buf, 0.06f, makeChimeNote(329.63f, 0.55f, 6.5f, 0.4f), 0.65f);
			mixVoice(buf, 0.14f, makeChimeNote(493.88f, 0.52f, 6.5f, 0.4f), 0.7f);
			addEchoTail(buf, 0.11f, 0.45f, 0.5f);
			finalizeBuffer(buf, 0.84f);
			return buf;
		});

		ensureAndLoad(minionDeath, "Sounds/SFX/Cards/minion_death.wav", []() {
			int n = (int)(0.52f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			float p = 0;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / n;
				p += kTwoPi * (480.0f * std::exp(-u * 1.8f)) / kSampleRate;
				buf[i] = std::sin(p) * std::exp(-u * 3.5f);
			}
			addEchoTail(buf, 0.10f, 0.4f, 0.45f);
			finalizeBuffer(buf, 0.76f);
			return buf;
		});

		ensureAndLoad(resurrect, "Sounds/SFX/Cards/resurrect.wav", []() {
			std::vector<float> buf((int)(0.95f * kSampleRate), 0.0f);
			float notes[] = { 392.00f, 493.88f, 587.33f, 783.99f, 987.77f };
			for (int k = 0; k < 5; ++k)
				mixVoice(buf, k * 0.08f, makeChimeNote(notes[k], 0.70f, 5.0f, 0.45f), 0.7f);
			addEchoTail(buf, 0.12f, 0.5f, 0.55f);
			finalizeBuffer(buf, 0.84f);
			return buf;
		});

		ensureAndLoad(deathSpell, "Sounds/SFX/Cards/death_spell.wav", []() {
			std::vector<float> buf((int)(1.05f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeChimeNote(146.83f, 0.95f, 3.2f, 0.55f), 0.9f);
			mixVoice(buf, 0.00f, makeChimeNote(220.00f, 0.85f, 3.8f, 0.45f), 0.6f);
			mixVoice(buf, 0.02f, makeChimeNote(155.56f, 0.80f, 4.2f, 0.35f), 0.45f);
			addEchoTail(buf, 0.16f, 0.5f, 0.55f);
			finalizeBuffer(buf, 0.86f);
			return buf;
		});

		ensureAndLoad(sleepStatus, "Sounds/SFX/Cards/sleep.wav", []() {
			std::vector<float> buf((int)(0.68f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeChimeNote(587.33f, 0.42f, 8.0f, 0.15f), 0.6f);
			mixVoice(buf, 0.16f, makeChimeNote(440.00f, 0.48f, 7.0f, 0.15f), 0.65f);
			finalizeBuffer(buf, 0.70f);
			return buf;
		});

		ensureAndLoad(earthquake, "Sounds/SFX/Cards/earthquake.wav", []() {
			int n = (int)(1.35f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			std::mt19937 rng(1301);
			std::uniform_real_distribution<float> nd(-1.0f, 1.0f);
			SVFilter lp;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / n;
				float env = std::sin(kPi * u) * (0.75f + 0.25f * std::sin(u * 40.0f));
				buf[i] = lp.process(nd(rng), 115.0f, 0.5f, 0) * env;
			}
			mixVoice(buf, 0.12f, makeImpactThud(95.0f, 28.0f, 0.12f, 0.40f, 8.0f, 0.7f, 1302), 0.7f);
			mixVoice(buf, 0.55f, makeImpactThud(90.0f, 28.0f, 0.12f, 0.40f, 8.0f, 0.7f, 1303), 0.65f);
			finalizeBuffer(buf, 0.90f);
			return buf;
		});

		ensureAndLoad(magicHand, "Sounds/SFX/Cards/magic_hand.wav", []() {
			std::vector<float> buf((int)(0.48f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeImpactThud(160.0f, 45.0f, 0.09f, 0.35f, 11.0f, 0.8f, 1304), 0.85f);
			mixVoice(buf, 0.05f, makeChimeNote(392.00f, 0.36f, 9.0f, 0.35f), 0.45f);
			finalizeBuffer(buf, 0.82f);
			return buf;
		});

		ensureAndLoad(transformTortoise, "Sounds/SFX/Cards/transform_tortoise.wav", []() {
			std::vector<float> buf((int)(0.52f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeImpactThud(130.0f, 38.0f, 0.09f, 0.38f, 10.0f, 0.7f, 1305), 0.9f);
			mixVoice(buf, 0.06f, makeChimeNote(246.94f, 0.40f, 9.0f, 0.4f), 0.5f);
			finalizeBuffer(buf, 0.84f);
			return buf;
		});

		ensureAndLoad(transformGhost, "Sounds/SFX/Cards/transform_ghost.wav", []() {
			int n = (int)(0.58f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			float p1 = 0, p2 = 0;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / n;
				p1 += kTwoPi * (380.0f + 140.0f * std::sin(u * 12.0f)) / kSampleRate;
				p2 += kTwoPi * (570.0f - 120.0f * u) / kSampleRate;
				buf[i] = (std::sin(p1) * 0.6f + std::sin(p2) * 0.4f) * std::sin(kPi * u);
			}
			addEchoTail(buf, 0.11f, 0.45f, 0.5f);
			finalizeBuffer(buf, 0.78f);
			return buf;
		});

		ensureAndLoad(tortoiseSpike, "Sounds/SFX/Cards/tortoise_spike.wav", []() {
			std::vector<float> buf((int)(0.30f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeImpactThud(360.0f, 90.0f, 0.03f, 0.18f, 24.0f, 0.85f, 1306), 0.9f);
			mixVoice(buf, 0.01f, makeChimeNote(1480.0f, 0.20f, 22.0f, 0.5f), 0.45f);
			finalizeBuffer(buf, 0.84f);
			return buf;
		});

		// 11. ADDITIONAL UI, CARD, STATUS & SYSTEM SFX
		ensureAndLoad(cardCancel, "Sounds/SFX/Hand/card_cancel.wav", []() {
			int n = (int)(0.20f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			std::mt19937 rng(1401);
			std::uniform_real_distribution<float> nd(-1.0f, 1.0f);
			SVFilter bp;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / n;
				buf[i] = bp.process(nd(rng), 1600.0f - 1050.0f * u, 0.6f, 1) * std::sin(kPi * u) * 0.7f;
			}
			mixVoice(buf, 0.02f, makeImpactThud(320.0f, 140.0f, 0.03f, 0.12f, 32.0f, 0.3f, 1402), 0.55f);
			finalizeBuffer(buf, 0.68f);
			return buf;
		});

		ensureAndLoad(menuOpen, "Sounds/SFX/UI/menu_open.wav", []() {
			std::vector<float> buf((int)(0.22f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeChimeNote(493.88f, 0.14f, 18.0f, 0.2f), 0.45f);
			mixVoice(buf, 0.04f, makeChimeNote(659.25f, 0.17f, 16.0f, 0.25f), 0.55f);
			finalizeBuffer(buf, 0.60f);
			return buf;
		});

		ensureAndLoad(draftToggle, "Sounds/SFX/Hand/draft_toggle.wav", []() {
			auto buf = makeImpactThud(760.0f, 310.0f, 0.015f, 0.07f, 62.0f, 0.3f, 1403);
			mixVoice(buf, 0.00f, makeChimeNote(920.0f, 0.055f, 55.0f, 0.2f), 0.35f);
			finalizeBuffer(buf, 0.62f, 0.001f, 0.01f);
			return buf;
		});

		ensureAndLoad(errorBuzz, "Sounds/SFX/UI/error_buzz.wav", []() {
			std::vector<float> buf((int)(0.24f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeImpactThud(195.0f, 125.0f, 0.05f, 0.09f, 32.0f, 0.35f, 1404), 0.8f);
			mixVoice(buf, 0.09f, makeImpactThud(160.0f, 95.0f, 0.06f, 0.12f, 26.0f, 0.35f, 1405), 0.9f);
			finalizeBuffer(buf, 0.68f);
			return buf;
		});

		ensureAndLoad(chatPing, "Sounds/SFX/UI/chat_ping.wav", []() {
			auto buf = makeChimeNote(740.0f, 0.11f, 34.0f, 0.12f);
			finalizeBuffer(buf, 0.48f, 0.002f, 0.015f);
			return buf;
		});

		ensureAndLoad(lobbyJoin, "Sounds/SFX/UI/lobby_join.wav", []() {
			std::vector<float> buf((int)(0.34f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeChimeNote(523.25f, 0.22f, 15.0f, 0.2f), 0.6f);
			mixVoice(buf, 0.08f, makeChimeNote(659.25f, 0.25f, 13.0f, 0.25f), 0.72f);
			finalizeBuffer(buf, 0.65f);
			return buf;
		});

		ensureAndLoad(matchStart, "Sounds/SFX/UI/match_start.wav", []() {
			int n = (int)(1.25f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			mixVoice(buf, 0.00f, makeImpactThud(108.0f, 44.0f, 0.18f, 0.85f, 4.5f, 0.45f, 1406), 0.95f);
			mixVoice(buf, 0.00f, makeChimeNote(110.0f, 1.15f, 3.0f, 0.55f), 0.65f);
			mixVoice(buf, 0.04f, makeChimeNote(164.81f, 1.10f, 3.2f, 0.45f), 0.55f);
			addEchoTail(buf, 0.18f, 0.48f, 0.45f);
			finalizeBuffer(buf, 0.88f);
			return buf;
		});

		ensureAndLoad(spellMiss, "Sounds/SFX/Cards/spell_miss.wav", []() {
			int n = (int)(0.26f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			std::mt19937 rng(1407);
			std::uniform_real_distribution<float> nd(-1.0f, 1.0f);
			SVFilter lp;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / n;
				buf[i] = lp.process(nd(rng), 650.0f * (1.0f - 0.65f * u) + 120.0f, 0.65f, 0) * std::exp(-u * 4.5f);
			}
			finalizeBuffer(buf, 0.62f);
			return buf;
		});

		ensureAndLoad(shieldAbsorb, "Sounds/SFX/Cards/shield_absorb.wav", []() {
			std::vector<float> buf((int)(0.24f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeImpactThud(540.0f, 220.0f, 0.02f, 0.10f, 36.0f, 0.55f, 1408), 0.72f);
			mixVoice(buf, 0.00f, makeChimeNote(1320.0f, 0.19f, 20.0f, 0.55f), 0.55f);
			finalizeBuffer(buf, 0.78f);
			return buf;
		});

		ensureAndLoad(statusBurnTick, "Sounds/SFX/Cards/status_burn_tick.wav", []() {
			int n = (int)(0.36f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			std::mt19937 rng(1409);
			std::uniform_real_distribution<float> nd(-1.0f, 1.0f);
			SVFilter bp, lp;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / n;
				float crack = (rng() % 110 == 0) ? nd(rng) * 3.0f : 0.0f;
				float sizzle = bp.process(nd(rng) * 0.6f + crack, 2100.0f, 0.55f, 1);
				float warmth = lp.process(nd(rng), 360.0f, 0.6f, 0) * 0.6f;
				buf[i] = (sizzle + warmth) * std::sin(kPi * u);
			}
			finalizeBuffer(buf, 0.72f);
			return buf;
		});

		ensureAndLoad(statusExtinguish, "Sounds/SFX/Cards/status_extinguish.wav", []() {
			int n = (int)(0.42f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			std::mt19937 rng(1410);
			std::uniform_real_distribution<float> nd(-1.0f, 1.0f);
			SVFilter hp;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / n;
				buf[i] = hp.process(nd(rng), 3200.0f - 1800.0f * u, 0.7f, 2) * std::pow(1.0f - u, 1.4f);
			}
			finalizeBuffer(buf, 0.66f);
			return buf;
		});

		ensureAndLoad(statusParalyze, "Sounds/SFX/Cards/status_paralyze.wav", []() {
			int n = (int)(0.30f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			std::mt19937 rng(1411);
			std::uniform_real_distribution<float> nd(-1.0f, 1.0f);
			SVFilter bp;
			float car = 0.0f, mod = 0.0f;
			for (int i = 0; i < n; ++i) {
				float t = (float)i / kSampleRate;
				mod += kTwoPi * 78.0f / kSampleRate;
				car += kTwoPi * (420.0f + 260.0f * std::sin(mod)) / kSampleRate;
				buf[i] = (std::sin(car) * 0.55f + bp.process(nd(rng), 2800.0f, 0.5f, 1) * 0.45f) * std::exp(-t * 9.5f);
			}
			finalizeBuffer(buf, 0.76f);
			return buf;
		});

		ensureAndLoad(regenTick, "Sounds/SFX/Cards/regen_tick.wav", []() {
			auto buf = makeChimeNote(1046.50f, 0.32f, 11.0f, 0.22f);
			finalizeBuffer(buf, 0.55f);
			return buf;
		});

		ensureAndLoad(sleepWake, "Sounds/SFX/Cards/sleep_wake.wav", []() {
			std::vector<float> buf((int)(0.26f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeChimeNote(587.33f, 0.14f, 18.0f, 0.25f), 0.6f);
			mixVoice(buf, 0.06f, makeChimeNote(880.00f, 0.18f, 15.0f, 0.25f), 0.7f);
			finalizeBuffer(buf, 0.68f);
			return buf;
		});

		ensureAndLoad(formBreak, "Sounds/SFX/Cards/form_break.wav", []() {
			std::vector<float> buf((int)(0.45f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeImpactThud(280.0f, 52.0f, 0.05f, 0.26f, 16.0f, 0.95f, 1412), 0.9f);
			mixVoice(buf, 0.02f, makeChimeNote(1240.0f, 0.22f, 19.0f, 0.6f), 0.45f);
			mixVoice(buf, 0.07f, makeChimeNote(880.0f, 0.26f, 16.0f, 0.5f), 0.40f);
			finalizeBuffer(buf, 0.84f);
			return buf;
		});

		ensureAndLoad(suddenDeath, "Sounds/SFX/UI/sudden_death.wav", []() {
			std::vector<float> buf((int)(1.15f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeImpactThud(92.0f, 34.0f, 0.16f, 0.90f, 4.0f, 0.25f, 1413), 0.95f);
			mixVoice(buf, 0.00f, makeChimeNote(98.0f, 1.05f, 3.0f, 0.35f), 0.7f);
			mixVoice(buf, 0.02f, makeChimeNote(103.83f, 0.95f, 3.4f, 0.3f), 0.45f);
			finalizeBuffer(buf, 0.88f);
			return buf;
		});

		ensureAndLoad(achievementUnlock, "Sounds/SFX/UI/achievement.wav", []() {
			std::vector<float> buf((int)(0.95f * kSampleRate), 0.0f);
			float notes[] = { 783.99f, 987.77f, 1174.66f, 1567.98f };
			for (int k = 0; k < 4; ++k)
				mixVoice(buf, k * 0.075f, makeChimeNote(notes[k], 0.62f, 6.2f, 0.4f), 0.7f);
			addEchoTail(buf, 0.11f, 0.45f, 0.45f);
			finalizeBuffer(buf, 0.80f);
			return buf;
		});

		ensureAndLoad(levelUp, "Sounds/SFX/UI/level_up.wav", []() {
			std::vector<float> buf((int)(1.15f * kSampleRate), 0.0f);
			float notes[] = { 523.25f, 659.25f, 783.99f, 1046.50f, 1318.51f };
			for (int k = 0; k < 5; ++k)
				mixVoice(buf, k * 0.08f, makeChimeNote(notes[k], 0.75f, 5.2f, 0.42f), 0.7f);
			addEchoTail(buf, 0.12f, 0.48f, 0.5f);
			finalizeBuffer(buf, 0.82f);
			return buf;
		});

		ensureAndLoad(mapSave, "Sounds/SFX/UI/map_save.wav", []() {
			std::vector<float> buf((int)(0.38f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeImpactThud(380.0f, 140.0f, 0.03f, 0.12f, 28.0f, 0.35f, 1414), 0.7f);
			mixVoice(buf, 0.06f, makeChimeNote(659.25f, 0.28f, 12.0f, 0.25f), 0.65f);
			finalizeBuffer(buf, 0.70f);
			return buf;
		});

		ensureAndLoad(equipSkin, "Sounds/SFX/UI/equip_skin.wav", []() {
			int n = (int)(0.22f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			std::mt19937 rng(1415);
			std::uniform_real_distribution<float> nd(-1.0f, 1.0f);
			SVFilter bp;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / n;
				buf[i] = bp.process(nd(rng), 950.0f + 900.0f * u, 0.65f, 1) * std::sin(kPi * u) * 0.65f;
			}
			mixVoice(buf, 0.07f, makeChimeNote(980.0f, 0.12f, 28.0f, 0.3f), 0.45f);
			finalizeBuffer(buf, 0.68f);
			return buf;
		});

		ensureAndLoad(amnesia, "Sounds/SFX/Cards/amnesia.wav", []() {
			int n = (int)(0.68f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			float p1 = 0.0f, p2 = 0.0f;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / n;
				float f = 760.0f * std::exp(-u * 1.4f) + 120.0f;
				p1 += kTwoPi * f / kSampleRate;
				p2 += kTwoPi * (f * 1.414f) / kSampleRate;
				buf[i] = (std::sin(p1) * 0.65f + std::sin(p2) * 0.35f) * std::sin(kPi * u);
			}
			addEchoTail(buf, 0.13f, 0.48f, 0.5f);
			finalizeBuffer(buf, 0.78f);
			return buf;
		});

		ensureAndLoad(buffCast, "Sounds/SFX/Cards/buff_cast.wav", []() {
			std::vector<float> buf((int)(0.52f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeChimeNote(392.00f, 0.42f, 7.5f, 0.35f), 0.6f);
			mixVoice(buf, 0.06f, makeChimeNote(587.33f, 0.42f, 7.5f, 0.35f), 0.65f);
			mixVoice(buf, 0.12f, makeChimeNote(783.99f, 0.38f, 8.0f, 0.35f), 0.55f);
			finalizeBuffer(buf, 0.76f);
			return buf;
		});

		ensureAndLoad(sprintDash, "Sounds/SFX/Cards/sprint_dash.wav", []() {
			int n = (int)(0.30f * kSampleRate);
			std::vector<float> buf(n, 0.0f);
			std::mt19937 rng(1416);
			std::uniform_real_distribution<float> nd(-1.0f, 1.0f);
			SVFilter bp;
			for (int i = 0; i < n; ++i) {
				float u = (float)i / n;
				buf[i] = bp.process(nd(rng), 650.0f + 2600.0f * u, 0.45f, 1) * std::pow(std::sin(kPi * u), 0.7f);
			}
			finalizeBuffer(buf, 0.78f);
			return buf;
		});

		ensureAndLoad(earthquakeCrash, "Sounds/SFX/Cards/earthquake_crash.wav", []() {
			auto buf = makeImpactThud(125.0f, 30.0f, 0.08f, 0.38f, 11.0f, 0.95f, 1417);
			finalizeBuffer(buf, 0.90f);
			return buf;
		});

		ensureAndLoad(assistantReroll, "Sounds/SFX/Cards/assistant_reroll.wav", []() {
			std::vector<float> buf((int)(0.32f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeImpactThud(980.0f, 320.0f, 0.015f, 0.06f, 65.0f, 0.4f, 1418), 0.7f);
			mixVoice(buf, 0.08f, makeChimeNote(987.77f, 0.16f, 18.0f, 0.3f), 0.65f);
			mixVoice(buf, 0.13f, makeChimeNote(1318.51f, 0.18f, 16.0f, 0.35f), 0.75f);
			finalizeBuffer(buf, 0.72f);
			return buf;
		});

		ensureAndLoad(golemForge, "Sounds/SFX/Cards/golem_forge.wav", []() {
			std::vector<float> buf((int)(0.48f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeImpactThud(150.0f, 36.0f, 0.07f, 0.34f, 12.0f, 0.85f, 1419), 0.92f);
			mixVoice(buf, 0.03f, makeChimeNote(440.0f, 0.38f, 11.0f, 0.6f), 0.50f);
			finalizeBuffer(buf, 0.84f);
			return buf;
		});

		ensureAndLoad(initiativeTie, "Sounds/SFX/UI/initiative_tie.wav", []() {
			std::vector<float> buf((int)(0.34f * kSampleRate), 0.0f);
			mixVoice(buf, 0.00f, makeImpactThud(185.0f, 80.0f, 0.05f, 0.16f, 22.0f, 0.35f, 1420), 0.85f);
			mixVoice(buf, 0.14f, makeImpactThud(210.0f, 92.0f, 0.05f, 0.18f, 20.0f, 0.35f, 1421), 0.92f);
			finalizeBuffer(buf, 0.80f);
			return buf;
		});
	}
};

} // namespace ProceduralSfx