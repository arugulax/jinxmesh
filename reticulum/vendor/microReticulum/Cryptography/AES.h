#pragma once

// JinxMesh: AES-CBC on the block cipher of the Crypto library the firmware already carries.

#include "../Bytes.h"

#include <AES.h>
#include <stdexcept>
#include <string.h>

namespace RNS { namespace Cryptography {

	// AES-CBC without padding; callers apply PKCS7 themselves.
	template <class Block, size_t KeyBytes>
	class AES_CBC {

	public:
		static inline const Bytes encrypt(const Bytes& plaintext, const Bytes& key, const Bytes& iv) {
			check(plaintext.size(), key, iv);
			Bytes ciphertext;
			const size_t length = plaintext.size();
			uint8_t* out = ciphertext.writable(length);
			const uint8_t* in = plaintext.data();
			Block cipher;
			cipher.setKey(key.data(), KeyBytes);
			uint8_t chain[16];
			memcpy(chain, iv.data(), 16);
			for (size_t offset = 0; offset < length; offset += 16) {
				uint8_t block[16];
				for (size_t i = 0; i < 16; i++) block[i] = in[offset + i] ^ chain[i];
				cipher.encryptBlock(out + offset, block);
				memcpy(chain, out + offset, 16);
			}
			cipher.clear();
			return ciphertext;
		}

		static inline const Bytes decrypt(const Bytes& ciphertext, const Bytes& key, const Bytes& iv) {
			check(ciphertext.size(), key, iv);
			Bytes plaintext;
			const size_t length = ciphertext.size();
			uint8_t* out = plaintext.writable(length);
			const uint8_t* in = ciphertext.data();
			Block cipher;
			cipher.setKey(key.data(), KeyBytes);
			uint8_t chain[16];
			memcpy(chain, iv.data(), 16);
			for (size_t offset = 0; offset < length; offset += 16) {
				uint8_t block[16];
				cipher.decryptBlock(block, in + offset);
				for (size_t i = 0; i < 16; i++) out[offset + i] = block[i] ^ chain[i];
				memcpy(chain, in + offset, 16);
			}
			cipher.clear();
			return plaintext;
		}

		// Bytes shares its buffer between copies, so "in place" assigns a new
		// one rather than writing through data().
		static inline void inplace_encrypt(Bytes& plaintext, const Bytes& key, const Bytes& iv) {
			plaintext = encrypt(plaintext, key, iv);
		}

		static inline void inplace_decrypt(Bytes& ciphertext, const Bytes& key, const Bytes& iv) {
			ciphertext = decrypt(ciphertext, key, iv);
		}

	private:
		static inline void check(size_t length, const Bytes& key, const Bytes& iv) {
			if (key.size() != KeyBytes || iv.size() != 16 || length % 16 != 0) {
				throw std::invalid_argument("Invalid AES-CBC key, IV or length");
			}
		}
	};

	using AES_128_CBC = AES_CBC<AES128, 16>;
	using AES_256_CBC = AES_CBC<AES256, 32>;

} }
