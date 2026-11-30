#pragma once

// JinxMesh: Ed25519 on the Crypto library the firmware already carries.

#include "../Bytes.h"
#include "Random.h"

#include <Ed25519.h>
#include <memory>
#include <stdexcept>

namespace RNS { namespace Cryptography {

	class Ed25519PublicKey {

	public:
		using Ptr = std::shared_ptr<Ed25519PublicKey>;

	public:
		Ed25519PublicKey(const Bytes& publicKey) {
			_publicKey = publicKey;
		}
		~Ed25519PublicKey() {}

	public:
		static inline Ptr from_public_bytes(const Bytes& publicKey) {
			return Ptr(new Ed25519PublicKey(publicKey));
		}

		inline const Bytes& public_bytes() {
			return _publicKey;
		}

		inline bool verify(const Bytes& signature, const Bytes& message) {
			if (signature.size() != 64 || _publicKey.size() != 32) {
				return false;
			}
			return ::Ed25519::verify(signature.data(), _publicKey.data(), message.data(), message.size());
		}

	private:
		Bytes _publicKey;

	};

	// The private key is the 32-byte RFC 8032 seed.
	class Ed25519PrivateKey {

	public:
		using Ptr = std::shared_ptr<Ed25519PrivateKey>;

	public:
		Ed25519PrivateKey(const Bytes& privateKey) {
			if (privateKey) {
				if (privateKey.size() != 32) {
					throw std::invalid_argument("Ed25519 private key must be 32 bytes");
				}
				_privateKey = privateKey;
			}
			else {
				_privateKey = random(32);
			}
			::Ed25519::derivePublicKey(_publicKey.writable(32), _privateKey.data());
		}
		~Ed25519PrivateKey() {}

	public:
		static inline Ptr generate() {
			return Ptr(new Ed25519PrivateKey(Bytes::NONE));
		}

		static inline Ptr from_private_bytes(const Bytes& privateKey) {
			return Ptr(new Ed25519PrivateKey(privateKey));
		}

		inline const Bytes& private_bytes() {
			return _privateKey;
		}

		inline Ed25519PublicKey::Ptr public_key() {
			return Ed25519PublicKey::from_public_bytes(_publicKey);
		}

		inline const Bytes sign(const Bytes& message) {
			Bytes signature;
			::Ed25519::sign(signature.writable(64), _privateKey.data(), _publicKey.data(), message.data(), message.size());
			return signature;
		}

	private:
		Bytes _privateKey;
		Bytes _publicKey;

	};

} }
