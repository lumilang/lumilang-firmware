// @req HW-282. One way to decode, for both copies of the library, and an order-free hash of what they draw.
#pragma once
#include <new>
#include <stddef.h>
#include <stdint.h>

struct picture_hash {
    bool whole;
    uint32_t sum, pixels;
};

static inline uint32_t pixel_hash(int x, int y, uint16_t value)
{
    uint32_t mixed = (static_cast<uint32_t>(y) * 65599u + static_cast<uint32_t>(x)) * 2654435761u + value * 40503u;
    mixed ^= mixed >> 15;
    return mixed * 2246822519u;
}

template <class Block>
static int hash_block(Block *block)
{
    picture_hash *hash = static_cast<picture_hash *>(block->pUser);
    for (int row = 0; row < block->iHeight; row++) {
        for (int column = 0; column < block->iWidthUsed; column++) {
            hash->sum += pixel_hash(block->x + column, block->y + row, block->pPixels[row * block->iWidth + column]);
            hash->pixels++;
        }
    }
    return 1;
}

/* `framebuffer` NULL: block by block, as the product decodes; the hash covers the picture's own pixels. */
template <class Decoder, class Block>
static picture_hash decode_picture(void *memory, const uint8_t *jpeg, size_t length, uint16_t *framebuffer, int pixel_type)
{
    picture_hash hash = {};
    Decoder *decoder = new (memory) Decoder;
    if (!decoder->openRAM(const_cast<uint8_t *>(jpeg), static_cast<int>(length), hash_block<Block>)) return hash;
    decoder->setPixelType(pixel_type);
    decoder->setUserPointer(&hash);
    if (framebuffer) decoder->setFramebuffer(framebuffer);
    hash.whole = decoder->decode(0, 0, 0) == 1;
    decoder->close();
    return hash;
}

size_t plain_decoder_bytes();
picture_hash plain_decode(void *memory, const uint8_t *jpeg, size_t length, uint16_t *framebuffer);
void check_vector_row();   /* the row routine alone, over every (Y, Cb, Cr), and the computed clamp against the tables */
