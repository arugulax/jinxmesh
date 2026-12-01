/*
 * The decompressor of the Team feature: TAK packets from phones are zstd frames. This is zstd's decoder,
 * compiled as one unit so that it is only part of builds that have the keyboard view; the list of sources is
 * the one of zstd's own single-file decoder. The sources are in zstd/ (see zstd/README.md).
 */
#if HAS_TFT && defined(USE_KEYBOARD_VIEW)

#define DEBUGLEVEL 0
#define MEM_MODULE
#undef XXH_NAMESPACE
#define XXH_NAMESPACE ZSTD_
#undef XXH_PRIVATE_API
#define XXH_PRIVATE_API
#undef XXH_INLINE_ALL
#define XXH_INLINE_ALL
#define ZSTD_LEGACY_SUPPORT 0
#define ZSTD_STRIP_ERROR_STRINGS
#define ZSTD_TRACE 0
#define ZSTD_DISABLE_ASM 1
#define ZSTD_DEPS_NEED_MALLOC

#include "../../../zstd/common/zstd_deps.h"

#include "../../../zstd/common/debug.c"
#include "../../../zstd/common/entropy_common.c"
#include "../../../zstd/common/error_private.c"
#include "../../../zstd/common/fse_decompress.c"
#include "../../../zstd/common/zstd_common.c"
#include "../../../zstd/decompress/huf_decompress.c"
#include "../../../zstd/decompress/zstd_ddict.c"
#include "../../../zstd/decompress/zstd_decompress.c"
#include "../../../zstd/decompress/zstd_decompress_block.c"

#endif
