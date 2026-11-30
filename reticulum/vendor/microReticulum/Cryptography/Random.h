#pragma once

// JinxMesh: every random byte Reticulum uses comes from the platform's generator
// (jinx_rns_random, in reticulum/jinx/RnsPlatform.cpp). It throws rather than hand
// out bytes it could not make.

#include "../Bytes.h"

#include <stddef.h>
#include <stdexcept>
#include <stdint.h>

extern "C" bool jinx_rns_random(uint8_t* out, size_t length);

namespace RNS { namespace Cryptography {

	inline void fill_random(uint8_t* out, size_t length) {
		if (length > 0 && !jinx_rns_random(out, length)) {
			throw std::runtime_error("random generator unavailable");
		}
	}

	inline const Bytes random(size_t length) {
		Bytes rand;
		if (length > 0) {
			fill_random(rand.writable(length), length);
		}
		return rand;
	}

	inline uint32_t randomnum() {
		uint32_t value = 0;
		fill_random((uint8_t*)&value, sizeof(value));
		return value;
	}

	inline uint32_t randomnum(uint32_t max) {
		return max == 0 ? 0 : randomnum() % max;
	}

	inline float random() {
		return (float)(randomnum() / (float)0xffffffff);
	}

} }
