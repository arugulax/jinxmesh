#pragma once

// JinxMesh: HMAC on the hashes of the Crypto library the firmware already carries.

#include "../Bytes.h"

#include <SHA256.h>
#include <SHA512.h>
#include <memory>
#include <stdexcept>
#include <string.h>

namespace RNS { namespace Cryptography {

	class HMAC {

	public:
		enum Digest {
			DIGEST_NONE,
			DIGEST_SHA256,
			DIGEST_SHA512,
		};

		using Ptr = std::shared_ptr<HMAC>;

	public:
		HMAC(const Bytes& key, const Bytes& msg = {Bytes::NONE}, Digest digest = DIGEST_SHA256) {
			switch (digest) {
			case DIGEST_SHA256:
				_hash = &_sha256;
				break;
			case DIGEST_SHA512:
				_hash = &_sha512;
				break;
			default:
				throw std::invalid_argument("Unknown or unsupported digest");
			}
			_key = key;
			_hash->resetHMAC(_key.data(), _key.size());
			if (msg) {
				update(msg);
			}
		}
		HMAC(const HMAC&) = delete;
		HMAC& operator=(const HMAC&) = delete;
		~HMAC() {
			_sha256.clear();
			_sha512.clear();
		}

		void update(const Bytes& msg) {
			_hash->update(msg.data(), msg.size());
		}

		// Returns the MAC of everything fed so far and resets for another message.
		Bytes digest() {
			Bytes result;
			const size_t size = _hash->hashSize();
			_hash->finalizeHMAC(_key.data(), _key.size(), result.writable(size), size);
			_hash->resetHMAC(_key.data(), _key.size());
			return result;
		}

		static inline Ptr generate(const Bytes& key, const Bytes& msg = {Bytes::NONE}, Digest digest = DIGEST_SHA256) {
			return Ptr(new HMAC(key, msg, digest));
		}

	private:
		Bytes _key;
		SHA256 _sha256;
		SHA512 _sha512;
		Hash* _hash = nullptr;

	};

	inline const Bytes digest(const Bytes& key, const Bytes& msg, HMAC::Digest digest = HMAC::DIGEST_SHA256) {
		HMAC hmac(key, msg, digest);
		return hmac.digest();
	}

} }
