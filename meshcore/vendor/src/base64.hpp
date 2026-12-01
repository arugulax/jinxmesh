#pragma once
/*
 * Base64 decoding for BaseChatMesh::addChannel, in place of the library the MeshCore project uses for it.
 * Returns the number of bytes written; stops at padding or at the first character that is not base64.
 */
#include <stddef.h>

static inline unsigned int decode_base64(const unsigned char *input, unsigned int length, unsigned char *output)
{
    unsigned int bits = 0, count = 0, written = 0;
    for (unsigned int i = 0; i < length; i++) {
        const unsigned char c = input[i];
        int value;
        if (c >= 'A' && c <= 'Z')
            value = c - 'A';
        else if (c >= 'a' && c <= 'z')
            value = c - 'a' + 26;
        else if (c >= '0' && c <= '9')
            value = c - '0' + 52;
        else if (c == '+' || c == '-')
            value = 62;
        else if (c == '/' || c == '_')
            value = 63;
        else
            break;
        bits = (bits << 6) | (unsigned int)value;
        count += 6;
        if (count >= 8) {
            count -= 8;
            output[written++] = (unsigned char)(bits >> count);
        }
    }
    return written;
}
