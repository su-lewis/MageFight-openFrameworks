#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <map>
#include <random>

#ifdef _WIN32
	#include <windows.h>
	#include <bcrypt.h>
	#pragma comment(lib, "bcrypt.lib")
#endif

namespace SeedCommitReveal {

inline uint32_t rotr32(uint32_t x, uint32_t n) {
	return (x >> n) | (x << (32u - n));
}

inline void sha256(const uint8_t * data, size_t len, uint8_t outHash[32]) {
	static constexpr uint32_t k[64] = {
		0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
		0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
		0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
		0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
		0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
		0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
		0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
		0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
	};

	uint32_t h[8] = {
		0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
		0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
	};

	uint64_t bitLen = (uint64_t)len * 8ULL;
	size_t paddedLen = len + 1 + 8;
	paddedLen = ((paddedLen + 63) / 64) * 64;

	std::array<uint8_t, 64> block {};
	size_t offset = 0;

	while (offset < paddedLen) {
		block.fill(0);
		for (size_t i = 0; i < 64; ++i) {
			size_t idx = offset + i;
			if (idx < len) {
				block[i] = data[idx];
			} else if (idx == len) {
				block[i] = 0x80u;
			} else if (idx >= paddedLen - 8) {
				size_t shift = (paddedLen - 1 - idx) * 8;
				block[i] = (uint8_t)((bitLen >> shift) & 0xFFu);
			}
		}

		uint32_t w[64];
		for (int i = 0; i < 16; ++i) {
			w[i] = ((uint32_t)block[i * 4] << 24)
				 | ((uint32_t)block[i * 4 + 1] << 16)
				 | ((uint32_t)block[i * 4 + 2] << 8)
				 | ((uint32_t)block[i * 4 + 3]);
		}
		for (int i = 16; i < 64; ++i) {
			uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
			uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
			w[i] = w[i - 16] + s0 + w[i - 7] + s1;
		}

		uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
		uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];

		for (int i = 0; i < 64; ++i) {
			uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
			uint32_t ch = (e & f) ^ ((~e) & g);
			uint32_t temp1 = hh + S1 + ch + k[i] + w[i];
			uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
			uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
			uint32_t temp2 = S0 + maj;

			hh = g;
			g = f;
			f = e;
			e = d + temp1;
			d = c;
			c = b;
			b = a;
			a = temp1 + temp2;
		}

		h[0] += a;
		h[1] += b;
		h[2] += c;
		h[3] += d;
		h[4] += e;
		h[5] += f;
		h[6] += g;
		h[7] += hh;

		offset += 64;
	}

	for (int i = 0; i < 8; ++i) {
		outHash[i * 4]     = (uint8_t)((h[i] >> 24) & 0xFFu);
		outHash[i * 4 + 1] = (uint8_t)((h[i] >> 16) & 0xFFu);
		outHash[i * 4 + 2] = (uint8_t)((h[i] >> 8) & 0xFFu);
		outHash[i * 4 + 3] = (uint8_t)(h[i] & 0xFFu);
	}
}

inline void generateSeedSecret(uint8_t outSecret[32]) {
	bool filled = false;
#ifdef _WIN32
	if (BCryptGenRandom(nullptr, outSecret, 32, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0) {
		filled = true;
	}
#else
	std::ifstream urandom("/dev/urandom", std::ios::binary);
	if (urandom) {
		urandom.read(reinterpret_cast<char *>(outSecret), 32);
		if (urandom.gcount() == 32) {
			filled = true;
		}
	}
#endif
	if (!filled) {
		std::random_device rd;
		uint64_t hr = (uint64_t)std::chrono::high_resolution_clock::now().time_since_epoch().count();
		for (int i = 0; i < 8; ++i) {
			uint32_t v = rd() ^ (uint32_t)(hr >> ((i % 2) * 32)) ^ (uint32_t)(0x9e3779b9u * (i + 1));
			std::memcpy(outSecret + i * 4, &v, 4);
		}
	}
}

inline void computeSeedCommit(const uint8_t secret[32], uint8_t outHash[32]) {
	// Domain-separated SHA-256("MF_COMMIT_V1" || secret[32])
	uint8_t buf[12 + 32];
	static const uint8_t tag[12] = { 'M', 'F', '_', 'C', 'O', 'M', 'M', 'I', 'T', '_', 'V', '1' };
	std::memcpy(buf, tag, 12);
	std::memcpy(buf + 12, secret, 32);
	sha256(buf, sizeof(buf), outHash);
}

inline bool verifySeedReveal(const uint8_t secret[32], const uint8_t committedHash[32]) {
	uint8_t computed[32];
	computeSeedCommit(secret, computed);
	uint8_t diff = 0;
	for (int i = 0; i < 32; ++i) {
		diff |= (uint8_t)(computed[i] ^ committedHash[i]);
	}
	return diff == 0;
}

inline uint32_t deriveMatchSeed(uint32_t roundId, const std::map<int, std::array<uint8_t, 32>> & revealedSecrets) {
	// Domain-separated SHA-256("MF_MATCH_SEED_V1" || roundId_LE || sorted (playerID_LE, secret[32]))
	std::array<uint8_t, 16 + 4 + 4 * (4 + 32)> buf {};
	static const uint8_t tag[16] = { 'M', 'F', '_', 'M', 'A', 'T', 'C', 'H', '_', 'S', 'E', 'E', 'D', '_', 'V', '1' };
	size_t pos = 0;
	std::memcpy(buf.data() + pos, tag, 16);
	pos += 16;
	buf[pos++] = (uint8_t)(roundId & 0xFFu);
	buf[pos++] = (uint8_t)((roundId >> 8) & 0xFFu);
	buf[pos++] = (uint8_t)((roundId >> 16) & 0xFFu);
	buf[pos++] = (uint8_t)((roundId >> 24) & 0xFFu);

	for (const auto & kv : revealedSecrets) {
		if (pos + 4 + 32 > buf.size()) break;
		uint32_t pid = (uint32_t)kv.first;
		buf[pos++] = (uint8_t)(pid & 0xFFu);
		buf[pos++] = (uint8_t)((pid >> 8) & 0xFFu);
		buf[pos++] = (uint8_t)((pid >> 16) & 0xFFu);
		buf[pos++] = (uint8_t)((pid >> 24) & 0xFFu);
		std::memcpy(buf.data() + pos, kv.second.data(), 32);
		pos += 32;
	}

	uint8_t digest[32];
	sha256(buf.data(), pos, digest);
	uint32_t seed = (uint32_t)digest[0]
				  | ((uint32_t)digest[1] << 8)
				  | ((uint32_t)digest[2] << 16)
				  | ((uint32_t)digest[3] << 24);
	return (seed == 0u) ? 1u : seed;
}

} // namespace SeedCommitReveal
