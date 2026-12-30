// @req HW-282. The patched decoder fed straight, past the header gate, for the library's own inputs.
#include <new>

#include "JPEGDEC.h"

static int take(JPEGDRAW *)
{
    return 1;
}

extern "C" bool library_direct_decode(void *decoder_memory, const uint8_t *jpeg, size_t length)
{
    JPEGDEC *decoder = new (decoder_memory) JPEGDEC;
    if (!decoder->openRAM(const_cast<uint8_t *>(jpeg), static_cast<int>(length), take)) return false;
    decoder->setPixelType(RGB565_LITTLE_ENDIAN);
    bool whole = decoder->decode(0, 0, 0) == 1;
    decoder->close();
    return whole;
}

extern "C" size_t library_direct_bytes(void)
{
    return sizeof(JPEGDEC);
}
