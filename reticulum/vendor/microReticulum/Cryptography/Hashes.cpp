// JinxMesh: SHA-256 and SHA-512 from the Crypto library the firmware already carries.

#include "Hashes.h"

#include <SHA256.h>
#include <SHA512.h>

using namespace RNS;

const Bytes RNS::Cryptography::sha256(const Bytes& data) {
	Bytes hash;
	SHA256 digest;
	digest.update(data.data(), data.size());
	digest.finalize(hash.writable(32), 32);
	return hash;
}

const Bytes RNS::Cryptography::sha512(const Bytes& data) {
	Bytes hash;
	SHA512 digest;
	digest.update(data.data(), data.size());
	digest.finalize(hash.writable(64), 64);
	return hash;
}
