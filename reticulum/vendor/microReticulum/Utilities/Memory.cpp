// JinxMesh: no pool allocators; heap figures come from the firmware.

#include "Memory.h"

#include "../Log.h"

extern "C" size_t jinx_rns_heap_size(void);
extern "C" size_t jinx_rns_heap_free(void);

using namespace RNS::Utilities;

/*static*/ size_t Memory::heap_size() {
	return jinx_rns_heap_size();
}

/*static*/ size_t Memory::heap_available() {
	return jinx_rns_heap_free();
}

/*static*/ void Memory::dump_heap_stats() {
	INFOF("Free heap: %lu of %lu bytes", (unsigned long)heap_available(), (unsigned long)heap_size());
}
